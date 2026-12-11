#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Cross-compiles gemrb-sim, the headless simulation (fork/ARCHITECTURE.md, S5), for Windows with
# mingw-w64 from a Linux host. See platforms/windows/README.md.
#
#   build-sim.sh [BUILD_DIR]    (default: build-win next to the source tree)
#
# Environment:
#   MINGW_ARCH      x86_64 (default) or i686
#   MINGW_COMPILER  gcc (default) or clang
#   JOBS            parallel compile jobs (default 2)
#
# Needs (Debian/Ubuntu): mingw-w64 (posix-threads GCC), win-iconv-mingw-w64-dev, libz-mingw-w64-dev;
# wine64 to run the result (run-sim.sh).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
BUILD="${1:-$SRC/../build-win}"
MINGW_ARCH="${MINGW_ARCH:-x86_64}"
MINGW_COMPILER="${MINGW_COMPILER:-gcc}"
JOBS="${JOBS:-2}"
SYSROOT="/usr/$MINGW_ARCH-w64-mingw32"
for lib in libiconv.a libz.a; do
	[ -f "$SYSROOT/lib/$lib" ] || { echo "no $SYSROOT/lib/$lib (install win-iconv-mingw-w64-dev libz-mingw-w64-dev)" >&2; exit 1; }
done
mkdir -p "$BUILD"

# the static archives, not the import libraries of the DLLs, so the .exe stands alone
cmake -S "$SRC" -B "$BUILD" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="$HERE/mingw-toolchain.cmake" -DMINGW_ARCH="$MINGW_ARCH" -DMINGW_COMPILER="$MINGW_COMPILER" \
	-DCMAKE_BUILD_TYPE=Release -DUSE_LTO=OFF \
	-DSIM_ONLY=ON -DSTATIC_LINK=ON \
	-DIconv_INCLUDE_DIR="$SYSROOT/include" -DIconv_LIBRARY="$SYSROOT/lib/libiconv.a" \
	-DZLIB_INCLUDE_DIR="$SYSROOT/include" -DZLIB_LIBRARY="$SYSROOT/lib/libz.a"
ninja -C "$BUILD" -j "$JOBS" gemrb-sim
ls -l "$BUILD/gemrb/sim/gemrb-sim.exe"
