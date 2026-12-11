# gemrb-sim as a Valhalla session server (sketch)

Status: **design sketch**, nothing here is built yet. What exists is the headless runner `gemrb-sim`
(`gemrb/sim/`, ARCHITECTURE.md S5) and its WebAssembly build (`platforms/wasm/`), which reproduces the golden
state hashes under wasmtime. Section numbers (§) refer to Valhalla's `docs/SPEC.md`; the wishes are in
`baldurs-gate-5e/docs/engine/valhalla-requests.md`.

## Shape

A session ROM (§20) with two modules:

| | `server.wasm` (this sketch) | `client.wasm` (later) |
|---|---|---|
| code | `gemrb_core` + the `SIM_ONLY` plugins + a small Valhalla shim, no GUI | GemRB renderer + GUI (CPython, SDL layer §19.9) |
| exports | `_initialize`, `valhalla_server_init`, `valhalla_server_tick`, `memory` | `valhalla_init/update/render` |
| manifest | `session.deterministic = true`, `hidden_information = false` (shared fog), `placement = "auto"` → replicated with rollback | |

## Server exports

- `_initialize` (wasi-sdk reactor entry, `-mexec-model=reactor`): libc and static constructors, which is
  where the static plugins register themselves (`plugindef.h` with `STATIC_LINK`).
- `valhalla_server_init()`: what `gemrb-sim`'s `main()` does before the scenario loop: build the config
  (`UseAsLibrary`, `VideoDriver=none`, `AudioDriver=none`, `DeterministicMode=1`, `DeterministicSeed=seed()`),
  construct `Interface`, then load the game (a new game from the ROM's start save, or a save; see Saves) and
  enter its area (`SimHarness::LoadDemoGame()`'s steps, without the demo's recruited protagonists). No thread
  is ever started (null audio, synchronous logging, pathfinder on the calling thread).
- `valhalla_server_tick()`: one `Game::SimulationTick()`:
  1. for every `p < player_count()`: `n = command(p, buf, cap)`; `n > 0` → `DeserializeCommands()` (already
     bounds-checked: commands are untrusted) and, for each, force `cmd.seat = p` and `cmd.tick = RealTime`
     (a player cannot speak for another seat or schedule the past), check that every actor in `cmd.actors` is
     one the seat controls, `CommandQueue::Insert()`;
  2. `game->SimulationTick()` (applies due commands in (tick, seat, sequence) order, then runs the tick);
  3. publish views and events (below).

The `frame()` import replaces nothing in the rules: the simulation counts its own ticks (`Game::RealTime`);
GemRB's game tick is 15 Hz against Valhalla's 60 Hz `tick_hz`, so either the manifest asks for 15 Hz or the
shim runs `SimulationTick()` on every fourth Valhalla tick (commands then wait up to three host ticks).

## Commands

GemRB's S3 `Command` already is the wire format Valhalla needs: verbs for every GUI mutation (script actions,
travel, dialogue choices, pause, modal states, quick slots, formation, item use), serialised as compact LEB128
(`SerializeCommands`), typically 10–60 bytes per command. A client sends at most one `command_send` per host
tick, so it batches: the payload is a `SerializeCommands()` list of what its seat produced since the last send,
stamped by the server. `command_max` of 256–512 bytes covers bursts (a party-wide move is one command with up to
six actors). The lockstep prototype's input delay and hash exchange (`gemrb/core/Net/`) are what Valhalla's
replicated placement does itself, so the server shim uses neither; `NetPlay` stays a native-only path.

Pause is a command like any other (one player pausing pauses everyone, as in the original multiplayer).
Seat ownership of party members ("player 2 controls slots 3–4") is game state and changes by command.

## Views and events

- `view_publish(p, …)`: what seat `p`'s client draws: for the area its camera is in, every actor's position,
  orientation, stance, animation id and start tick, equipment appearance, visible effects; doors, containers,
  projectiles, area effects; the party's portraits/HP/selection. Serialised from game state after the tick
  (the presentation layer's S5 work: today `Map::DrawMap()` reads these straight from the objects).
  Size: tens of KB in a busy area, so this needs request #5 (a large local `view_max` or a read-only window on
  server memory); deltas against the previous view are the fallback.
- `event_send(p, …)`: one-shot presentation (sounds, floating text, dialogue lines and choices, journal
  notices, "start a movie"): today these are direct calls into the audio driver, `DisplayMessage` and the
  GUI scripts from simulation code. They become an event queue filled during the tick and flushed at its end;
  ≤ 1024 bytes each fits.

## Game files

The server needs the rule files: KEY/BIF, 2DA/IDS/INI tables, CRE/ITM/SPL/EFF/STO/DLG/BCS, ARE/WED/WMP, the
area search/height/light maps (BMP) and TIS headers. The wasm runner reads them today through WASI preopened
directories (`/demo`, `/gemrb`, `/cache`). Valhalla's deterministic WASI subset (§19.2) has no
`path_open`/`fd_read` yet ("planned: `/rom`"), so the options are:

1. **WASI files under `/rom` (preferred):** no GemRB change at all; the host maps `path_open`/`fd_read`/`fd_seek`
   on `/rom/…` to ROM assets with random access (request #1: BIFs are hundreds of MB and are read by offset).
   GemRB's `DirectoryImporter`/`KEYImporter` already do case-insensitive lookups through `DirectoryIterator`,
   which needs `fd_readdir` too (or a build-time index file).
2. **`asset_read`/`asset_size`:** a small `DataStream` subclass and resource source plugin on top of them; but
   v0 `asset_read` copies whole assets (no offset), which does not work for multi-GB BIFs: it needs an offset
   variant. `asset_map` (§20.7) keeps mapped ranges out of snapshots, the right tool for the KEY and small
   tables, not for BIFs.

The cache directory GemRB extracts BIF members and area saves into must be **guest memory** (an in-memory
file table like the SDL layer's save filesystem) so snapshots and rollback cover it; WASI writes to a host
directory would escape them. Saves (multi-file folders) would go the same way and be exported through
`save_write`; host-owned saves are request #10.

## Measured so far (wasmtime 51, no Valhalla)

The wasm build reproduces all 38 golden checkpoints bit for bit (also after `bg5e`'s regenerated goldens), and so
do Windows builds (mingw-w64 GCC x86_64 and i686, clang x86_64; under wine; `platforms/windows`). About 80 µs per 15 Hz tick for two actors
fighting a rabbit, ~1.2× native (0.065 ms, itself down from ~0.2 ms); it was 1.1–1.3 ms (5–6×) until three fixes: wasmtime captured a
Rust backtrace for every failed WASI call when `RUST_BACKTRACE` was set (×3), the engine re-probed the file
system every tick for tables and animations the demo does not have (half of the rest: dozens of failing WASI
`path_*` calls per tick, now none), and the fog of war called helpers that could not be inlined. Lessons for the
server: failed host calls must stay cheap, and the simulation must not touch files during ticks (an in-memory
`/rom` makes misses cheap, but the cache of misses is what removes them). Details and the table:
`platforms/wasm/README.md`. 25 MiB of linear memory (the snapshot size rollback would copy, before
incremental snapshots), a 4 MB module without debug info. WASI imports used: args/environ, `clock_time_get`,
`fd_*` (read, write, seek, readdir, prestat), `path_*` (open, filestat, create/remove directory, rename,
unlink, readlink), `poll_oneoff`, `proc_exit`: the file calls are what §19.2's planned `/rom` and in-memory
cache have to answer. Details: `platforms/wasm/README.md`.

## Missing on the Valhalla side

- `/rom` WASI file access with random reads (and `fd_readdir`), or `asset_read` with an offset: the blocker.
- Exception handling is in Valhalla's feature list (§5.2, exnref): the server needs it (GemRB throws on
  start-up failures); confirm it is enabled for session servers too, not only single-module ROMs.
- View size (request #5) and, for multi-hour sessions, snapshot size: the demo's simulation is a few tens of MB of
  linear memory (resource caches included); real BG areas will be more, which is request #8/#9's territory.
- A 15 Hz server tick, or a documented way to run it every Nth host tick.

## Missing on the GemRB side

- The shim itself (`valhalla_server_*`, command intake with seat checks, view/event serialisation).
- Event queue instead of direct presentation calls from the simulation (sounds, text, dialogue UI).
- Starting a real game without the Python GUI: chargen and the start-of-game script logic (ARCHITECTURE.md S3
  remainder), and save loading through the in-memory filesystem.
- A cache in guest memory, and dropping pointer-keyed or address-dependent state from anything a snapshot
  restore could disturb (the S4 risks list).
