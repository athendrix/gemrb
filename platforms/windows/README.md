# Headless simulation for Windows (cross-compiled, checked under wine)

`gemrb-sim` (fork/ARCHITECTURE.md, S5) built for Windows from a Linux host with mingw-w64, in the same
`-DSIM_ONLY=ON -DSTATIC_LINK=ON` configuration as the wasm build (`platforms/wasm`): no SDL, Python, audio or
image libraries, one static `.exe`. Its point is the S4 promise that every platform gives the same state
hashes, so the result is checked under wine against the 38 golden checkpoints.

## Commands (Ubuntu 24.04)

```sh
apt-get install -y mingw-w64 win-iconv-mingw-w64-dev libz-mingw-w64-dev wine64
platforms/windows/build-sim.sh ../build-win                 # -> ../build-win/gemrb/sim/gemrb-sim.exe
platforms/windows/run-sim.sh ../build-win/gemrb/sim/gemrb-sim.exe [--sections] [--trace] [--scenario party]
```

`build-sim.sh` configures the normal CMake project with `mingw-toolchain.cmake` (the posix-threads
`x86_64-w64-mingw32-g++-posix`, static libgcc/libstdc++/winpthread) and links mingw's static iconv and zlib.
`MINGW_COMPILER=clang` builds with clang (needs `clang` and `lld`; it uses the posix-threads GCC's
C++ headers and libstdc++). `MINGW_ARCH=i686` builds 32-bit (with `-msse2 -mfpmath=sse`; running it needs `wine32:i386`, i.e.
`dpkg --add-architecture i386`). `run-sim.sh` passes the demo data and a temporary cache as `Z:\...` paths; the
exit status is 0 only when all 38 checkpoints match.

Wine notes: Ubuntu's wine 9.0 aborts at start-up (`free(): invalid pointer`, before running anything) in some
environments with many or large variables, so `run-sim.sh` starts it with `env -i` and a minimal environment.
The time per tick under wine says little: wine's file and console calls go through the wineserver.

## Results (2026-12)

| build | golden checkpoints |
|---|---|
| x86_64, mingw-w64 GCC 13.2 (posix), under wine 9.0 | 38/38, the same hashes as native Linux and wasm |
| i686 (SSE2), mingw-w64 GCC 13.2, under wine 9.0 (wine32) | 38/38 |
| x86_64, clang 18 with mingw-w64's headers and libstdc++ (`MINGW_COMPILER=clang`), under wine 9.0 | 38/38 |

The first build diverged at tick 17 of the party scenario (found with `--trace`, which prints every tick's
hash and per-section hashes: the first differing line was a rabbit's `core`/`runtime`, its position off by one
pixel after a random walk). The cause was a GCC 13.2 code generation bug with `-frounding-math`: a float array
initialised from inexact double constants is emitted with those elements as 8-byte doubles,

```cpp
constexpr std::array<float, 4> t { { 0.000, -0.383, 1.000, 0.707 } };
// .rdata: 00000000 508d976e1283d8bf 0000803f 39b4c876be9fe63f ...  (float, double, float, double)
```

so `PathFinder`'s `dxRand`/`dyRand` direction tables read garbage (`3 * dxRand[15]` was `0x1.c6a7fp+95`, not
1.149). Native GCC 13.3 and clang emit floats. `cmake/Helpers.cmake` now leaves `-frounding-math` out for GCC
older than 13.3 (the simulation never changes the rounding mode, so it only restrained constant folding).
Recompiling every object of the Windows build with and without the flag and comparing the data sections showed
`PathFinder.cpp` as the only affected file.

Floating point: x86_64 always uses SSE2; the i686 build passes `-msse2 -mfpmath=sse` (`core/DetMath.h` refuses
`FLT_EVAL_METHOD != 0`, i.e. x87). In the x86_64 `.exe`, the only GemRB function with x87 instructions is the
controller GUI's `RadialWedgeAt`; the remaining libm calls (mingw's `sin`, `atan2f`, `pow`, ... use x87) are
from presentation code, and `sqrt`/`sqrtf` calls are only GCC's errno fallback after an inline `sqrtsd`.

What the cross build needed besides the toolchain file: lowercase SDK header names (`windows.h`, `shlwapi.h`,
`versionhelpers.h`) and include directory (`platforms/windows`) for a case-sensitive file system, and
win-iconv's `WINICONV_CONST` signature in `Strings/Iconv.h`. `VFS.cpp`'s `DirExists` never restored the path terminator it
swaps in on Windows (now it does). For clang, `Logging/Logging.h` skips its deprecated `printf` declaration
under mingw, whose `stdio.h` defines `printf` inline (clang rejects an attribute after the definition).
