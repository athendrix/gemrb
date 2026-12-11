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
| time per tick (party / combat) | ~180 / ~190 µs | ~1060 / ~1160 µs |
| whole run (start, 2 × 450 ticks, 38 hashes) | 0.19 s | 1.1 s |
| memory | 14 MB peak RSS | 25 MiB linear memory (final = peak); 54 MB wasmtime RSS |
| binary | | 9.7 MB, 4.0 MB without debug info and names (3.6 MB code, 0.34 MB data) |

Re-checked after merging `bg5e` (S3 finish, 5e multiclassing; goldens regenerated there: party ends at
`0x1F61FA1C1DA9C27C`, combat at `0xD53D58757FF761BE`): native and wasm again print the same 38 hashes, all
equal to the new table; 25.1 MiB linear memory (times on a busier host: ~390 µs native, ~1.5 ms wasm per tick).

WASI imports used: `args_*`, `environ_*`, `clock_time_get`, `fd_{close,fdstat_get,fdstat_set_flags,prestat_*,read,
readdir,seek,write}`, `path_{create_directory,filestat_get,open,readlink,remove_directory,rename,unlink_file}`,
`poll_oneoff`, `proc_exit`. The writes are the cache directory and `gemrb_path.txt` in the game directory.

The wasm run is ~6× slower per tick than native; not investigated yet (candidates: wasi-libc's allocator,
`-O3` without LTO, resource loading through WASI calls during ticks).
