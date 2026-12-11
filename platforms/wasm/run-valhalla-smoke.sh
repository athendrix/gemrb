#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Runs gemrb-valhalla-smoke (fork/VALHALLA.md) under wasmtime: both golden scenarios through the
# session server's Valhalla exports, each in a fresh instance with a cache of its own. With
# NATIVE=<path to the native gemrb-valhalla-smoke> it runs that too and checks that both print
# the same output digest, i.e. publish byte-identical views and events.
#
#   run-valhalla-smoke.sh BUILD_DIR/gemrb-valhalla-smoke.wasm
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
WASM="${1:?usage: run-valhalla-smoke.sh GEMRB_VALHALLA_SMOKE_WASM}"
WASMTIME="${WASMTIME:-$HOME/tools/wasmtime/wasmtime}"
status=0
for scenario in party combat; do
	cache="$(mktemp -d)"
	out="$("$WASMTIME" run -W exceptions=y \
		--dir "$SRC/demo::/demo" --dir "$SRC/gemrb::/gemrb" --dir "$cache::/cache" \
		"$WASM" --quiet --scenario "$scenario" \
		-s GameType=demo -s GamePath=/demo -s GemRBPath=/gemrb -s CachePath=/cache -s SavePath=/cache)" || status=1
	rm -rf "$cache"
	echo "$out"
	if [ -n "${NATIVE:-}" ]; then
		cache="$(mktemp -d)"
		native="$("$NATIVE" --quiet --scenario "$scenario" -s GameType=demo -s GamePath="$SRC/demo" \
			-s GemRBPath="$SRC/gemrb" -s CachePath="$cache" -s SavePath="$cache" ${NATIVE_ARGS:-})" || status=1
		rm -rf "$cache"
		wasmDigest="$(echo "$out" | grep -o 'digest 0x[0-9A-F]*')"
		nativeDigest="$(echo "$native" | grep -o 'digest 0x[0-9A-F]*')"
		if [ "$wasmDigest" = "$nativeDigest" ]; then
			echo "$scenario: native and wasm published identical views and events ($wasmDigest)"
		else
			echo "$scenario: DIGESTS DIFFER: native $nativeDigest, wasm $wasmDigest"
			status=1
		fi
	fi
done
exit $status
