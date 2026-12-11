#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds the Valhalla client module (client.wasm: GemRB with its GUI, the "fb" video driver and
# CPython, fork/CLIENT.md M5) for wasm32-wasip1 in the build directory build.sh configured (the
# client's plugins and CPython are linked into client.wasm only), then optimises it with
# wasm-opt -O3 when Binaryen is there.
#
#   build-client.sh [BUILD_DIR]     (default: build-wasm next to the source tree)
#
# Run build.sh and build-client-libs.sh first.
#
# Environment: WASI_SDK as for build.sh; CPYTHON (default: build-cpython next to the source
# tree, as build-cpython.sh makes it); BINARYEN (default ~/tools/binaryen); JOBS (default 2).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
BUILD="${1:-$SRC/../build-wasm}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
BINARYEN="${BINARYEN:-$HOME/tools/binaryen}"
JOBS="${JOBS:-2}"
CPYTHON="${CPYTHON:-$SRC/../build-cpython}"
[ -f "$BUILD/gemrb/build.ninja" ] || { echo "run build.sh $BUILD first" >&2; exit 1; }
[ -f "$CPYTHON/host/libpython3.13.a" ] || { echo "run build-cpython.sh $CPYTHON first" >&2; exit 1; }
[ -f "$BUILD/clientlibs/lib/libpng16.a" ] || { echo "run build-client-libs.sh $BUILD first" >&2; exit 1; }
CPYTHON="$(cd "$CPYTHON" && pwd)"
cmake -S "$SRC" -B "$BUILD/gemrb" -DVALHALLA_CLIENT=ON -DCPYTHON_WASI_DIR="$CPYTHON" \
	-DCLIENT_LIBS_DIR="$BUILD/clientlibs" > /dev/null
ninja -C "$BUILD/gemrb" -j "$JOBS" gemrb-valhalla-client
module=gemrb-valhalla-client
cp "$BUILD/gemrb/gemrb/client/$module" "$BUILD/$module.wasm"
if [ -x "$BINARYEN/bin/wasm-opt" ]; then
	# exceptions (exnref) and the other features the module uses are kept as they are
	"$BINARYEN/bin/wasm-opt" --all-features -O3 --strip-debug "$BUILD/$module.wasm" -o "$BUILD/$module.opt.wasm"
else
	"$WASI_SDK/bin/llvm-strip" -o "$BUILD/$module.opt.wasm" "$BUILD/$module.wasm"
fi
ls -l "$BUILD/$module.wasm" "$BUILD/$module.opt.wasm"
