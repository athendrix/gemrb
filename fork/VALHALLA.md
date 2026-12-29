# gemrb-sim as a Valhalla session server

Status: **the server module is built** (branch `sim-server`): `Valhalla::Server` (`gemrb/sim/ValhallaServer.*`)
takes seat commands in and produces per-seat views and events; `ValhallaExports.cpp` puts Valhalla's real
server ABI over it, and `gemrb-valhalla-server.wasm` is the module. With the scripted commands sent as seat
input it reproduces the golden state hashes natively and under wasmtime, and both builds publish byte-identical
views and events. Not there yet: Valhalla's `/rom` file access (the server reads the game through WASI
preopens, see Game files), a client module, and starting a real game (the demo game is loaded). Since then: the
ROM's files through Valhalla's WASI layer, `client.wasm`, and real games from a save (A real game, below). Section numbers
(§) refer to Valhalla's `docs/SPEC.md`; the wishes are in `baldurs-gate-5e/VALHALLA-REQUESTS.md`.

## Shape

A session ROM (§20) with two modules:

| | `server.wasm` (built: `gemrb-valhalla-server`) | `client.wasm` (later) |
|---|---|---|
| code | `gemrb_core` + the `SIM_ONLY` plugins + the Valhalla shim, no GUI | GemRB renderer + GUI (CPython; the `fb` video driver: frames drawn by the host's 2D service, gfx2d §6.3, where it draws on a GPU, else composed in the module and presented with `fb_present`; CLIENT.md §2) |
| exports | `_initialize`, `valhalla_server_init`, `valhalla_server_tick`, `memory` | `valhalla_init/update/render` |
| manifest | `session.deterministic = true`, `hidden_information = false` (shared fog), `placement = "auto"` → replicated with rollback | `graphics = "gfx2d"` with `[requirements.gfx2d]` `texture_mb = 256`, `max_textures = 8192` (a hard feature, §5.2a: every current host has it; the client's `fb_present` path stays for a CPU renderer, where it is faster, a service that does not answer or start, and `ValhallaGfx2d = 0`) |

Manifest values the server expects: `command_max` ≥ the server's `ValhallaCommandMax` (default 1024, Valhalla's
largest), `view_max` ≥ the server's `ValhallaViewMax` (default 64 KiB; at least 4120, a header and a full party;
Valhalla's largest is 128 KiB), and a `tick_hz` the server follows (`tick_hz` import: 15 Hz is one host tick per
simulation tick, 60 Hz four; `ValhallaTicksPerSimTick` overrides it).

## ABI

**This is Valhalla's server ABI (§20.1, `guest/sdk-c/valhalla.h`) as specified: no interim calls.** The only
interim part is where the game files come from (Game files, below).

| | signature | used for |
|---|---|---|
| export `valhalla_server_init()` | `()` | engine start (`UseAsLibrary`, `VideoDriver=none`, `AudioDriver=none`, deterministic mode, seed), game load, initial views |
| export `valhalla_server_tick()` | `()` | one host tick: read every seat's command, maybe run a simulation tick, publish |
| import `log(ptr, len)` | `(i32,i32)` | engine errors (synchronous logging, no thread) and init failures |
| import `seed() -> i64` | | `DeterministicSeed` (unless `ValhallaSeed` is configured) and the cosmetic RNG: random for every new game since Valhalla `e6b0759`. The clients get what the server rolled; their own randomness (looks, name suggestions) comes from `random_get` |
| import `player_count() -> i32` | | the seats (1..16), read at init |
| import `player_active(p) -> i32` | | views go to active players only |
| import `player_generation(p) -> i32` | | a new number each time a seat is taken: a rejoin between two host ticks is a leave and a join |
| import `tick_hz() -> i32` | | the manifest's rate: host ticks per simulation tick unless the cfg sets them |
| import `command(p, ptr, cap) -> i32` | | seat `p`'s input; a length over `cap` is rejected as too long |
| import `view_publish(p, ptr, len)` | | seat `p`'s view after each simulation tick (and after init) |
| import `event_send(p, ptr, len)` | | events, `p = −1` for everyone; ≤ 1024 bytes each, at most 1024 for a player in a tick; -1 when the tick is full |
| import `asset_size64` / `asset_read_at` | | `server/gemrb.cfg`, the server's configuration (optional) |

plus the WASI calls listed under Game files. `valhalla_server_init()` catches the engine's start-up exceptions:
a failed start is logged and leaves an idle server whose ticks do nothing.

**`server/gemrb.cfg`** (a ROM asset; `KEY = VALUE` lines, `#` comments): `Valhalla*` keys configure the server,
everything else is an engine setting (defaults: `GamePath=/rom/game`, `GemRBPath=/rom/gemrb`,
`CachePath=/cache`, `SavePath=/cache`, `GameType=demo`).

| key | default | meaning |
|---|---|---|
| `ValhallaTicksPerSimTick` | from `tick_hz` | host ticks per simulation tick (1..60); unset, the manifest's `tick_hz` (the `tick_hz` import) over 15, rounded (15 Hz: 1, 60 Hz: 4) |
| `ValhallaViewMax` | 65536 | the largest view the server builds (raised to 4120, capped at 131072); must not exceed the manifest's `view_max` |
| `ValhallaCommandMax` | 1024 | the largest command list per seat and host tick |
| `ValhallaHostSeat` | 255 (none) | a trusted seat that skips `CheckPeerCommand()` (a scripted host, debugging) |
| `ValhallaDemoParty` | 1 | recruit the demo's two protagonists (the demo starts without a party) |
| `ValhallaAutoUnpause` | 0 | dismiss every pause at once, as the determinism harness does (golden runs only) |
| `ValhallaViewVersion` | 2 | view format: 1 (below) or 2 ([CLIENT.md](CLIENT.md) §4) |
| `ValhallaDetails` | 1 | send party members' sheets as `Detail` events ([CLIENT.md](CLIENT.md) §5) |
| `ValhallaSeed` | `seed()` | a fixed seed |
| `ValhallaLoadSave` | (none: the demo) | a savegame slot folder to start from (a real game, below); implies `ValhallaDemoParty = 0` |
| `ValhallaMasterScript` | (the game's) | `SCRIPT,WORLDMAP[,WORLDMAP2]` as the start screen sets them; BG2: `BALDUR,WORLDMAP`, Throne of Bhaal: `BALDUR25,WORLDM25` |
| `ValhallaIOStats` | 0 | log the archive reads (files, reads, bytes, distinct 64 KiB chunks) and the game's state hash at host ticks 1, 2, 4, 8, ... |

The native API (`Valhalla::Server`: `StartEngine`, `Start(ServerConfig)`, `Submit(seat, bytes, len)`,
`HostTick()`, `SimTick()`, `View(seat)`, `Events()`, `StateHash()`) is what the exports call and what the tests
drive.

## Tick rate

GemRB's simulation runs at 15 Hz (`Game::SimulationTick()`); Valhalla calls `valhalla_server_tick()` at the
manifest's `tick_hz`, which the server reads (the `tick_hz` import) to pick `ValhallaTicksPerSimTick` when the cfg
does not set it: 60 Hz gives four host ticks per simulation tick. The server runs a simulation tick on every `ValhallaTicksPerSimTick`-th host
tick, **the first included** (host ticks 0, 4, 8, …). Every host tick reads every seat's command (Valhalla
delivers one per seat and host tick), so the commands of the three host ticks in between are kept and applied
with the next simulation tick: a command waits at most three host ticks (50 ms). Views and events are
published only on simulation ticks; views are latest-wins, so clients keep showing the last one in between (and
can interpolate with the actors' stance clocks). Alternatively the manifest declares `tick_hz = 15` and the
server runs one host tick per simulation tick: the demo ROM (`platforms/wasm/valhalla`) does this, since the
client draws between ticks by its own presentation clock (CLIENT.md §2) and 15 Hz updates cost a quarter of the
host's tick work.

## Commands

Input is untrusted network data. Per seat and host tick the server takes a `SerializeCommands()` list (the S3
command format: LEB128, ~10–60 bytes per command) and:

1. refuses it whole if it is longer than `ValhallaCommandMax` (or than the host's buffer), does not decode
   (`DeserializeCommands()`: every length and count checked against the input, nothing left over), or holds
   more than 64 commands;
2. per command: forces `seat` to the sending seat, `tick` to the coming simulation tick and the sequence to
   the seat's next (a player cannot speak for another seat, schedule the past or reorder its commands);
3. checks **ownership**: every actor in `actors` (and in a `Batch`'s parts; nested batches are refused), the
   item-handing party member of `DropItem` and both party slots of `SwapPCs` must be party members the seat
   controls; charmed and summoned creatures (EA ≤ CHARMED) answer to every seat; anything else is refused;
4. runs **`CheckPeerCommand()`** (the S3 peer allowlist: GUI script actions only, objects by ID, points
   inside the area, spells and items the actor has, allowlisted variables, …) unless the seat is
   `ValhallaHostSeat`; the queue's `hostSeat` is set likewise, so the check runs again when the command applies;
5. queues it. A simulation tick applies the queued commands in (tick, seat, sequence) order, whatever order
   they arrived in.

Refused input is reported to its seat as a `CommandRejected` event (index, reason, text), at most 16 per seat
and tick (`Submit()` counts all of them). Seat ownership: the host (seat 0) commands every party member until it hands one to a seat
with `AssignSeat` (verb 46, host only; CLIENT.md §10a), which is simulation state (`Game::SeatOf()`, hashed,
saved); a seat that leaves gives its members back (below). What else a seat may do (spend gold, travel, start
conversations, pause, level up, other players' inventories) the host sets with `SetPermissions` (verb 62, host
only; CLIENT.md §10b), simulation state as well; a command the seat may not send is refused as *not permitted*. Pause is a command like
any other: one player pausing pauses everyone, as in the original multiplayer. (The demo pauses itself when its
scripts first run; a player unpauses.)

## Views

One per seat and simulation tick, little-endian, fixed-size records. `Valhalla::DecodeView()` is the
reference decoder (both versions): every count is checked against the bytes and nothing is allocated before it
fits. **Version 2 is the default** since the client work (branch `client-split`): quantised records with the
actors' appearance, visual effects, area animation states and the camera area's fog, only the actors the party
sees; its layout is in [CLIENT.md](CLIENT.md) §4, with `ViewDelta` (§4.4) and the `Detail` event (type 32, §5).
Format version 1 (`ValhallaViewVersion=1`):

| offset | header (40 bytes) |
|---|---|
| 0 | magic `GRBV` (u32 0x56425247) |
| 4 | u16 version (1), u16 header size (40) |
| 8 | u32 total length of the view |
| 12 | u32 simulation tick (`Game::RealTime` after the tick), u32 game time (`GameTime`) |
| 20 | u64 state hash (`ComputeStateHash()`, as in the golden tables) |
| 28 | u8 seat, u8 flags (1 paused, 2 cutscene, 4 dialogue open, 8 truncated: `view_max` reached) |
| 30 | u8 area count, u8 party size |
| 32 | u32 party gold |
| 36 | u8 host ticks per simulation tick, u8 seats, u16 the seats in the session (bit `p`: `player_active(p)`) |

Then **the party**, 16 bytes per member in party order: u32 actor ID, u8 slot, u8 owner seat (255 none), u8
flags (4 owned by this seat, 2 selected), u8 index of its area in this view (255 none), char[8] area name.

Then **the areas**: the seat's camera area first (the area of its first party member, else the first party
member's), then every other area a party member is in. Per area a 16-byte header (char[8] name, u16 actor,
door, container and projectile counts) followed by the records:

| record | bytes | fields |
|---|---|---|
| actor | 40 | u32 ID, i32 x, i32 y, u8 orientation, u8 stance, u16 animation ID, i32 HP, i32 max HP, u32 state flags (`IE_STATE_ID`), u32 short name strref, u8 EA, u8 party slot (255 none), u8 flags (1 in party, 2 selected, 4 owned by this seat, 8 dead, 16 moving), u8 reserved, u32 stance ticks (the animation clock) |
| door | 12 | u32 ID, u16 index in the area's door list, u8 open, u8 reserved, u32 flags |
| container | 24 | u32 ID, u16 index, u16 type, i32 x, i32 y, u32 flags, u16 item count, u16 reserved |
| projectile | 40 | char[8] name, u16 type, u8 orientation, u8 reserved, u32 caster ID, u32 target ID, i32 x, i32 y, i32 z, i32 destination x, i32 destination y |

Actors are in the area's own order (the order the state hash uses). Names are zero-padded resource names.
Records that would exceed `ValhallaViewMax` are left out (flag 8); the header and party always fit. A view of
the demo's starting area is 324 bytes. Clients get names, portraits and animations from the game files they
have, keyed by these IDs, resrefs and strrefs. Not in version 1: equipment appearance, visual effects
(VVC/VEF), area animations and the fog bitmap (the fog is shared; a client recomputes it from the party's
positions), and no deltas yet: Valhalla's host placement already XORs a view against the last acknowledged one
and LZ4-compresses it (§20.8), which suits fixed-size records well.

## Events

One Valhalla event per item (≤ 1024 bytes), sent after the view of the simulation tick that produced it;
seat −1 is everyone. Every event starts with u8 type, u8 version (1), u32 tick; strings are UTF-8 with a u16
length (u8 for resource names), cut at a character boundary to fit. `Valhalla::DecodeEvent()` decodes them.

| type | from | payload |
|---|---|---|
| 1 sound, 2 speech | `AudioPlayback::Play`, `PlayDefaultSound`, `PlaySpeech` | u8 flags (1 spatial), i32 x, i32 y, resource |
| 3 text | `DisplayMessage` (message window, combat log) | u32 colour (RGBA), u32 speaker ID, text in GemRB markup (`[color=…]`, `[p]`) |
| 4 overhead text | `OverHeadText::SetText` | u32 colour, u32 actor ID, i32 x, i32 y, text |
| 5 dialogue open | `DialogHandler::InitDialog` | u32 speaker ID, u32 target ID, dialogue resource |
| 6 dialogue state | `DialogHandler::DialogChoose` | u32 choice serial, u32 speaker ID, u32 target ID, u32 strref, text, u16 count, per choice i32 transition index and text |
| 7 dialogue close | `DialogHandler::EndDialog` | — |
| 8 text screen | `Game::StartTextScreen` (the `TextScreen`/`IncrementChapter` actions, dreams) | u32 the `CHAPTER` global, the text screen's table resource (empty: the chapter's) |
| 9 attack roll | an attack's or a spell attack's roll with the 5e rules, always reported by the server | as 3 text; a client shows it if its player's options do ("Effect Text Level", bit 1, on by default) |
| 16 area change | the server, per seat | char[8] old camera area, char[8] new |
| 17 command rejected | the server, per seat | u16 index in the seat's list, u8 reason (1 malformed, 2 too long, 3 too many, 4 not the seat's actor, 5 refused by the peer check, 6 no such seat, 7 not permitted by the host, CLIENT.md §10b), text |
| 18 events dropped | the server | u32 count (more than 256 simulation events in one tick) |
| 32 detail | the server, everyone | a chunk of a party member's or the game's detail: u32 subject, u32 version, u16 chunk, u16 chunks, u32 total, u8 kind, payload ([CLIENT.md](CLIENT.md) §5) |
| 33 save file, 34 save ready | the server | a save folder's files and its end ("Saves" below) |
| 35 session | the server, per seat | the session's phase, campaign, party and saves ("A new game" below) |
| 36 ability roll | the server, the seat that asked | a chargen roll ("A new game" below) |
| 37 import conversion | the server, the seat that asked | an imported character converted to the host's 5e rules ("A new game" below) |
| 38 permissions | the server, every seat when they change; a joining seat when not the defaults | u8 seat count, u8 permission bits per seat (CLIENT.md §10b) |

A dialogue choice is answered with a `DialogChoose` command naming the state's serial. A text screen pauses
the game until a player closes it: the clients show it, and closing it sends the GUI's unpause (a `Pause`
command; [CLIENT.md](CLIENT.md) §8a). The hooks report to a
`PresentationSink` (`core/PresentationEvents.h`); without one (the normal game) nothing changes. Headless, a
dialogue now runs without a message window when a sink is installed (it used to abort); no test covers it yet
(the demo has no talker in its starting area).

**Determinism of events.** Views and hashes come from the simulation; events come from presentation code,
which draws from the cosmetic RNG and partly reads the wall clock. The server seeds the cosmetic RNG from the
session seed before loading, so the same inputs give byte-identical events too (checked across processes,
server instances and native vs. wasm). The wall-clock gates (footstep and comment timers) are inert headless
(no sound has a length) and read Valhalla's frame clock under Valhalla; in replicated placement events are only
delivered for confirmed ticks anyway (§20.3).

## Game files

The server needs the rule files: KEY/BIF, 2DA/IDS/INI tables, CRE/ITM/SPL/EFF/STO/DLG/BCS, ARE/WED/WMP, the
area search/height/light maps (BMP) and TIS headers. The server module reads them through WASI preopened
directories, at `GamePath`/`GemRBPath` (defaults `/rom/game`, `/rom/gemrb`). Valhalla's deterministic WASI subset
(§19.2) has no `path_open`/`fd_read` yet ("planned: `/rom`"), so under Valhalla today the engine cannot find the
game and the server idles (not tried in Valhalla itself). The options:

1. **WASI files under `/rom` (preferred):** no GemRB change at all; the host maps `path_open`/`fd_read`/`fd_seek`
   on `/rom/…` to ROM assets with random access (request #1: BIFs are hundreds of MB and are read by offset).
   GemRB's `DirectoryImporter`/`KEYImporter` already do case-insensitive lookups through `DirectoryIterator`,
   which needs `fd_readdir` too (or a build-time index file).
2. **`asset_read`/`asset_size`:** a small `DataStream` subclass and resource source plugin on top of them; but
   v0 `asset_read` copies whole assets (no offset), which does not work for multi-GB BIFs: it needs an offset
   variant. `asset_map` (§20.7) keeps mapped ranges out of snapshots, the right tool for the KEY and small
   tables, not for BIFs.

Update (M5): Valhalla now gives modules a read-only WASI view of the ROM at `/`, a server only of its
`server/` folder (SPEC §19.2). The demo ROM puts the game at `server/game` and GemRB's data at `server/gemrb`
(`GamePath = /server/game`, `GemRBPath = /server/gemrb`, `CacheInMemory = 1`), and the client reads the same
copy; `valhalla check` replays and rolls back the server with it.

The cache directory GemRB extracts BIF members and area saves into must be **guest memory** (an in-memory
file table like the SDL layer's save filesystem) so snapshots and rollback cover it; WASI writes to a host
directory would escape them. Saves: since Valhalla's §28.3/§28.6 a session server's WASI writes go to its
save layer (in memory, in snapshots, covered by the state hashes, kept by the host), which is where GemRB's
saves now go ("Saves" below); `save_write` is not importable by servers.

## A real game (BG2:EE)

(An EET install, the whole saga in BG2:EE, goes the same way: [BG1-EET.md](BG1-EET.md).)

**Status:** the converter, the data layer and a session started from a save were run on a real BG2:EE
install (GOG, patch 2.7.3, unmodded, 2338 files, 3.7 GB) and save; the user played a real save in netplay
with the earlier bound ROM (0 desyncs). Mods as layers, saves inside a session and the converter's refusals are
tested on the synthetic install (`large-install/run-converter-test.sh`, below). The user guide is
`baldurs-gate-5e/docs/testing/valhalla-bg2ee-fedora.md`.

### Packaging: runes and layers (Valhalla SPEC §28.1, §28.8)

A game is a stack of runes, bottom first; `valhalla run`/`play`/the launcher open the top one and find its
parents beside it (or with `--layer`), or a `.hall` bundling them (`valhalla rune bundle`):

| rune | made by | holds | shareable |
|---|---|---|---|
| `bg2ee-converter.rune` | `valhalla/pack-converter.sh BUILD CPYTHON OUT.rune` | `convert.wasm` and the engine: `server.wasm`, `client.wasm`, GemRB's GUI scripts and data (`server/gemrb`), CPython's library subset (`python/`), the configs and the game's manifest; the licence texts (`LICENSES/`); its source rune beside it (`bg2ee-converter.source.rune`) | yes (open: GPL and the bundled libraries' licences, with its source; no game data) |
| `bg2ee.rune` (base) | `valhalla convert bg2ee-converter.rune GAME/chitin.key GAME/engine.lua GAME/lang/en_US GAME/music GAME/scripts -o bg2ee.rune` | the engine and the game's small files under `server/game` (lower case), `GameLanguagePath` appended to both configs, `[converted]` with the converter's and the inputs' hashes | no (closed: the player's game) |
| `bg2ee-data.rune` | `valhalla/make-data-layer.sh GAME bg2ee.rune bg2ee-data.rune` (`valhalla rune build --parent`) | `data/` as it is, under `server/game/data` | no |
| `bg5e.rune` (optional) | `make-mod-layer.py` + `valhalla rune build --parent bg2ee-data.rune` ("Mods") | what the mod changed: added and changed files, whiteouts | no |
| `bg2ee-save.rune` (optional) | `valhalla/make-save-layer.sh SAVE PARENT.rune OUT.rune`, `PLAYERS=N` | a save under `server/game/save/<slot>` to start from, and `server/game/valhalla.cfg` with `ValhallaSeats = N` | no |

Why two runes for the game: a converter's input is at most 2 GiB (65 536 files, 1 GiB each), and BG2:EE 2.7.3's
`data/` alone is 2 183 812 084 bytes. The converter checks the install and takes what is small; `data/` goes on top
as a layer built by `valhalla rune build`, which has no such cap (files over 4 MiB are stored as 64 KiB chunks read
on demand). A game under 2 GiB converts whole (`valhalla convert CONV GAME -o game.rune`). Measured on the real
install: the converter rune 22 MB; the base 234 MB in about 1 s; the data layer 2.19 GB (192 files) in 6 s; both
rebuilt byte for byte (`valhalla convert --verify`, `valhalla rune build --verify`).

**The same game for everyone.** The base rune is a pure function of the converter rune's bytes and the input files
(Valhalla records `[converted] converter=<hash> inputs=<hash>`; the inputs hash covers each input's path, size and
SHA-256), and the data layer of the base and `data/`. So family members who each convert their own copy with the
**same converter rune file** (the host builds it and passes it on: rebuilding it elsewhere gives other bytes) and the
same five inputs get byte-identical runes and the same build hash: netplay works without sharing game files. A copy
whose files differ (another patch level, a Steam build if its files differ, a modded `override/`) is another game;
`valhalla info` shows the build hash to compare.

The other packagings stay: `pack-game-rom.sh BUILD CPYTHON GAME OUT [SAVE]` binds a folder as it is to an engine rune
(`pack-engine.sh`: an `[engine]` section with `mount = "server/game"`, `require = ["chitin.key"]`, `players` and
`memory_mb` overridable) and bundles `OUT/game.hall`; any install works, but two copies are one game only if every
file matches. Valhalla checks every rune on a bound engine against its `[engine]` section (each must hold a
`chitin.key`), so there the save and the seats (`PLAYERS`) go into the game rune itself, not into runes of their
own. `pack-rom.sh` makes the demo the same way (`demo.hall`: an engine rune and the demo as a rune on it);
`valhalla check` passes on it (server replay and rollback).

### The converter (`valhalla/converter/convert.c`)

A WASI command (C, wasi-sdk, `-Os`, 20 KB) that Valhalla runs in its sandbox (§28.8: the inputs read-only at
`/in`, the output folder at `/out`, no clock, no network; `memory_mb = 128`). Input is untrusted: every path
component is checked (no `..`, no separators, no control characters, at most 1000 bytes and 32 levels), at most
100 000 entries, the KEY at most 32 MiB with at most 4096 BIFs and 4 M resources and every table checked against
the file's size, the output at most 2150 MiB; nothing is followed out of `/in`, and every name it writes is one it
built. It:

1. finds `chitin.key` (refused without: "no chitin.key: choose chitin.key, engine.lua and ...");
2. detects the game: `engine.lua` must name "Baldur's Gate II - Enhanced Edition" (BGEE, IWDEE and PSTEE are
   refused by name); the classic layout (`dialog.tlk` beside `chitin.key`, no `lang/`) is refused; the KEY must hold
   BG2's AR0602 area and BALDUR25 script (refused: "this is not Baldur's Gate II");
3. picks the language folder (`lang/en_US` by default, the only one given otherwise) and its `dialog.tlk`;
4. checks every archive the KEY names that is in the input (`BIFF`, `BIFC`, `BIF V1.0` signatures): all present, or
   none (the split: "add the game's data folder on top of this rune as a layer"), never some ("an incomplete copy");
5. copies what GemRB reads (`chitin.key`, `engine.lua`, the language folder, `override`, `music`, `scripts`,
   `sounds`, `portraits`, `data` when given) to lower-case paths in sorted order, refusing two names that become one,
   and leaves out the rest (movies, manuals, `Baldur.exe`, `baldur.ini`, other languages; it lists them);
6. writes the engine files next to them and appends `GameLanguagePath = lang/<language>` to both configs.

Names that differ only in letter case are refused by Valhalla before the converter runs. A stock install from a
Windows installer (the GOG one under Wine) cannot hold such a pair; a Linux copy that mods went into can
(`case-clashes.py GAME` lists them: keep the newer of each pair).

### Licence and source (Valhalla SPEC §31.12)

Every rune names its licence as an SPDX expression, carries the licence texts (`LICENSES/<id>.txt`) and, for a
licence that asks for it (the GPL), its source as a source rune beside it (`X.source.rune`, made by `valhalla rune
build --source`); Valhalla calls such a rune open (shareable) when the licence lets it be passed on and the source
travels with it, and the launcher lets players share it.

- **The engine and the converter** (`pack-engine.sh`, `pack-converter.sh`): GemRB is GPL-2.0-or-later; the modules
  also hold {fmt} (MIT), zlib (Zlib), CPython and its library (PSF-2.0, with the parts it bundles), libpng
  (libpng-2.0), FreeType (taken under its GPL-2.0-or-later option), libogg and libvorbis (BSD-3-Clause), wasi-libc
  (MIT, with musl's MIT parts) and LLVM's libc++, libc++abi and compiler-rt (Apache-2.0 WITH LLVM-exception). The
  manifests' `license` names them all: `GPL-2.0-or-later AND MIT AND Zlib AND PSF-2.0 AND BSD-2-Clause AND
  BSD-3-Clause AND CC0-1.0 AND libpng-2.0 AND Apache-2.0 WITH LLVM-exception AND
  LicenseRef-Redistributable-CPython-Parts` (Valhalla `3ca3438`: 256 bytes, these ids, `WITH` read as its base
  licence). The last one stands for two small permissive notices in CPython whose ids aren't on Valhalla's list
  (`dtoa`, `Unicode-3.0`). `valhalla/THIRD-PARTY.txt` says which library is under which licence, `valhalla/LICENSES/`
  holds the texts; both are in every rune, a converted game included. `valhalla share status` calls the engine open.
  The source rune is
  `make-engine-source.sh`'s tree: this repository at the commit the modules were built from (`git archive`; with
  uncommitted changes, a `git stash create` commit holding them, named in `SOURCE.txt`) and the pinned tarballs of
  the linked libraries (`third-party/`, checked against their SHA-256), about 80 MiB. There is no `[source.build]`
  recipe: building the modules needs wasi-sdk, CPython's own build and binaryen, more than Valhalla's sandboxed
  builder runs, so the source is as the authors vouch for it (`valhalla rune verify-source` has nothing to rebuild).
- **The demo** (`pack-rom.sh`): its layer is `GPL-2.0-or-later AND LicenseRef-Redistributable-GemRB-Demo` (the demo's
  files are CC-BY-SA-4.0, CC-BY-3.0, CC-BY-SA-3.0, CC-BY-4.0, CC0-1.0 and OFL-1.1-RFN by REUSE.toml; the text lists
  them and holds those licences; two of the ids aren't on Valhalla's list, so it stays one LicenseRef), with the demo's own files as its source.
- **A converted game** (the converter's output, its data, mod and save layers): the player's own game, closed
  whatever its licence says (`[converted]`, SPEC §31.12).

### Mods as layers

(EET and the 5e mod on it have installer runes that do all of this inside Valhalla: "WeiDU in the sandbox" below.) By hand,
a mod is installed natively into a copy of the game, and `make-mod-layer.py VANILLA MODDED OUT` writes, into a folder `valhalla rune build
--parent` turns into an upper rune, exactly what the installer changed among the files GemRB reads, at the paths the
game's runes keep them (`--base converted`: lower case under `server/game`, the KEY's BIFs as they are in `data/`;
`converted-whole`; `bound`), a whiteout `.wh.<name>` for each such file it deleted, and `game.toml` with the modded
game's name and id (`[layer.set]`: its saves are its own). WeiDU's own files (`weidu.log`, the mod folder,
backups, setup programs) are left out. Both folders are read as untrusted (no links, bounded counts and sizes,
names checked). A converted base is generic (no `[engine]`), so an upper rune may replace or delete any game file
(not the manifest or the code), including `chitin.key` and `dialog.tlk`, which WeiDU mods do change; on a bound
engine game the layer is limited to the mount.

The bg5e mod (the GemRB target, `baldurs-gate-5e/docs/engine/gemrb-target.md`), on the player's machine:

```sh
cp -a --reflink=auto "$GAME" ~/bg2ee-5e         # a real copy (WeiDU edits files in place: no hard links)
# in the mod repository:
dotnet run --project tools/Bg5e.Generator -- --game-data game-data/bg2ee --out mod/bg5e/generated --engine gemrb
# copy mod/bg5e and WeiDU as setup-bg5e into ~/bg2ee-5e (the mod's mod/README.md), then:
(cd ~/bg2ee-5e && ./setup-bg5e --force-install-list 5 0 10 20 30 40 50 60 70)
make-mod-layer.py "$GAME" ~/bg2ee-5e bg5e-layer --name "Baldur's Gate II: EE + bg5e (GemRB co-op)" --id org.gemrb.bg2ee.bg5e
valhalla rune build bg5e-layer --parent bg2ee-data.rune -o bg5e.rune
make-save-layer.sh SAVE bg5e.rune bg5e-save.rune      # a save on top of the mod
```

The layer holds only what changed, compared by content, not file times. Whether two players who install the same mod
version with the same components get byte-identical layers depends on WeiDU writing the same bytes each time (not
checked for bg5e: a component that writes, say, a random roll or a date would differ); the safe way is that one
player makes the layer and passes it on to players whose `bg2ee-data.rune` has the same build hash. It holds what
the mod made from the game's files (a changed `dialog.tlk`, patched creatures), so treat it like the game. Tested on the synthetic install (files added, changed and deleted in `override/`, a changed
`dialog.tlk`, WeiDU's files beside it: exactly 1 + 2 + 1 entries, the same rune twice, the modded game plays, a
whiteout reaches GemRB) and on the real install (a new 2DA and a changed `dialog.tlk`: 2 files). The real bg5e
install (BG2:EE 2.7.3, WeiDU 251, components 5, 0, 10 ... 70): 700 files added to `override` and `dialog.tlk`
changed, a 16 MB rune; two installs into two copies gave byte-identical runes; `valhalla run` of a save layer on it
plays the save and opens the mod's background menu. Whether the 5e rules take effect on that data is checked natively by
`Test_gemrb_core --gtest_filter='Bg5eRealData*'` with `GEMRB_TEST_BG5E` (the modded game folder) and
`GEMRB_TEST_BG5E_SAVE` (a save slot): the session server starts from the save as `valhalla_server_init` does and runs
900 ticks; checked are the 5e switches and class rows, the mod's tables over the game's, native 5e saves, spontaneous
casting, the multiclass rules, Short Rest and the cantrips granted once by the global script, and the background menu
opening 18 game seconds in. Skipped without the variables; run on their own, like `SessionRealData*`.

### WeiDU in the sandbox (`valhalla/weidu`)

Two installer runes (Valhalla SPEC §31) in which WeiDU runs in Valhalla's converter sandbox, so a player needs no tools, no
native WeiDU and no copy of a game:

- **EET's** (`eet.c`): the player's BG:EE with Siege of Dragonspear and BG2:EE, and the archives of EET 15.0 and DLC Merger
  2.1, become one base rune: GemRB's engine and the whole saga.
- **the 5e layer's** (`main.c`): WeiDU installs the 5e mod on that rune, and what changed is the layer.

```sh
valhalla/weidu/build-weidu.sh WORK weidu.wasm eet.wasm                 # WeiDU 251 for wasm32-wasip1, both modules
valhalla/weidu/pack-eet-installer.sh eet.wasm bg2ee-converter.rune RELEASES.toml eet-installer.rune    # RELEASES.toml: the mod repo's
valhalla install eet-installer.rune FOLDER... -o eet.rune --no-input
valhalla/weidu/pack-5e-installer.sh weidu.wasm MOD_REPO EET_GAME bg5e-installer.rune    # EET_GAME: read only
valhalla install bg5e-installer.rune --parent eet.rune -o eet-5e.rune --no-input
```

- **WeiDU** is compiled to OCaml bytecode (WeiDU 251, OCaml 4.14.2, pinned by commit in `sources.sh`) and runs on OCaml's
  bytecode interpreter compiled with wasi-sdk. Collector and heap are OCaml's own, in linear memory.
- **64-bit OCaml values** (`ocaml/m.h`, `ocaml/runtime.patch`): on a 32-bit target OCaml's `int` has 31 bits and strings
  end at 16 MiB. WeiDU reads 32-bit fields with `Int32.to_int` and writes them with `Int32.of_int`, so flags and
  numbers with bit 30 or 31 would be changed without a word, and EET's `dialog.tlk` (22.9 MB) could not be loaded.
  Here `value` is an `int64_t` while pointers stay 32 bits wide: integers have 63 bits as in the native program.
- **The game's folder** is an index in memory (`vfs.c`): `/parent/server/game` and the mod's folder read-only, a
  scratch layer in `/tmp` on top. WeiDU looks up the letter case of every path by listing the folders on the way, which
  is most of its native time; here it is a hash look-up.
- **Speed** (`ocaml/runtime.patch`, `weidu.patch`): the interpreter's loop is one function whose registers stay in
  locals (setjmp only around it, raising re-enters through an opcode); a larger minor heap and more free memory, since
  marking was a third of the time; WeiDU keeps compiled regular expressions and names only the groups a match has. None of
  it changes what is written: the result's hash is the check.
- **WeiDU many times in one run** (`runs.c`): the installers have one process. `runWeidu` puts the module's memory back to its
  state before OCaml started and runs WeiDU again; a run started from within a run (EET does so 42 times) first saves the
  memory in use and restores it after. So the inner runs are WeiDU's own, not imitations of them. The folder index lies
  outside what is reset.
- **No programs run.** `installerCommand` compares each command with a fixed list, from the first character to the last
  (`commands.c`; paths in it only below the current folder, no `..`), and does the work itself; there is no shell. The 5e
  installer's list is empty. EET's has what EET and DLC Merger ask for: `unzip` of the DLC (`unzip.c`: names with `..`,
  absolute paths, links and more bytes than announced are refused), removing their own work folders, `uname`, WeiDU
  itself; desktop shortcuts are skipped. Any other command ends the run with its text.
- **EET's files** are found by content (`eet-needs.py` makes the needs of `releases.toml` and `eet-mods.txt`), so GOG installers,
  GOG folders and Steam folders with the same files are one. Movies are not asked for (GemRB plays none; EET renames
  two, which get placeholders). EET's art has no licence that allows passing it on, so the player brings both mods;
  `MODS=...` packs them into a rune that stays with you.
- **Other releases:** Valhalla lists every file it did not find. With `--best-effort` the installer asks for the SHA-256
  of each of the player's own files instead (`--option sha256_N=...`, at most 64), and the result is marked unverified.
- **EET's result** is hashed as the store tool does it and compared with the known one before the rune is made; from known
  files anything else is an error. The rune also keeps `EET/other/EET_functions.tph`, which the 5e mod's Xan needs.
- **Checks.** The run fails, and nothing is written, if WeiDU ends with an error or a warning, or if a component of
  `components.txt` is missing from `WeiDU.log` (WeiDU skips one whose predicate fails and still ends with 0). The mod's
  patches carry the values they expect, so another game than the one it was generated from ends in warnings.
  Both ways were tested in both installers (a predicate that fails, an install error): an error, and no output.
- **No game data in the rune.** The generator's output is the mod's own (tables, patches, spells), but for 571 natural
  weapons, which are changed copies of the game's items: `make-derived.py` describes each by its changes against an item
  (2 948 bytes in all, in runs of at most 8), and `derived.c` makes it from the player's file, both ends checked by CRC.
- **Licences:** `weidu/THIRD-PARTY.txt`. An installer carries its source inside it (`src/`, SPEC §31.12): both
  repositories' files at the commits used, and WeiDU, OCaml and elkhound. The scripts refuse uncommitted changes.

Measured on the real EET (15 639 files, 4.7 GB) on one machine, 4 cores, all 16 components:

| | wall time | peak memory |
|---|---|---|
| native WeiDU, a copy on ext4 | 270 s (user 38, sys 220) | 213 MiB |
| the installer in Valhalla `6df688d` | 112 to 137 s alone; up to 192 s beside other work | 480 MiB (the module's own: 256 MiB) |

The layer's data hash is that of the layer `Bg5e.Generator store layer` makes from the native install (`7429d5f76966...`,
9 626 files), also when it is installed on the base EET's installer makes.

EET's installer, from game folders, Valhalla `6df688d`, the same machine, some runs beside other work. Six runs reached the end
of EET_end; three of them completed as the finished installer does (a build, its `--verify`, a best-effort build), one was a
diagnostic build, and the first two stopped after it (a bug in the last step; the native result's hash, see below).

| step | wall time |
|---|---|
| finding and hashing the files | 15 to 158 s (disk cache) |
| DLC Merger | 22 to 38 s |
| EET core | 19 to 23 min (before the changes under "Speed": over 69 min) |
| EET_end | about 3 min |
| the three complete runs | 25.5 to 28 min, peak memory 8.8 GB (the module's own at most 2.4 GB) |

**The result's hash is not the native install's.** WeiDU packs folders into BIFs, and EET numbers its GUI pictures
(`MOSnnnn.PVRZ`), in the order the file system lists files. On ext4 that order depends on the disk (four files on three new
file systems: two different listings), so a native install should come out differently on another disk (inferred: only one
disk was tried). The index lists names sorted: `4ae344fe1b31...`, recorded in `releases.toml` as the "-installer"
result. Compared with the project's native install, of 15 639 files 90 differ:

- 88 BIFs made by EET hold the same resources, in another order. They are byte for byte the same but for nine GUI pictures that
  name others by number; with each number replaced by the picture it stands for, those are the same too;
- `chitin.key` is the index of those BIFs, and `mvesnd.2da` has the same rows in another order.

`weidu/tests/run-tests.sh` tests the commands, unzip, the index and the hash natively with the sanitizers. More:
`baldurs-gate-5e/docs/engine/store-to-hall-plan.md`.

### Seats

The seats are Valhalla's `player_count()`, the manifest's `max_players`: 6 for the converted game, which a layer
cannot change. Every game is a six-player game: a party has six places, whoever joins plays (creates a character or
is handed one), and `make-bg2ee-hall.sh` sets no limit. They are only a cap: the host owns the whole party and hands
members to seats (see the Server, Client and Seats notes above, and CLIENT.md §10a). `ValhallaSeats = N` lowers the
cap for tests and special setups: the server reads `server/game/valhalla.cfg` after `server/gemrb.cfg`, so any upper
rune can set it; `PLAYERS=2 make-save-layer.sh ...` writes it (also without a save: `make-save-layer.sh - PARENT
OUT`). Seats past N get no view and their commands are refused. With the bound engine, `PLAYERS=N pack-game-rom.sh
...` writes the same `valhalla.cfg` into the game rune.

### Saves (SPEC §28.3, §28.6)

A session server's save is its writable file layer: files the server writes through WASI land there, reads see the
layer first, then the runes. GemRB's `SavePath = /server/game`, so its saves are `server/game/save/<slot>` in the
layer, beside any save runes provide. The client has no layer (`EROFS`) and cannot read the server's.

- **Starting.** `ValhallaLoadSave = auto`: `SaveGameIterator::LatestSaveFolder(SavePath/save)`: the folder named in
  `save/valhalla-last-save.txt` (written by every save and load in a session) if it is a valid slot, else the save
  with the largest game time (ties: the later name). `ValhallaMasterScript = auto`: BALDUR25,WORLDM25 for a Throne of
  Bhaal save (the GAM's expansion field), BALDUR,WORLDMAP otherwise. A real game with no save starts in the session's
  start menu (below, "A new game"); so does `ValhallaLoadSave = menu`, which also offers the saves; the demo starts
  its new game.
- **Saving and loading are session commands.** In a session's client, `GemRB.SaveGame` (the save window, quick
  save) and `GemRB.LoadGame` (the load window, quick load) don't touch files: they send `CommandVerb::SaveGame`
  (quick: savegame.2da's slot; named: the name and the SaveID it replaces) or `CommandVerb::LoadGame` (the folder
  name) through `PresentationClient::SendSessionCommand`, from any seat. `CheckPeerCommand` refuses paths,
  separators, control characters, a leading dot and over-long names. `Server::SimTick` takes them out of the queue
  and runs them after the tick, in order, at most 4 per tick: every replica saves and loads at the same tick.
  Saving is `SaveGameIterator::CreateSaveGame` as in a local game (it changes nothing in the simulation:
  `Test_SimulationSave`), without `PruneQuickSave` (Valhalla cannot rename folders). Loading does what a session's
  start does (`Server::LoadNow`: the master script, a new GameControl, `SimHarness::LoadSaveFolder`, unpaused,
  deterministic with the session's seed, `Server::Start`), keeping the session's tick count and the seats in the
  session: a seat that is not there stays out, and a party member the save gives it goes back to the host, as when a
  seat leaves (before, every seat looked present after a load). A refused save or load
  (a cutscene, dialogue, store, combat; no such folder) is a `CommandRejected` event to that seat.
- **The save channel.** The server sends each savegame folder it writes (`SaveAction::Saved`) or plays from
  (`SaveAction::Join`: the start save to each seat as it becomes active, a loaded one to all) as `SaveFile` events
  (event type 33: transfer, file index and count, file size, offset, name, ≤ 937 bytes of payload) and a
  `SaveReady` (34: the folder, the master script, the file count and size), at most 256 per tick after the tick's
  own events. The client (`SaveReceiver` in `ValhallaClientExports.cpp`, untrusted input: at most 64 MiB and 512
  files per folder, names checked, chunks in order or the transfer is dropped) keeps the folder in memory
  (`SaveGameIterator::RegisterMemoryFolder`, at its server path: the load and save windows list it; at most 64) and
  for `Join` loads it through `ValhallaJoin.py` (`GemRB.LoadGame(save, 0, 1)`: local), unless it is the save it
  already loaded from its own runes (same name and bytes). A 250 KB BG2:EE save is about 270 events, one or two ticks.
- **Who keeps it.** Valhalla's host owns the session's save (§28.6): the layer travels in the join snapshot, state
  hashes cover it, and at the end only the host writes it to its save folder (`saves/<game identity>/files/`; the
  launcher, with `valhalla saves list GAME` to see it). `valhalla run` keeps it in memory; a new session of the same
  game starts from the newest save there.
- **Tests:** `Test_gemrb_core --gtest_filter=ValhallaServerTest.SavesAndLoads*` (refused names; a seat's save is
  written and the seats receive exactly the files on disk; a missing folder is refused with an event; two loads of
  one save play on with equal hashes) and `large-install/run-save-test.sh` under `valhalla run` (the test hooks
  `ValhallaTestSave`, `ValhallaTestLoad` and `ValhallaLogHashEvery` in a `valhalla.cfg` layer). It runs a session three
  times: A plays on; B saves and loads that save at tick T; C saves at T and loads it at T + 20. Checked: the save is
  written and loaded at T, the client receives it and loads it (it then mirrors the loaded game), A and B agree up to
  T, and after their loads B and C play alike tick for tick (a load does not depend on what came before it), as a
  replica joining from that save would. A and B differ after T: GemRB's save format does not hold all of the running
  state (actions in progress, timers, the RNG's position; CLIENT.md's save/load results), so a reload is a new start
  from the save, not a continuation. Results, synthetic install (60 ticks, save at 60): A = B on ticks 1..59, B = C on
  the 40 ticks after the loads. Real BG2:EE 2.7.3 and a real save (200 ticks, save at 100, the save 6 files, 130 KB):
  written and loaded at tick 100, the client received and loaded it, A = B on 1..99, B = C on the 80 ticks after.
- **Logging.** The host keeps 64 log lines per call; the server gives the engine's messages at most 48 of them per
  call (and says how many it dropped), so its own lines (saves, loads, hashes) are never lost behind a burst of
  missing-resource warnings (a real save's load logs hundreds).
- **Server:** `Server::StartEngine` reads `ValhallaLoadSave` (a slot folder, e.g.
  `/server/saves/save/000000001-Quick-Save`) and `ValhallaMasterScript`; it sets `core->GlobalScript` and the
  world maps as the start screen would, then `SimHarness::LoadSaveFolder` (`SaveGameIterator::OpenFolder`,
  `Interface::TryLoadGame`, `Interface::EnterGame`), starts the GameControl and unpauses (the loading screen
  closes as the session starts). Without `ValhallaLoadSave` it loads the demo as before.
- **Client:** the same keys in `client/gemrb.cfg` make `valhalla_init` set three tokens (`ValhallaSave`,
  `ValhallaSaveDir`, `ValhallaMasterScript`) and run `GUIScripts/ValhallaJoin.py` instead of `Start.py`:
  it sets the master script, `oldgame` and `PlayMode` (bg2's `Start2.LoadSingle`) and the `SaveDir` token,
  finds the slot among `GemRB.GetSaveGames()` (the ROM's `server/saves`), and does what `GUILOAD.LoadGamePress`
  does: `LoadScreen.StartLoadScreen()`, `GemRB.LoadGame()`, `GemRB.EnterGame()`. The client's GUI is then the
  game's own (`GUIScripts/bg2` for `bg2ee`), and `ValhallaPlay::GameEntered` makes that game the mirror of the
  server's. If the slot is missing it logs that and shows the start screen.
- **Seats and party members:** `player_count()` (the ROM's `features.max_players`, 6 in `manifest.toml`) is
  only a cap on how many people can be in the session. The host (seat 0) owns the whole party by default and
  hands members to seats with `AssignSeat` (the portrait's right-click menu or the Party control window,
  `PartyControl.py`; CLIENT.md §10a). Each host tick the server polls `player_active(p)` for every seat
  (`FollowSeats` in `ValhallaExports.cpp`, with `player_generation(p)`, so a player who leaves and another who
  joins the same seat between two host ticks are seen as both): a seat that joins gets the party's details (its key view comes from
  Valhalla), a seat that leaves stops being heard and its members go back to the host by an `AssignSeat` of the
  session itself (seat 255, applied with the next simulation tick, so replays and other instances agree). The
  view header carries the active seats; each party record its owner. A single player is "the host owns all": no
  assignment, no `game/seats` hash section, the single-player golden hashes unchanged.

### A new game

A session can start a new game instead of a save. The server then has no game until the host chooses one; the
choices, the characters and the start are session commands that the server runs between ticks, like `SaveGame` and
`LoadGame`, so every replica does the same thing at the same tick.

- **Phases.** `Server::Phase()`: *lobby* (no game; `ValhallaLoadSave = menu`, or `auto` with no save in a real game),
  *chargen* (a new game made, no one in it yet) and *playing*. Outside *playing* the server's views are the V2 header
  only (paused, no area, no party), it takes only session verbs (`CheckSessionCommand`; everything else is a
  `CommandRejected`), and the state hash is `SessionHash` (the phase, the campaign, the game's hash once there is one,
  the seats' rolls and waiting characters). In *playing* the hash is the game's as before.
- **Verbs** (`Command.h`, append-only):

  | verb | who | arguments | what the server does |
  |---|---|---|---|
  | 49 `NewGame` | host | `ints[0]` 0 Shadows of Amn, 1 Throne of Bhaal, 2 Baldur's Gate (a BG:EE game, or an EET install's campaign `BG1`; refused when the game has neither), 3 Siege of Dragonspear (the campaign `SOD`: EET, or BG:EE with the DLC merged; the `Session` event's campaign 4) | lobby only. The campaign of `campaign.2da` when the game has one ([BG1-EET.md](BG1-EET.md)): its tables, world script and world map. bg2's `Start2.py`: the master script (BALDUR,WORLDMAP or, if WORLDM25 exists, BALDUR25,WORLDM25), `PlayMode`, `oldgame`; `TryLoadGame(nullptr)` (the new game of the game's `START*` settings), deterministic with the session's seed. Phase *chargen* |
  | 50 `CreateCharacter` | any seat | `text`: a character description (≤ 960 bytes) | checks it (below), makes the character in the first free party slot and gives it to the seat; the host's first one is the protagonist (Player1). In *chargen* a guest's character waits until the host's exists; in *playing* it joins at once beside the protagonist if the party has room (`MaxPartySize`, 6) |
  | 51 `RollAbilities` | any seat | `text` "RACE,CLASS", `ints[0]` the kit row | `GUICG4.RollPress` with the simulation's dice (`core->Roll`; never the all-18 cheat): an `AbilityRoll` event to that seat; the server keeps the seat's last 32 rolls, and a character's abilities must redistribute one of them |
  | 52 `StartGame` | host | — | *chargen* only, once the protagonist exists: `EnterGame`, the start of a new game (`SessionCharGen::EnterNewGame`: the start area of the campaign, the ToB upgrades and items, weapons equipped, sorcerers' spells charged), unpaused; a first save "Session Start" so that a joining seat gets the game over the save channel |
  | 61 `ConvertImport` | any seat | `text`: a character file's name (`ValidImportName`), no objects or numbers | *chargen*/*playing*: reads the file (the folder's or the seat's upload), converts it to the host's rules if it needs it and answers the seat with an `ImportConversion` event; the conversion is kept for the seat (in `SessionHash`) until its next character is made, which must then be exactly it (`cnv=1`) |

  At most 4 saves and loads per tick and 2 chargen requests per seat and tick run, in arrival order; more are a
  `CommandRejected` (too many), so no seat can crowd out the others.
- **Events.** `Session` (35, to a seat, sent when it joins and whenever the session changes): u8 phase, u8 campaign (0 none, 1 SoA, 2 ToB, 3 Baldur's Gate, 4 Siege of Dragonspear),
  u8 host seat, u8 party size, u8 party max, u16 the seats owning a character, u16 the seats whose character waits,
  u32 serial, u8 count and that many save folder names (at most 8, newest first, only outside *playing*), u16 the
  seats whose character was converted from elsewhere (5e).
  `AbilityRoll` (36, to the seat that asked): u32 serial, 6 × u8 scores, u8 exceptional strength, u16 total. A
  `ImportConversion` (37, to the seat that asked): u32 serial, u8 kind (0 converted, 1 needs no conversion, 2
  refused), short text file name (≤ 8), short text species (≤ 32), u16 kit, 6 × u8 scores (≤ 25), u8 exceptional
  strength (≤ 100), short text background (≤ 64), text the preview or the reason (≤ 600); the decoder refuses
  anything else. A session started from a save never sends these (its events and checkpoints are unchanged).
- **The description** (`SessionCharGen::Encode`/`Decode`, untrusted text, one `key=value` per line): sex, race,
  class (classes.2da row, multi-classes and BARBARIAN included), kit (kitlist.2da row), alignment, the six
  abilities and exceptional strength, the hated race, thief skills (per skills.2da row), proficiency stars
  per weapprof.2da row, wizard spells (and the priest spells when 5erules.2da's `PREPARED_PRIESTS` is on), the seven
  colours, the two portrait resrefs, the sound set, the name (≤ 32 bytes) and the biography (≤ 480 bytes). Unknown
  or repeated keys, numbers out of range, non-resref names and over-long lists are refused.
- **Validation** (`SessionCharGen::Validate`, the bg2 chargen's own rules, from the same tables its GUI reads): sex 1 or
  2; the race and class exist and `clsrcreq.2da` allows the class for the race (GUICG2/GUICG10); the kit is one of the
  class and race's `kittable.2da` list (GUICG22); the alignment exists and `alignmnt.2da` allows it for the kit or class
  (GUICG3); each ability within GUICG4.CalcLimits' limits (`abracerq`, `abclasrq`, `abclsmod`, the race's adjustment),
  and the scores a redistribution of one of the seat's server rolls (the same total and exceptional strength, as
  GUICG4's +/- allows); the hated race one of the class's `HATERACE` table, none for other classes (GUICG15); every
  thief skill point spent, none on a skill the kit cannot learn (GUICG6's budget); every proficiency point spent, each
  proficiency between its starting stars (rangers' 2WEAPON) and the class's or kit's maximum (GUICG9); the wizard
  spells exactly the picks of each level from the spells offered to that school and alignment (GUICG7), priest spells
  only with 5erules.2da's `PREPARED_PRIESTS`; portraits that exist in the game, a non-empty name (≤ 32 bytes) and a
  biography (≤ 480 bytes) of valid UTF-8 without control characters (newlines in the biography). The 5e switches that
  change chargen are followed as the GUI follows them (`MULTICLASS_TOGETHER` levels, `CLASS_BOOKTYPES`,
  `PREPARED_PRIESTS`, `NO_OPPOSITION`, `NO_SPECIALIST_SLOT`); 5erules.2da has no point buy or race/class
  switch, so abilities are rolled as in bg2. One character per guest seat (a second is refused); the host's first
  is the protagonist.
- **Level 1, then the campaign's experience.** A session's characters, created and imported alike, are made at level 1
  with no experience (GUICG2 in a session chargen sets XP 0; the server's `Derive` likewise), so chargen offers the
  first level's proficiencies, skills and spells. `StartGame` (`SessionCharGen::EnterNewGame`) gives every character
  the seats made (scripting name `none`; companions who join later keep their own levels) the campaign's starting
  experience (`GrantStartExperience`: clskills.2da `STARTXP`, 89 000 in Shadows of Amn, or `STARTXP2`, 2 500 000 in
  Throne of Bhaal), and a character made in the running game gets it at once. They then level up in the game with
  the normal Level Up button, **one level at a time** as the original games do (`LevelUp.OneLevelAtATime` and
  `SessionLevelUp::Offered` raise each class by at most one level per level-up; the rest of the experience waits
  for the next press). The client's message window says so once per character (`ValhallaStart.LevelUpHint`).
- **The character** (`SessionCharGen::Create`) is made as the single player chargen makes it, step for step (CharGen.py's
  `charbase`, GUICG2's class (level 1), GUICG22's kit, GUICG4's abilities, CharGen6's spell levels and priest
  spells, GUICG6 skills, GUICG9 proficiencies, CharGenEnd's saving throws, THAC0, lore, hit points, class abilities,
  the ToB Bhaal powers, starting gold, `FillPlayerInfo`), from the server's dice.
- **The client.** Without a save to join, `valhalla_init` runs `GUIScripts/ValhallaStart.py` instead of `Start.py`
  and holds any `Join` save that arrives (`PresentationClient::HoldJoin`) until the player has finished there. It shows
  the game's start window (`START.CHU`): for the host *Continue* (the newest save), *Load* (the server's saves, one at a
  time), *Shadows of Amn*, *Throne of Bhaal* (a new game of either) (if the game has WORLDM25); for the others "waiting for
  the host". In *chargen* and *playing* everyone gets *Create a character* (if they have none and there is room), the
  host *Start the game* once its protagonist exists. Creating runs bg2's own chargen (`CharGen.py` …) in a local scratch
  game; `GUICG4`'s Roll asks the server (`SessionRollAbilities`) and shows its roll; `CharGenEnd.py` sends the
  description (`SessionSubmitCharacter`) instead of finishing the character, and the start screen returns. The
  voice list (GUICG19, and the record's sound window) shows the voice sets of every folder the resource search
  reads them from: `sounds/`, for an Enhanced Edition also `lang/<language>/sounds/` (where BG2:EE keeps its 16 sets,
  Female1–4, Male1–5 and the seven bdtp* ones, which the converter copies), then the profile's
  (`Interface::GetResourceDirectories`); before, an EE game listed only "default". When the game
  is running the seat joins it through the save channel (`ValhallaJoin.py`).
- **5e character creation** (the mod's component 95, `fork/5e/README.md` "Character creation"). The host's
  `ABILITY_SCORES` decides the scores: rolled by the server (`RollAbilities`), point buy or the standard array; the
  description carries the background and its increases (`bg=NAME:a,b,c,d,e,f`, description version 3) and the server
  checks both (`ValidateScores5e`). An imported character must be a pre-generated one whose record matches the
  host's method and rules (`ValidateImport5e`, for the folder's files and uploads alike); otherwise the server
  converts it (`ConvertImport`, verb 61 below; [5e/README.md](5e/README.md) "Conversion in a session"): the player
  sees a preview and accepts it or goes back. The lobby's **Pre-generate character** makes one on the client alone (a scratch
  game, the options set locally), which the client then lists and uploads like a picked file. In the browser it
  lasts for the run: saving it to the player's machine needs a Valhalla file-save request (not there yet).
- **Importing a character.** Chargen's *Import* lists the `.chr` files of the game's own characters folder
  (`GameCharactersPath` under `GamePath`, never the player's profile; names of at most 8 letters, digits, `_`, `-`, `#`;
  `GemRB.SessionCharacterFiles`), which the server, reading the same ROM, has too. An imported character keeps only
  its identity: sex, race, class, kit, alignment, the six abilities and exceptional strength, plus suggestions for
  name, portraits, colours and sound (`SessionCharGen::ReadCharacterFile`; a dual-classed file is refused). Its
  experience, levels, items, gold, spells and proficiencies stay behind: the player continues at `CharGen6`
  (skills, proficiencies, spells, hated race) and then the appearance and name, on a fresh `charbase` with that
  identity (`GemRB.SessionImportCharacter`, `SessionCharGen::PrepareImport`). The description names the file
  (`imp=NAME`, description version 2); the server reads its own copy, refuses a file it cannot read, whose identity
  breaks the chargen rules (`ValidateIdentity`: race/class/kit/alignment, the ability limits, exceptional strength
  only for its classes) or whose identity differs from the description's, and otherwise validates the rest exactly
  as for a new character (no roll is needed: the file stands in for it). The character is then made by `Create`, at
  the campaign's start (level 1, its gold and items; the start's experience as everyone's). Reading the file creates a creature (an actor ID and the
  creature's saving-throw rolls come from the simulation), deterministically on every replica. A ROM made by the
  converter has no `characters/` folder: bind the game's folder or add one in a layer.
- **Seats.** Characters are in join order; each goes to its seat (`AssignSeat`). A guest that leaves keeps its character
  in the party; it goes back to the host (as for any member, "Seats" above). A late guest can create a character in the
  running game (beside the protagonist, if the party has fewer than 6) or be handed an existing member by the host.
- **Tests.** `Test_gemrb_core --gtest_filter='Session*'` from `<build>/gemrb/core`: the verbs host-only and bounded,
  the description's round trip and 20000 mutated descriptions, the events' decoding; on the demo, a lobby takes only
  session verbs and two replicas start the same new game at the same tick with equal hashes. With
  `GEMRB_TEST_BG2EE=<install>` (optionally `GEMRB_TEST_MODPATH`) and `--gtest_filter='SessionRealData*'` (on their
  own: GemRB keeps values from a game's data in statics, so a real game's engine would change the demo tests after
  it; otherwise they skip): rolls come from the simulation and repeat, illegal
  characters (race/class, kit, alignment, abilities, skills, profs, spells, name) are refused, two seats make their
  characters (level 1, 0 XP) and the host starts (Player1 the host's, both at level 1 with 89000 XP, AR0602, both replicas equal), a ToB start
  (2500000 XP at level 1, BALDUR25, the ToB items), a late seat's character joining the running game (89000 XP at level 1), and imports (a
  3 000 000 XP fighter/mage with 50 000 gold and a +2 sword is made at level 1 with 0 XP without them, and gets 89 000 XP at the start; a file with STR 25, a
  dual-classed one, a missing one, a description whose abilities or alignment differ from the file's are refused).
  `client/session-chargen-check.sh SMOKE CLIENT_HOST MANIFEST GEMRBPATH PLUGINSPATH GAMEPATH WORKDIR` compares, on the
  real data, characters made by single player chargen (`CharGenEnd.py`) with the server's from the same choices
  (all stats base and modified, spellbooks, inventory, name, portraits, leaving out the rolled HP and gold): a
  berserker, an elf fighter/mage with spells, a halfling thief, a cleric and a ranger are identical, made at level 1
  with 0 XP and given the campaign's experience as the start gives it; it also shoots
  the start screens and the chargen window; with `compare-tob` the same for a ToB start, and the level-ups
  ("Level-ups" below).
- **Two players, live.** `client/session-two-seats.sh` (same arguments) plays a new game with two seats on the
  real data: a session server (`gemrb-valhalla-smoke --play N --live SOCKET`) and a client per seat
  (`gemrb-valhalla-client-host --live SOCKET --seat N`) in lockstep, every client's command going to the server
  each host tick as Valhalla sends them. The host starts a Shadows of Amn game and makes the protagonist and a
  second character, seat 1 makes its own (both with the server's ability rolls, `session-two-seats.py`), the host
  starts, hands its second character to seat 1, seat 1's client quits and a new one joins the running game,
  presses JOIN THE GAME and gets its character back from the host; shots of every step in `WORKDIR/shots`. Seat 1
  picks its own portrait (a 420x660 picture) and voice set (a .zip of 12 clips) at the host's file prompt
  (`--pick-file`), which go to the server as one large message (the server's log says so), types its name into the
  host's text box (`--type` while the box is open) and in the game exports its character to its device
  (`--save-to`: the run checks the `.chr` and both portraits are there). The fake host carries a message as a
  frame before the tick's command (length with bit 31 set). The keyboard path is also checked in the real host,
  `valhalla run --seat-type` (`platforms/wasm/valhalla/check-seat-type.sh GAME.rune WORKDIR`, EET-5e with the test
  save as a layer): the seat opens the record screen's Export, types the name into the host's text box and the
  export lands on its device under that name (`--save-to`). The file prompt likewise: `valhalla run --pick-file`
  (`platforms/wasm/valhalla/check-pick-file.sh GAME.rune WORKDIR`, BG2:EE-5e without a save) clicks through a whole
  5e character creation, every window of it, with its own portrait and voice set, and starts the game; the
  server's log must name the portrait's two sizes and the voice set, and no script error may be logged.
- **Not yet.** Importing a character's history (its XP, items, spells: an import is a new character with the file's
  identity; trusting a peer's history would let it bring anything); the native `GemRBServer`/`ClientPlay` link still starts from
  a save; 5e chargen beyond the switches above (point buy, free race/class choice, feats, backgrounds) is a TODO for
  when 5erules.2da gets such switches; `NewGame` while *playing* is refused (load a save instead); a client's
  `gemrb.cfg` needs `ValhallaLoadSave = menu` (or no join save) to show the start screen.

### Portraits and voice sets

Every machine of a session plays from the same game files (the ROM), so a portrait or voice set only one player has
travels through the session, as BG's own saves keep the portraits of imported characters (`core/SessionAssets.h`):

- **What goes.** When a client sends its character (`SessionSubmitCharacter`), a portrait or voice set the
  description names that this machine has as *loose files* goes to the server first: `<name>.bmp` in the game's or
  the profile's `portraits/` or `characters/`, the `<set><suffix>.wav` files of a voice set (suffixes `0-9`, `_`,
  `a-z`) in `sounds/` or `characters/`. What the game's archives or `lang/<language>/sounds` hold needs nothing (every
  machine has it). Those folders are the ROM's (the converter copies `portraits/` and `sounds/`). **A player's own
  files** come from their machine (Valhalla's players' own files, §20.11, below) and take the same path.
- **The command.** `CharacterAsset` (verb 54): `ints[0]` the kind (0 the large portrait, 1 the small one, 2 a voice
  clip, 3 a character file), `ints[1]` the offset, `ints[2]` the file's size, `ints[3]` a clip's suffix index and its set's clip count;
  `text` at most 896 bytes (Valhalla's `command_max` is 1024). The client queues them before its other session
  commands (`PresentationClient::SendSessionUpload`), so the `CreateCharacter` after them finds them; the start screen
  shows the progress ("Sending your character's portrait and voice set to the server: N%").
- **One large message** (SPEC §20.11a, `message_send`, kind `upload` in the manifest: at most 3 MiB, three held at
  once). Where the host has it (`feature_available(24)`) the client sends all of a character's parts as one
  message: `GRBU`, version 1, then each part as a u16 length and the part's serialized command. The host chunks it
  and the server finds it whole in its inbox (`offered_file_*`, `ValhallaExports.cpp` `TakeInbox`), before the
  tick's commands: `Server::SubmitUpload` decodes it strictly (`DecodeUploadMessage`: the magic, the version,
  1 to 4096 parts each exactly one `CharacterAsset` of at most `command_max` bytes, nothing left over) and puts every
  part through `CheckSessionCommand` as a command of that seat; one bad part refuses the whole message ("your
  upload was refused"). The parts then take the usual path in that tick, all of them at once (the per-tick
  limit below is for commands). A BG2:EE portrait pair and a full voice set go in a second or two instead of
  15 to 35 s. The client waits for the message to be delivered before its other session commands; a message the
  host cancels or fails falls back to the per-tick parts, and so does a host without the feature (BG2:EE-sized
  portraits about 15 s, a voice set of 450 KiB about 35 s).
- **Untrusted bytes.** `CheckSessionCommand` bounds the fields; the server (`SessionAssets::TakeChunk`) takes the parts
  of one file at a time, in order, and refuses anything else (the file arriving is dropped); at most four parts a
  seat a tick. A complete file is checked before anything reads it: a portrait is an uncompressed 4/8/24/32-bit BMP
  with the plain 40-byte header, bottom-up, at most 256 KiB, 64x64 to 512x512 (large) or 16x16 to 128x160 (small),
  its palette and rows inside the file (what GemRB's BMP importer needs to read it safely); a clip is at most 192 KiB,
  an Ogg stream of one logical Vorbis stream (every page's CRC, sequence and lacing checked; mono or stereo, 8 to
  48 kHz; as BG2:EE's own) or a RIFF PCM WAV (8/16-bit); a voice set at most 37 clips and 2 MiB. A seat keeps at
  most two portraits and one voice set waiting. Tests fuzz the checks and the parts (20 000 mutations each,
  `Test_SessionAssets.cpp`); the real game's 489 voice clips all pass.
- **Names and storage.** A file is named by its content (FNV-1a): `#xxxxxxl`/`#xxxxxxs` for portraits, `#xxxxxx` for
  a voice set (files `#xxxxxx<suffix>.wav`), so the client knows the name the server will use and puts it in the
  description; another portrait with the same 24-bit name is refused ("choose another"). When the character is made
  (`Server::CharacterNow`) the files go into the game's cache, and `Interface::SavedExtension` keeps exactly these
  names in a save's `.sav`, which `SAVImporter` puts back in the cache on a load. Only the uploading seat's
  character may use its waiting files; one already in the cache any character may use.
- **To the clients.** The save channel carries them (`SaveAction::Assets`): to every seat when a character with them
  is made, to a seat that joins (all the cache's), and in every save. A client checks them as the server did, keeps
  them, and puts them back in its cache after a load clears it.
- **The staging is part of the session's hash** (`SessionHash`: a digest of every part taken), so replicas that took
  different parts disagree at once.

**A player's own files (Valhalla §20.11, request 29).** The manifest declares three kinds of
`[[session.player_files]]`: `character` (`.chr`, 64 KiB), `portrait` (`.bmp`/`.png`, 2 MiB) and `voice` (`.zip`,
4 MiB), one each per session. The client asks with `file_request` when the player picks "Your own file (.chr)..."
in the import window, "Custom" portraits in chargen, or "Your own voice set (.zip)..." in the voice window
(`GemRB.SessionRequestFile`, `GemRB.SessionPickedFile`; `ValhallaStart.PickFile`); the host shows its file
dialog, the client reads the bytes (`file_read`) and turns them into what the session already carries:

- a `.chr` is checked (`SessionAssets::CheckCharacterFile`: the CHR and CRE headers and every list inside the
  file) and named `#xxxxxxc` by its content; the import reads it from those bytes (`SessionCharGen::ReadCharacterFile`)
  and `SessionSubmitCharacter` sends it first as `CharacterAsset` kind 3. The server keeps one waiting per seat and
  `Validate` reads the import's identity from it (the same checks as a ROM folder file, which stays the fallback);
- a picture is decoded locally (BMP or PNG, at most 4096x4096), cropped to the portrait's shape and scaled to the
  game's large and small sizes (`NOPORTMD`/`NOPORTLG`, `NOPORTLS`/`NOPORTSM`) as 24-bit BMPs
  (`SessionAssets::PortraitBmp`), then goes as kinds 0 and 1;
- a voice set is a `.zip` of `<set><suffix>.wav|.ogg` files (stored or deflated; `SessionAssets::ReadVoiceSetZip`
  takes the set with the most clips, each checked as `CheckClip` does), then goes as kind 2.

The server is unchanged in what it trusts: it never reads a player's file system, only `CharacterAsset` bytes
(per tick or in one large message, above), and checks every file as before. Cancelling a pick falls back to the
ROM's lists (the custom portrait list, the characters folder). A headless run picks with
`gemrb-valhalla-client-host --pick-file KIND:PATH` (`-` cancels); `valhalla run --offer-file SEAT:upload:PATH@FRAME`
puts a message in the server's inbox, as a client's would arrive.

### Level-ups

A level-up in a session is computed by the server from the player's choices (`LevelUp`, verb 53,
`core/SessionLevelUp.cpp`), not taken from the client's numbers:

- **The command.** `LevelUp` names one party member of the seat and carries only the choices: the proficiency rows'
  new stars and the thief/bard skill points spent (`v=1\npf=ROW:STARS,...\nsk=SKILL:POINTS,...\n`, strict: rows 8–255,
  stars 0–5, points 1–250, at most 64 rows and 16 skills, no repeats, no leading zeros, 512 bytes). It opens the
  level-up batch (`LevelUp.LevelUpDonePress`: `LevelUp`, then the HLA and spell picks, `LevelUpPicks`).
- **What the server computes** (`SessionLevelUp::Offered`/`Apply`, the arithmetic of `LevelUp.py`, `LUCommon.py`,
  `LUProfsSelection.py`, `LUSkillsSelection.py` ported): the levels due for the XP, at most one more per class and level-up in a session (`GetNextLevels`, multiclass,
  dual-class with the old class swapped in while it is inactive, 5e `MULTICLASS_TOGETHER`/`DUALCLASS_5E`), the hit
  points (`hpclass.2da` dice rolled with the simulation's RNG, `hpconbon.2da`, the difficulty's and the "Maximum HP"
  option's maximum, the 5e multiclass rule), THAC0 and saves (the best of the classes' tables), lore, the proficiency
  and skill points the levels give (`profs.2da` and `weapprof.2da`'s maximum stars, `skills.2da`/`clskills.2da`/`thiefskl.2da`/`thiefscl.2da`),
  the number of HLAs the new levels allow (`lunumab.2da`; the `HLA` picks of the batch are counted against it), the new
  spell slots, and a dual-class's reactivation of its old class. Choices it is not entitled to (a point too many or
  too few, a proficiency above the class's maximum, a skill the class doesn't have, a level not due, level drain) are
  refused. `GemRB.SessionLevelUpInfo` gives the client the server's numbers (levels, saves, THAC0, lore, points, HLA
  count) for the level-up window; the HP gain is the server's roll and shows on the record screen after it.
- **Peer tightening.** With `LevelUp` available (`SessionLevelUp::Supported`: the BG2/IWD tables, no 3rd edition
  rules), a peer's `SetStat` may no longer raise HP/max HP, levels, lore or thief skills, lower THAC0 or saves, or
  raise proficiencies, and a `Proficiency` effect may not go above the base stat: those gains come only from
  `LevelUp`. Lowering stays allowed (the GUI resets stats before re-applying). Still bounded only: the dual-class
  window's batch (`DualClass.py`, now one batch, `IE_MC_FLAGS` adding the `MC_WAS_*` bit), the 5e per-class level-up
  (`PerClassLevelUp.py`, `TakeClassLevel5e`), and the 3rd edition games.
- **Single player is unchanged:** `LevelUp.py` computes as before outside a session (`ComputedBySession` is false); the
  ported arithmetic keeps its quirks (a dual-class's HLA rate from the `classes.2da` row at the class ID, a swapped
  dual-class's proficiencies by the old class, `SetupSavingThrows`' class index, no decrease of a skill below its
  starting value).
- **Tests.** `SessionCommands.LevelUpChoicesRoundTripAndFuzz` (round trip, malformed texts, 20000 mutations); with the
  real data `SessionRealData*.LevelUpsAreComputedFromTheChoices` (a seat's thief at 250 000 XP: raising levels, HP,
  THAC0, skills, lore or proficiencies by `SetStat`/`Proficiency` refused, wrong choices, another seat's character,
  `LevelUp` not first in its batch and an HLA not due refused, the right choices give the next level, more HP and
  the skill points; the start's 89 000 XP offer level 2 only, then each level-up one more until level 11 at 250 000 XP;
  two replicas equal). `client/session-chargen-check.sh` also runs
  `client/session-levelup-check.py`: single player `LevelUp.py` (window opened, points spent, Done pressed) against the
  server's `LevelUp` with the same choices, "Maximum HP" on so the HP compare: a berserker, an elf fighter/mage, a
  halfling thief, a cleric, a ranger, a fighter→mage dual-class (old class inactive) and a thief→fighter dual-class are
  identical (all stats, preview of saves/THAC0/lore), each levelled from level 1 one level per level-up until none is
  due (6 to 9 level-ups each, every one compared); and a ToB start (`compare-tob`: single player `FixToBCharacter`
  against the session's ToB chargen, 2 500 000 XP): the five characters are identical.

### Desync recovery (Valhalla SPEC §20.6a)

Two devices replicate the server (rollback) and compare its state hash every 30 ticks (2 s). When they differ,
Valhalla writes a report on each device (`~/.valhalla/desync/desync-tick<T>-<host|joiner>.vhstate` and `.txt`: the
server's whole memory, so private as a save is, and what differs), sends the joiner the host's state and lets it
catch up. It is always on; the ROM only has to keep its server's memory within its limit (1 GiB for a game; BG2:EE
with a save: 138 MiB, 10 MB compressed).

The client modules are not told and keep their picture. The view repairs itself (every tick has all of it), but
details are sent only when they change (CLIENT.md §5), and what the drifted server sent stands. So the server sends
them all again, one a tick, every `Valhalla::DetailRefreshTicks` (300 ticks, 20 s), marked `DetailRefresh`; a client
that has the same bytes drops them, so nothing is rebuilt in a healthy game. Each round also closes a dialogue window
no dialogue is behind. Not repaired: a container or store window that only the drifted server opened (it closes with
its button), and the session's text (seats' permissions, event lines), which comes from commands, not from the state.

`check-resync.sh GAME WORKDIR SCORES` (with `resync-check/`, a small driver on Valhalla's own crates) makes it happen:
two devices joined over QUIC, the joiner's server gets another XP value in its memory, and the reports, the repair and
what the joiner's client shows afterwards are checked. Measured with Valhalla `6df688d`:

| | demo (15 Hz) | BG2:EE-5e, a save |
|---|---|---|
| server memory; one dump | 24 MiB; 2.6 MB | 138 MiB; 10 MB |
| from the drift to the host's state adopted | 2.7 s | 6.7 s (4.3 s of it the transfer) |
| the joiner's longest frame (it replays what it missed) | 46 ms | 1.7 s |
| its client right again | with the next round, at most 20 s | the same |

In the second case Valhalla (before `76ba915`) repaired three times for one drift: the joiner's hashes of its old state, still under way,
counted as new desyncs. Fixed there; what is left of it is request 49 in the mod repository's `VALHALLA-REQUESTS.md`.

### Resource I/O for a large install

Audited for a ~3 GB, ~20 000-file install read through Valhalla's read-only WASI layer (`romfs`: `path_open`,
`fd_read`, `fd_pread`, `fd_seek`, `fd_readdir`, `path_filestat_get`; at most 64 open files; a lookup miss or a
directory listing scans the ROM's table of contents, so they cost O(entries) each). What changed and why:

| before | now |
|---|---|
| `BIFImporter` reopened the BIF and re-read its entry table for every resource; a resource over 16 KiB kept its own `FILE*` open (`SlicedStream`), so many open resources could exhaust Valhalla's 64 descriptors | `core/Archive/BIFArchive`: the KEY's BIFs are opened once (`KEYImporter` keeps the 16 most recently used open, LRU) through `ByteSource` (`pread` on one descriptor, shared by every stream of that BIF, 64-bit offsets); resources are windows on it (`SourceStream`), resources up to 16 KiB are read into memory at once |
| BIFC (`.cbf`) and `BIF V1.0` were decompressed **whole** into the cache directory (`CachePath`, in memory since the cache moved there) before the first read: hundreds of MB of guest memory for a large compressed BIF | BIFC: the block table is built lazily and only the blocks a read touches are inflated. `BIF V1.0` (one zlib stream): checkpoints (zran style: window + bit offset at deflate block boundaries, about every 1 MiB, at most 64) so a read inflates from the nearest checkpoint, in 64 KiB pages. Both go into one LRU cache of decompressed blocks (`DecompressedCacheSize`, default 16 MiB, 1..1024); nothing is written anywhere |
| BAM/MOS/PVRZ compressed resources (BAMC, MOSC, the EE's PVRZ textures) were decompressed into the cache directory too, which never shrinks: the in-memory cache grew with every texture seen | `DecompressToMemory`: decompressed into a stream that belongs to the resource, freed with it |
| directories without a cache (`Movies`, `Sounds`, `lang/<lang>/sounds`) did a `stat` (and on a miss a case-insensitive `readdir`) on every lookup, i.e. per sound played; under Valhalla each miss scans the ROM | `ImmutableGameData` (default on under WASI): each such folder is listed once and looked up in memory |
| `ftell`/`fseek` (`long`, 32 bits in wasm32) | `fseeko`/`ftello`; a file over 2 GiB is refused by `FileStream` with a message instead of misread (BIFs use `ByteSource`, 64-bit) |
| KEY and BIF counts and offsets trusted (allocation bombs, a resource table outside the file, infinite loops on corrupt BIFC blocks); BIF names with `..` or absolute paths followed | every count capped (KEY: 4096 BIFs, 4 M resources, the file at most 256 MiB; BIF: 1 M files, 64 K tiles), every table and resource checked against the file size, BIFC blocks at most 1 MiB and inflated to exactly their declared size, zlib BIFs capped at the declared size; BIF names leaving the game folder are refused. Fuzz tests: `Test_gemrb_core --gtest_filter='BIFArchive*:KEYFile*'` (20 000 mutated archives and keys each) |

Unchanged on purpose: `dialog.tlk` is read on demand by offset through one `FileStream` (never read whole); `override/` and the KEY are indexed once at start (cached directory sources); saves
are extracted into the in-memory cache. As far as known a stock BG2:EE ships plain `BIFF` archives only, so the compressed paths are
for other games and mods.

### Measurements (synthetic install)

`platforms/wasm/large-install/run-large-install-test.sh NATIVE_BUILD [WASM_BUILD]` (ctest
`gemrb-sim-large-install` runs the native part): `make-bif-install.py` packs the demo's 108 override resources
into `data/BIG.BIF` (BIFF, 6.4 MiB with random filler, named `data\big.bif` in the KEY so the case differs),
`data/blocks.cbf` (BIFC, 8 KiB blocks) and `data/zlib.bif` (`BIF V1.0` with 3 MiB of filler before resources)
behind a new `chitin.key`. Then:

| | result |
|---|---|
| native gemrb-sim (`SIM_ONLY`, static), golden scenarios | 38/38 checkpoints match; 3 BIFs opened once; 49 of 147 64 KiB chunks read (3.1 of 9.2 MiB); decompressed cache 0.8 of 16 MiB, 51 misses, 0 evictions; peak RSS 15 MiB (14 with loose files); ~80 µs per tick (unchanged). The full build (every plugin) reads 53 chunks, 33 MiB RSS |
| wasm gemrb-sim (wasmtime) | 38/38; 49 of 147 chunks; 26.0 MiB linear memory (25.1 with loose files) |
| `valhalla run`, the install bound, from a save, 1 seat | the server read 49 of 147 chunks; its game state hashes equal those with the loose demo bound the same way; the client loads the same save through `ValhallaJoin.py` and mirrors the server (client linear memory 55 MiB) |
| the same with a 400 MiB filler (a 445 MB ROM, read on demand) | 49 of 6451 chunks read; peak RSS of `valhalla` 595 MiB, as with the 31 MB ROM (608 MiB): the archive is not loaded; same game state hashes |
| `valhalla check` on the bound ROM | server replay and rollback PASS; 103 µs per server tick, 26 MiB server memory, snapshot 0.2 ms |
| GemRB start with `GameType = bg2ee` on the extracted BG2:EE 2DA/IDS/CRE/ITM/SPL/EFF (10 492 files in `override/`, an empty KEY and TLK), native and wasm | the engine initialises; it stops, as expected, at the missing `baldur.gam` |

### On the real game (BG2:EE 2.7.3, GOG, unmodded; a save at the game's start, AR0602)

Bound as above (chitin.key, data/, lang/en_US, music: a 2.4 GB `game.hall`), `valhalla` at 562661d:

| | result |
|---|---|
| `valhalla check` | server replay and rollback PASS; server tick 0.95 ms, server memory 133 MiB, snapshot 0.8 ms; client update 36 µs; "client render" 53.7 ms: `check` renders 60 times only after its updates, so the first render, which starts the GUI and loads the save (≈ 3 s), is in that mean. With `ValhallaBenchRenders = 11` it is 85.1 ms, so the steady frame is (85.1 − 53.7) / 10 ≈ 3.1 ms in wasm |
| `valhalla run --size 1280x720 --frames 60` | without hashes 1.0 ms per frame (no renders); `--frame-hashes` 50 ms per frame (a render every frame, the start in the first); `--hashes` 372 ms per frame: it hashes each client's whole memory (≈ 240 MiB) every frame. None of these is the frame time a player sees |
| screen and pointers | the screen follows the display (1365×768 for a 1280×720 view in `run`'s grid); a `--tap` on the inventory button opens the inventory, 864×710, inside the screen |
| native client host (`gemrb-valhalla-client-host`, the same exports), steady render | 2.0–2.9 ms at 1366×768, 4.9–6.0 ms at 1920×1080 (median–mean); per frame the full-screen passes dominate (composing the game buffer and the GUI into the screen, the fog's rectangles, the tile blits), about 11 instructions per pixel |

Imoen's "all white" look in the user's save is her Stoneskin (SPWI408, in the save): GemRB draws stoneskin
with gradient 14 (light grey) on every colour, as the original does; the server's colour stats in the view are
all 14, and the portrait shows the stoneskin icon.

### Not tested without the real thing

On the real install (above), headless only: converting, the data layer, starting from a save, saving and loading in a
session. Not yet: the launcher with the layered game (the menus' save and load, its "Convert files…", whether the
next session continues from the save the launcher kept), the bg5e mod as a layer, two machines with saves (the save
channel to a joiner, a joiner's replica after a load), a Windows family member's data layer, memory use of a long
session (whether 1024 MiB per module is enough), and the save layer's 256 MiB quota over many saves.

## Tests and measurements

- `Test_gemrb_core --gtest_filter='Valhalla*'` (17 tests; saving and loading: "Saves" above): views list the demo's actors with the right
  positions, HP and ownership; two seats' commands apply in (seat, sequence) order whatever their arrival order
  and forged seat, tick and sequence fields; foreign actors, nobody's creatures, missing actors, other seats'
  party slots, batches hiding any of these, forbidden script actions, object references, unknown seats,
  oversized and malformed input are all rejected, reported to the right seat and change nothing; the host tick
  rate; **the golden hashes with the scripted commands sent as seat input**; two server instances fed the same
  input give identical views, hashes and events on all 150 ticks; 20 000 fuzzed inputs (random bytes, bit
  flips, truncations, huge varints) and 20 000 fuzzed views and events decode safely; views stay within
  `view_max`; pause is a seat command. Seats (CLIENT.md §10a): the host owns the party until it assigns members,
  players can neither command unassigned members nor assign, malformed assignments are refused, an assignment
  is hashed and lets the seat command its member and not the host; a reassignment applies before the old
  owner's commands of the same tick; a seat that leaves is no longer heard and its members return to the host
  by a session command; a joining seat gets every party member's details, nobody else does. The combat golden
  run hands protagonist 2 to seat 1 on tick 1 (`CombatSeatsGolden`); without the assignment every checkpoint
  hashes to `CombatGolden`, so the simulation is the single-player one.
- `gemrb-valhalla-smoke` drives `valhalla_server_init`/`valhalla_server_tick` against a fake host linked into
  the same module (definitions take precedence over the `valhalla` imports): four host ticks per simulation
  tick, garbage input from every seat now and then, Valhalla's limits checked where the host would trap.
  ctest runs it for both scenarios; `platforms/wasm/run-valhalla-smoke.sh` runs it under wasmtime and, with
  `NATIVE=…`, compares the output digest with the native build's.  `--play N` runs the configured game with `--seats N`, `--exec T:SLOT:ACTION`
  (seat 0's script action), `--assign T:SLOT:SEAT` (the host's `AssignSeat`), `--join`/`--leave T:SEAT`
  (`player_active`) and `--dump-views FILE` (`--dump-seat N`: that seat's), checking every view's owners and
  active seats against the game; with `--live SOCKET` the seats are clients that connect to a Unix socket
  (`gemrb-valhalla-client-host --live`), active while connected, and each host tick waits for their commands.

| wasmtime 51 (`-W exceptions=y`), x86_64 host shared with other builds | native (GCC 13) | wasm32-wasip1 (clang 23) |
|---|---|---|
| golden checkpoints through the exports (party + combat) | 38/38 | 38/38 |
| output digest (every view and event published), party / combat, view v1 without details | `0x6D7DAC2257B78E1C` / `0x4B62249B53F11C64` | identical |
| the same with view v2 and details (the default since `client-split`), party / combat; since `client-party` the header carries the active seats and the combat run hands protagonist 2 to seat 1 | `0x47CD69EE89283868` / `0x059F9AF3FFAE1A86` | identical |
| garbage inputs rejected and reported, party / combat | 134 / 534 | 134 / 534 |
| linear memory | | 25.1 MiB |
| `gemrb-valhalla-server.wasm` | | 9.8 MB, 4.1 MB stripped (gemrb-sim: 4.0 MB) |

The server module imports exactly the `valhalla` functions above and exports `memory`, `_initialize`,
`valhalla_server_init`, `valhalla_server_tick`. It has not run inside Valhalla itself yet (no `/rom`, below).

**gemrb-sim (simulation only):** The wasm build reproduces all 38 golden checkpoints bit for bit (also after `bg5e`'s regenerated goldens), and so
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

## In the browser

Valhalla's browser host (SPEC §26, `6df688d`) runs the demo; headless Chromium with SwiftShader, 2026-12-22:

- **Loads** (1.3–1.6 s, client 57 MiB of linear memory, Chromium about 1.1 GB in all), reaches the start screen, enters
  the game and plays the area. A name typed into the page's text field arrives (`text_request`); player files answer
  "unavailable", as the client expects. `demo.hall` with its source runes (134 MiB) is too large for the page's library
  (Chrome refuses values over 127 MiB); the demo without them (39 MiB) works.
- **Input**: a session's seat gets the pad only (keyboard keys as a pad), no mouse or keyboard: the pad cursor plays,
  clicks do nothing (request 50).
- **Renderer**: by itself the client composes its frames (`fb_present`), as the adapter is a software one: 7.5–8.8 ms a
  tick and frame. With `?gfx=gpu&gfx2d_gpu=real` it draws with gfx2d and wall masks: 4.1–4.7 ms on WebGL2, 5.9–7.4 ms
  on WebGPU, where SwiftShader itself then managed 6–8 frames a second. The pictures match. A real GPU was not
  available.
- **Speed**: the page draws one frame per server tick, so 15 a second (request 51).
- **A converted game does not run**: the base rune alone (225 MiB) is refused by the library, the data (2.2 GB) can't
  be read as one file, and by URL the host stops at "larger than the 256 MiB download limit" (request 52).

## Missing on the Valhalla side

- ~~`/rom` WASI file access~~: done on Valhalla's side (the ROM at `/`, `server/` for servers).
- ~~**ROM size limits for a real game**~~: done upstream (bind: 16 GiB/4 GiB per file by default, up to 16 TiB
  and 200 000 files; chunked entries read on demand; see "A real game" above). The notes from `e4924fa`:
  Checked in `crates/format` at `e4924fa`:
  - `valhalla bind` caps a bound folder at 1 GiB in total (`HARD_MAX_TOTAL_BYTES`; engines default to 256 MiB,
    4096 files and 64 MiB per file) and 60 000 files, and refuses paths that differ only in letter case or NFC
    form. GemRB looks files up case-insensitively, so any such pair in an install (an override file in two
    spellings, say) must be merged before binding.
  - `valhalla pack` (what `pack-rom.sh` uses) has no total cap but 1 GiB per file (`MAX_FILE_RAW_LEN`), 65 536
    entries and 255-byte paths, and builds the whole ROM in memory (`RomBuilder`), so a 3 GB ROM needs 3 GB+ of
    RAM to pack; every single file (the largest are the movie and music BIFs) must be under 1 GiB.
  - `requirements.memory_max_mb` is at most 4096: the client's linear memory is 64 MiB for the demo; BG2:EE's
    larger areas, tilesets and caches will need more (measure), well inside the cap.
  Raising the bind cap (or streaming the ROM builder) is Valhalla's change to make; until then a BG2:EE ROM can be
  packed (not bound) on a machine with enough memory, or the game data split from the ROM once Valhalla supports
  that.
- Exception handling is in Valhalla's feature list (§5.2, exnref): the server needs it (GemRB throws on
  start-up failures); confirm it is enabled for session servers too, not only single-module ROMs.
- View size (request #5): version 1's records fit a busy area in 64 KiB; snapshot size for multi-hour
  sessions: the simulation is a few tens of MB of linear memory (resource caches included); real BG areas will
  be more, which is request #8/#9's territory.
- Seats joining after init: the server reads `player_count()` once.

## Missing on the GemRB side

- ~~Starting a new real game in a session~~ and ~~importing characters~~ ("A new game" above); not yet: a new game
  over the native link (`GemRBServer`).
- A cache in guest memory, and dropping pointer-keyed or address-dependent state from anything a snapshot
  restore could disturb (the S4 risks list).
- ~~The client module~~ (CLIENT.md M5: `client.wasm` with the GUI, video, input, audio); in the view: equipment appearance, visual effects, area animations; deltas.
- More presentation hooks: journal notices, movies, music changes, screen shake and fades, portrait icons,
  `GameControl::SetDisplayText` (centred messages); a dialogue test (needs a demo area with a talker).
- A per-seat held item in the
  view (`Game::GetHeldItem(seat)`), a per-seat selection (selection is global game state today).
- Policy: `CheckPeerCommand()` lets peers send `SetStat` on actors they command and `PartyGold` changes within
  ±1 000 000 (the record screen and stores use them); a session that must not trust its players would want
  those host-only.
