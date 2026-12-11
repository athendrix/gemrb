#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Builds the Valhalla client module (client.wasm) and its smoke driver for wasm32-wasip1
# (fork/CLIENT.md, M5) in a build directory build.sh configured, then optimises both with
# wasm-opt -O3 when Binaryen is there (about 18% less frame time, a third of the size).
#
#   build-client.sh [BUILD_DIR]     (default: build-wasm next to the source tree)
#
# Environment: WASI_SDK as for build.sh; BINARYEN (default ~/tools/binaryen); JOBS (default 2).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
BUILD="${1:-$SRC/../build-wasm}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
BINARYEN="${BINARYEN:-$HOME/tools/binaryen}"
JOBS="${JOBS:-2}"
[ -f "$BUILD/gemrb/build.ninja" ] || { echo "run build.sh $BUILD first" >&2; exit 1; }
ninja -C "$BUILD/gemrb" -j "$JOBS" gemrb-valhalla-client gemrb-valhalla-client-smoke
for module in gemrb-valhalla-client gemrb-valhalla-client-smoke; do
	cp "$BUILD/gemrb/gemrb/client/$module" "$BUILD/$module.wasm"
	if [ -x "$BINARYEN/bin/wasm-opt" ]; then
		# exceptions (exnref) and the other features the module uses are kept as they are
		"$BINARYEN/bin/wasm-opt" --all-features -O3 --strip-debug "$BUILD/$module.wasm" -o "$BUILD/$module.opt.wasm"
	else
		"$WASI_SDK/bin/llvm-strip" -o "$BUILD/$module.opt.wasm" "$BUILD/$module.wasm"
	fi
	ls -l "$BUILD/$module.wasm" "$BUILD/$module.opt.wasm"
done
