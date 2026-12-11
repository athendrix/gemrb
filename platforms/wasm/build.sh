#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds gemrb-sim, the headless simulation, for wasm32-wasip1 (fork/ARCHITECTURE.md, S5), and
# the Valhalla session server module with its smoke driver (fork/VALHALLA.md).
#
#   build.sh [BUILD_DIR]        (default: build-wasm next to the source tree)
#
# Environment (fetch-tools.sh installs the pinned versions):
#   WASI_SDK      wasi-sdk directory (default ~/tools/wasi-sdk)
#   ZLIB_TARBALL  zlib source tarball (default ~/tools/dl/zlib-1.3.1.tar.gz)
#   JOBS          parallel compile jobs (default 2)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
BUILD="${1:-$SRC/../build-wasm}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
ZLIB_TARBALL="${ZLIB_TARBALL:-$HOME/tools/dl/zlib-1.3.1.tar.gz}"
JOBS="${JOBS:-2}"
[ -x "$WASI_SDK/bin/clang" ] || { echo "no wasi-sdk at $WASI_SDK (run fetch-tools.sh)" >&2; exit 1; }
[ -f "$ZLIB_TARBALL" ] || { echo "no zlib tarball at $ZLIB_TARBALL (run fetch-tools.sh)" >&2; exit 1; }
mkdir -p "$BUILD"
BUILD="$(cd "$BUILD" && pwd)"

# zlib: only the (de)compression core, which is all ZLibManager uses
ZLIB="$BUILD/zlib"
if [ ! -f "$ZLIB/lib/libz.a" ]; then
	rm -rf "$ZLIB" && mkdir -p "$ZLIB/src" "$ZLIB/obj" "$ZLIB/lib" "$ZLIB/include"
	tar xzf "$ZLIB_TARBALL" -C "$ZLIB/src" --strip-components=1
	objs=()
	for f in adler32 compress crc32 deflate infback inffast inflate inftrees trees uncompr zutil; do
		"$WASI_SDK/bin/clang" --target=wasm32-wasip1 -O2 -fwasm-exceptions -mllvm -wasm-use-legacy-eh=false \
			-c "$ZLIB/src/$f.c" -o "$ZLIB/obj/$f.o"
		objs+=("$ZLIB/obj/$f.o")
	done
	"$WASI_SDK/bin/llvm-ar" rcs "$ZLIB/lib/libz.a" "${objs[@]}"
	cp "$ZLIB/src/zlib.h" "$ZLIB/src/zconf.h" "$ZLIB/include/"
fi

cmake -S "$SRC" -B "$BUILD/gemrb" -G Ninja \
	-DCMAKE_TOOLCHAIN_FILE="$HERE/wasi-toolchain.cmake" -DWASI_SDK="$WASI_SDK" \
	-DCMAKE_BUILD_TYPE=Release -DUSE_LTO=OFF \
	-DSIM_ONLY=ON -DSTATIC_LINK=ON \
	-DZLIB_INCLUDE_DIR="$ZLIB/include" -DZLIB_LIBRARY="$ZLIB/lib/libz.a"
# the runner, the Valhalla session server module and its smoke driver (fork/VALHALLA.md)
ninja -C "$BUILD/gemrb" -j "$JOBS" gemrb-sim gemrb-valhalla-server gemrb-valhalla-smoke
# the modules, and copies without debug information and names
for module in gemrb-sim gemrb-valhalla-server gemrb-valhalla-smoke; do
	cp "$BUILD/gemrb/gemrb/sim/$module" "$BUILD/$module.wasm"
	"$WASI_SDK/bin/llvm-strip" -o "$BUILD/$module.stripped.wasm" "$BUILD/$module.wasm"
	ls -l "$BUILD/$module.wasm" "$BUILD/$module.stripped.wasm"
done
