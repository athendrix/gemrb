# Headless simulation for WebAssembly (WASI)

`gemrb-sim` (fork/ARCHITECTURE.md, stage S5) is GemRB's simulation without video, audio, GUI or Python: it
loads the demo game, runs the golden determinism scenarios and prints the state hash at every checkpoint.
This directory builds it for `wasm32-wasip1` and runs it under wasmtime, as the first step towards a Valhalla
session `server` module (fork/VALHALLA.md).

## Toolchain (pinned)

| tool | version | archive SHA-256 |
|---|---|---|
| wasi-sdk | 34.0 (clang 23.1), `wasi-sdk-34.0-x86_64-linux.tar.gz` | `b761e3a0721dbae9c09a0059e5fdb2bf917d1b4a8a7b430fb3b5aafb0984b2c4` |
| wasmtime | 51.0.1, `wasmtime-v51.0.1-x86_64-linux.tar.xz` | `8c811009ab8a6eb455848db88de26b4f907fda6369327eb8f836e2c1c05f48f8` |
| zlib | 1.3.1, `zlib-1.3.1.tar.gz` | `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23` |
| CPython (client) | 3.13.18, `Python-3.13.18.tgz` | `99dbc847fb6a3fb26358370fb4c591215864116ebb584f2b89ab0b74c51dfa2a` |
| libpng (client) | 1.6.44, `libpng-1.6.44.tar.xz` | `60c4da1d5b7f0aa8d158da48e8f8afa9773c1c8baa5d21974df61f1886b8ce8e` |
| FreeType (client) | 2.13.3, `freetype-2.13.3.tar.xz` | `0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289` |
| libogg (client) | 1.3.5, `libogg-1.3.5.tar.gz` | `0eb4b4b9420a0f51db142ba3f9c64b333f826532dc0f48c6410ae51f4799b664` |
| libvorbis (client) | 1.3.7, `libvorbis-1.3.7.tar.xz` | `b33cc4934322bcbf6efcbacf49e3ca01aadbea4114ec9589d1b1e9d20f72954b` |

`fetch-tools.sh [DIR]` downloads them from the official GitHub releases into `DIR` (default `~/tools`, outside
the source tree) and checks the checksums.

## Build and run

```sh
platforms/wasm/fetch-tools.sh ~/tools
WASI_SDK=~/tools/wasi-sdk ZLIB_TARBALL=~/tools/dl/zlib-1.3.1.tar.gz platforms/wasm/build.sh ../build-wasm
WASMTIME=~/tools/wasmtime/wasmtime platforms/wasm/run.sh ../build-wasm/gemrb-sim.wasm
```

`build.sh` compiles zlib's (de)compression core with wasi-sdk, then configures the normal CMake project with
`wasi-toolchain.cmake`, `-DSIM_ONLY=ON -DSTATIC_LINK=ON` and builds the `gemrb-sim` target. `run.sh` preopens
the demo data (`/demo`), the GemRB data directory (`/gemrb`: `override/`, `unhardcoded/`) and an empty, writable
cache (`/cache`) and runs the module; extra arguments go to gemrb-sim (`--sections`, `--scenario party`, ...).
The exit status is 0 only when all 38 checkpoints match the golden hashes.

`build.sh` also builds the Valhalla session server module `gemrb-valhalla-server.wasm` (a reactor exporting
`valhalla_server_init`/`valhalla_server_tick`, fork/VALHALLA.md) and its smoke driver
`gemrb-valhalla-smoke.wasm`, which plays both golden scenarios through those exports against a fake Valhalla
host linked into the same module:

```sh
NATIVE=../build/gemrb/sim/gemrb-valhalla-smoke WASMTIME=~/tools/wasmtime/wasmtime \
	platforms/wasm/run-valhalla-smoke.sh ../build-wasm/gemrb-valhalla-smoke.wasm
```

With `NATIVE` (and `NATIVE_ARGS="-s PluginsPath=..."` for a dynamic-plugin build) it also runs the native
driver and checks that both publish byte-identical views and events.

The same configuration builds natively, for comparison:
`cmake -DSIM_ONLY=ON -DSTATIC_LINK=ON ...`, then `gemrb-sim -c <build>/tester.cfg -s CachePath=/tmp/cache`.

## The client module and the session ROM

`client.wasm` is GemRB with its GUI as a Valhalla client module (fork/CLIENT.md §2 and M5): the `fb` software
video driver presenting with `fb_present`, the host's pointer, keys and pad as GemRB's events, GemRB's mixer
streamed with `audio_stream_track`, and CPython 3.13 for the GUI scripts. Build order, after `fetch-tools.sh`:

```sh
export WASI_SDK=~/tools/wasi-sdk ZLIB_TARBALL=~/tools/dl/zlib-1.3.1.tar.gz
platforms/wasm/build.sh ../build-wasm               # zlib, the simulation, server.wasm
platforms/wasm/build-cpython.sh ../build-cpython    # libpython3.13.a for wasm32-wasip1 (~10 min at -j2)
platforms/wasm/build-client-libs.sh ../build-wasm   # libpng, FreeType, libogg, libvorbis
CPYTHON=../build-cpython platforms/wasm/build-client.sh ../build-wasm   # client.wasm (+ wasm-opt -O3)
VALHALLA=path/to/valhalla platforms/wasm/valhalla/pack-rom.sh ../build-wasm ../build-cpython demo-rom
```

`build-client.sh` runs Binaryen's `wasm-opt -O3` when `BINARYEN` (default `~/tools/binaryen`, version 125 was
used) is there; without it the module works, a little slower. The C libraries are built with
`-mllvm -wasm-enable-sjlj` (libpng's and FreeType's `setjmp` error handling over wasm exceptions, linked with
`-lsetjmp`) and `-msimd128` (Valhalla allows `simd128`, not relaxed SIMD).

`pack-rom.sh BUILD CPYTHON OUT` makes the game as Valhalla runes (its SPEC §28.1 layers): `OUT/engine.rune`
(`pack-engine.sh`: `manifest.toml` and both modules at the top; under `server/` everything both modules read, since a
server module sees only that part: `server/gemrb` GemRB's GUI scripts, override and unhardcoded data,
`server/gemrb.cfg`; `client/gemrb.cfg`; `python/` the stdlib subset listed in `valhalla/stdlib.txt`, precompiled),
`OUT/demo.rune` (the demo under `server/game`, an upper rune on the engine) and `OUT.hall`, both bundled. The CLI was
built from the read-only Valhalla clone into a separate target directory (`cargo build --release --target-dir ...`),
leaving the clone untouched. Then:

```sh
valhalla check demo-rom.hall                       # server replay and rollback, timings
valhalla run demo-rom.hall --size 1280x720 --frames 120 --screenshot shot.png --tap 60:620,20 --audio out.wav
```

`--tap` takes safe-area units (the manifest's `logical_size`: 640×480 for the demo, 1024×768 for the BG2:EE ROM), measured on the presented frame, so a tap lands on the same GUI spot at every `--size`. `valhalla run` renders the clients (where GemRB's
frame, and so its GUI, runs) only every tick with `--hashes FILE`, otherwise once at the end for
`--screenshot`: script a GUI that must react between taps with `--hashes`. For example, a new demo, its
chapter screen closed with Done, then a tap to walk:
`valhalla run demo-rom.hall --frames 280 --hashes h.txt --tap 30:320,260 --tap 130:192,420 --tap 170:240,160 --screenshot walk.png`. For timing the steady render,
`ValhallaBenchRenders = N` in `client/gemrb.cfg` (`EXTRA_CLIENT_CFG`) runs N engine frames per render.

Sizes and times for the demo are in fork/CLIENT.md (Measurements).

## A real game (BG2:EE): a converter rune, the player's files as layers

The player's own install becomes the game through a converter rune (Valhalla SPEC §28.8; fork/VALHALLA.md, "A real
game", has the design, the checks and the measurements; the user's guide is the mod repository's
`docs/testing/valhalla-bg2ee-fedora.md`):

```sh
V=platforms/wasm/valhalla
VALHALLA=path/to/valhalla $V/pack-converter.sh ../build-wasm ../build-cpython bg2ee-converter.rune
valhalla convert bg2ee-converter.rune "$GAME/chitin.key" "$GAME/engine.lua" "$GAME/lang/en_US" "$GAME/music" "$GAME/scripts" -o bg2ee.rune
$V/make-data-layer.sh "$GAME" bg2ee.rune bg2ee-data.rune             # data/ (over the converter's 2 GiB of input)
PLAYERS=2 $V/make-save-layer.sh "$SAVE" bg2ee-data.rune bg2ee-2p.rune # a save to start from, the seats
valhalla run bg2ee-2p.rune --players 2 --frames 600 --screenshot shot.png
```

`pack-converter.sh` builds `converter/convert.c` (a WASI command) and puts it with the engine (`stage-engine.sh`,
`game/manifest.toml`, `game/server.cfg`, `game/client.cfg`) into one rune; it holds no game data. `valhalla convert`
runs it in Valhalla's sandbox: it checks the install (a `chitin.key`, BG2:EE by `engine.lua` and the KEY, not the
classic layout, the archives all there or none) and writes the engine and the game's small files into the base rune;
the same converter rune and the same files give the same rune on every machine (`--verify`). `make-mod-layer.py
VANILLA MODDED OUT` turns a WeiDU install into a copy of the game into an upper rune (added and changed files,
whiteouts for deleted ones). `valhalla run` finds the parent runes next to the top one (or `--layer DIR`).
GemRB's saves in a session go to the server's save layer (fork/VALHALLA.md, "Saves").

`pack-game-rom.sh BUILD CPYTHON GAME OUT [SAVE]` is the other way: the folder as it is on an engine rune with an
`[engine]` section (`pack-engine.sh`), bundled into `OUT/game.hall` (with `SAVE` and `PLAYERS` inside the game rune);
two copies are then one game only if every file matches. `GAME_TYPE` (default `bg2ee`), `NAME`, `ID`, `MEMORY_MB`,
`EXTRA_SERVER_CFG`/`EXTRA_CLIENT_CFG` (e.g. `ValhallaIOStats = 1`: the server logs what it read from the archives).

`gemrb-valhalla-smoke --play N` runs whatever game the `-s` settings name (e.g. `ValhallaLoadSave`) through the
server exports for N ticks without the golden scenarios, checking every view: a quick check of a real save under
wasmtime before packing a ROM (`--seats N`, default 2; each seat must get a party member).

**The large-install test** (no game needed):

```sh
VALHALLA=path/to/valhalla CPYTHON=../build-cpython platforms/wasm/large-install/run-large-install-test.sh ../build ../build-wasm
```

packs the demo into a plain BIF over the chunking threshold, a BIFC and a zlib BIF behind a `chitin.key`
(`make-bif-install.py`), runs the golden scenarios on it natively and in wasm, then packs it and the loose demo
with `pack-game-rom.sh` and plays both from a save under `valhalla run`: the game state hashes must agree and the
server must have read only part of the archives (49 of 147 chunks). Without `VALHALLA` or the wasm build it
runs the parts it can; ctest runs the native part (`gemrb-sim-large-install`).

**The converter test** (no game needed): `VALHALLA=path/to/valhalla large-install/run-converter-test.sh ../build-wasm
../build-cpython` makes a BG2:EE-shaped install of the demo (`make-bif-install.py --bg2ee`) and checks the converter
on it: two copies convert to the same runes, the split game (base plus data layer) plays like the demo ROM and passes
`valhalla check`, what it refuses (no KEY, another game, the classic layout, missing or damaged archives, a KEY naming
a path out of the game, names differing in case), a synthetic mod as a layer (with a whiteout), and saving and loading
in a session (`large-install/run-save-test.sh GAME.rune WORK`, which also runs on a real converted game).



## What the wasm build needs

- **Static plugins** (`STATIC_LINK`): no `dlopen`; plugins register from static initialisers, so the runner
  links `gemrb_core` and the plugins with `--whole-archive`. `SIM_ONLY` limits the plugins to what the
  simulation loads (see `gemrb/plugins/CMakeLists.txt`) and skips SDL, Python, OpenAL, FreeType, libpng and
  Vorbis entirely.
- **No threads**: wasi-sdk's `wasm32-wasip1` libc++ has `std::thread`, but `pthread_create` fails. Nothing
  starts one: deterministic mode runs the pathfinder on the calling thread, the null audio driver ("none")
  gets no ambient/music threads, and gemrb-sim logs synchronously (`ToggleLogging(..., synchronous)`).
- **C++ exceptions**: built with `-fwasm-exceptions -mllvm -wasm-use-legacy-eh=false` (standard exception
  handling with `exnref`), which wasi-sdk 34 links against its exception-enabled libc++/libc++abi/libunwind
  and which both wasmtime (`-W exceptions=y`) and Valhalla (SPEC §5.2) accept. GemRB reports start-up errors
  by throwing, so `-fno-exceptions` would have needed source changes.
- **No sockets**: WASI preview 1 cannot create sockets or resolve names; `SocketTransport` reports an error
  there (the lockstep prototype's TCP transport is not used by a session server).
- **Files**: plain WASI file access to preopened directories; `mmap` is absent, so `MappedFileMemoryStream`
  is not built and files are read with ordinary streams.
- **Clocks**: the simulation does not read them in deterministic mode; gemrb-sim reads the monotonic clock
  only to report the time per tick.

## Results (2026-12, x86_64 Linux host, shared with other builds)

| | native (GCC 13, `-O2`, static) | wasm32-wasip1 under wasmtime 51 (clang 23, `-O3`) |
|---|---|---|
| golden checkpoints | 38/38 | 38/38 (same hashes, bit for bit) |
| time per tick (party / combat) | ~180 / ~190 µs | ~1060 / ~1160 µs (before the fixes below: now ~1.2× native) |
| whole run (start, 2 × 450 ticks, 38 hashes) | 0.19 s | 1.1 s |
| memory | 14 MB peak RSS | 25 MiB linear memory (final = peak); 54 MB wasmtime RSS |
| binary | | 9.7 MB, 4.0 MB without debug info and names (3.6 MB code, 0.34 MB data) |

Re-checked after merging `bg5e` (S3 finish, 5e multiclassing; goldens regenerated there: party ends at
`0x1F61FA1C1DA9C27C`, combat at `0xD53D58757FF761BE`): native and wasm again print the same 38 hashes, all
equal to the new table; 25.1 MiB linear memory (times on a busier host: ~390 µs native, ~1.5 ms wasm per tick).

WASI imports used: `args_*`, `environ_*`, `clock_time_get`, `fd_{close,fdstat_get,fdstat_set_flags,filestat_get,pread,prestat_*,read,
readdir,seek,write}`, `path_{create_directory,filestat_get,open,readlink,remove_directory,rename,unlink_file}`,
`poll_oneoff`, `proc_exit`. The writes are the cache directory and `gemrb_path.txt` in the game directory.

## Performance: why the wasm build was 5–6× slower, and what fixed it

Measured on the same host in one session (4 shared cores, other builds running; time per tick, ticks only:
neither loading nor the checkpoint hashes, which gemrb-sim times separately; three runs each):

| | native (GCC 13.3, `-O3`) | wasm under wasmtime 51, `RUST_BACKTRACE=1` | wasm, no backtraces |
|---|---|---|---|
| before (`4337bff`), party / combat | 178–192 / 199–209 µs | 1160–1240 / 1300–1310 µs | 420–475 / 445–475 µs |
| after, party / combat | 62–69 / 63–80 µs | 79–96 / 84–94 µs | 75–89 / 78–89 µs |

All 38 checkpoints match in every row. Native got ~2.8× faster (the same misses cost syscalls there), wasm ~14× (~5.5× without backtraces);
wasm is now ~1.15–1.2× native, down from 5–6× (~2.3× without backtraces).

1. **Rust backtraces for every failed WASI call** (×3). With `RUST_BACKTRACE=1` in the environment (set in many
   CI and developer shells), wasmtime captures a host backtrace (`_Unwind_Find_FDE`, `Backtrace::create`) for
   each WASI call that returns an error, such as the `ENOENT` of a resource probe. `run.sh` now sets
   `RUST_LIB_BACKTRACE=0`, which wins for library backtraces and keeps them for panics. An embedder
   (Valhalla) should make sure failed host calls stay cheap the same way.
2. **Resource probes for files that do not exist, every tick** (half of the remaining time: ~47% of the samples
   were in the kernel, wasmtime's WASI layer and libc). `GameData::LoadTable` cached the tables it found but not
   the misses, and rules code asks for optional tables the demo does not have several times per actor and tick
   (`encmod` for every encumbrance check, `dstable`, `intoxcon`); `GetFactoryResource` likewise re-probed the
   rabbit's missing `RABBg16` animation in every combat tick. Each miss walked every uncached search path:
   `access`, `stat` per path component, a `ResolveCase` directory scan, which under WASI are host calls
   (`path_filestat_get`, `path_open` + `fd_readdir`). Both now remember misses. A party tick made 24–144 WASI
   calls, now almost always none; a whole run makes 9 100 file system calls instead of 82 000 (native strace).
3. **Fog of war helpers that could not be inlined** (~7% of the wasm samples): `Bitmap::operator[]` called libc's
   `std::div`, and `SearchmapPoint::operator+`/`Size::Size` lived in `Region.cpp`; `Map::ExploreMapChunk` calls
   them for every tile it looks at. Now inline.

What was not the problem: Cranelift already optimises (`-O opt-level=2` is wasmtime's default), and the compiled
module is cached (`~/.cache/wasmtime`, on by default: the first run spends ~2.7 s compiling, later runs load it in
~0.1 s; `wasmtime compile` + `--allow-precompiled` gives the same). The module is built with `-O3`. Binaryen's
`wasm-opt -O3` (version 125) on top made no measurable difference (72–75 vs 72–77 µs party) and is not used.
No exceptions are thrown during ticks; the deterministic maths (`core/DetMath`) and the hashing do not show in
profiles (the hashes are computed only at checkpoints, outside the tick timing). What remains is the simulation
itself: `Map::ExploreMapChunk` (the fog of war, ~30% of a tick on both), then the pathfinder and scripts.

How it was measured: `perf record` on native gemrb-sim and on `wasmtime run --profile=perfmap` (Ubuntu's perf 6.8
works in this VM), `WASMTIME_LOG=wasmtime_wasi=trace` to count WASI calls between the two
`clock_time_get` calls that bracket each tick, and `strace -f -e trace=file` natively.
