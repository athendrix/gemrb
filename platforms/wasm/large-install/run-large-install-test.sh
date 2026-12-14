#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The synthetic large-install test (fork/VALHALLA.md, "A real game"): the demo game with its
# resources packed into the three BIF formats behind a chitin.key (make-bif-install.py), one BIF
# larger than Valhalla's 4 MiB chunking threshold, one BIFC, one zlib BIF. It checks that GemRB
# resolves and reads every resource from the archives, by position, reading only part of them:
#
#   1. native gemrb-sim: the golden scenarios match on the install; what was read (--io-stats)
#      and the peak resident memory;
#   2. wasm gemrb-sim under wasmtime (with WASM_BUILD): the same, with the wasm's linear memory;
#   3. Valhalla (with VALHALLA, WASM_BUILD holding client and server, and CPYTHON): the install
#      bound to the engine ROM (pack-game-rom.sh) and played from a save with `valhalla run`;
#      the game's state hashes must equal those from the demo's loose files bound the same way,
#      and the server reports (ValhallaIOStats) how many 64 KiB chunks of the archives it read.
#
#   run-large-install-test.sh NATIVE_BUILD [WASM_BUILD]
#
# NATIVE_BUILD is a native build directory (gemrb/sim/gemrb-sim, gemrb/plugins). Environment:
# WASMTIME (default ~/tools/wasmtime/wasmtime), VALHALLA (the valhalla CLI; step 3 is skipped
# without it), CPYTHON (build-cpython.sh's directory, for step 3), FRAMES (step 3, default 90),
# KEEP (a directory to keep the generated files in; default a temporary one, removed).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../.." && pwd)"
NATIVE="$(cd "${1:?usage: run-large-install-test.sh NATIVE_BUILD [WASM_BUILD]}" && pwd)"
WASM_BUILD="${2:-}"
WASMTIME="${WASMTIME:-$HOME/tools/wasmtime/wasmtime}"
FRAMES="${FRAMES:-90}"
if [ -n "${KEEP:-}" ]; then
	WORK="$KEEP"
	rm -rf "$WORK"
	mkdir -p "$WORK"
else
	WORK="$(mktemp -d)"
	trap 'rm -rf "$WORK"' EXIT
fi
SIM="$NATIVE/gemrb/sim/gemrb-sim"
PLUGINS="$NATIVE/gemrb/plugins/"
[ -x "$SIM" ] || { echo "no $SIM: build gemrb-sim first" >&2; exit 1; }
status=0
fail() {
	echo "FAILED: $*"
	status=1
}

python3 -I "$HERE/make-bif-install.py" "$SRC/demo" "$WORK/install"
total=$(du -sb "$WORK/install/data" | cut -f1)

# 1. native, with the peak resident memory of the run
echo "== native gemrb-sim on the install"
mkdir -p "$WORK/cache-native"
python3 -I - "$WORK/native.log" "$SIM" -s GameType=demo -s GamePath="$WORK/install" -s GemRBPath="$SRC/gemrb" \
	-s PluginsPath="$PLUGINS" -s CachePath="$WORK/cache-native" -s SavePath="$WORK/cache-native" --io-stats <<'PY' || fail "native run"
import resource, subprocess, sys
with open(sys.argv[1], "w") as log:
    code = subprocess.call(sys.argv[2:], stdout=log, stderr=subprocess.STDOUT)
print(f"peak resident memory: {resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss / 1024:.1f} MiB")
sys.exit(code)
PY
grep -E "checkpoints|io:|decompressed|tick$|per tick" "$WORK/native.log" || true
[ "$(grep -c '19/19 checkpoints match' "$WORK/native.log")" = 2 ] || fail "native: golden hashes differ on the install"
grep -q "3 files opened" "$WORK/native.log" || fail "native: the three BIFs were not all opened"

# 2. wasm under wasmtime
if [ -n "$WASM_BUILD" ] && [ -f "$WASM_BUILD/gemrb-sim.wasm" ] && [ -x "$WASMTIME" ]; then
	echo "== wasm gemrb-sim on the install (wasmtime)"
	mkdir -p "$WORK/cache-wasm"
	RUST_LIB_BACKTRACE=0 "$WASMTIME" run -W exceptions=y --dir "$WORK/install::/game" --dir "$SRC/gemrb::/gemrb" \
		--dir "$WORK/cache-wasm::/cache" "$WASM_BUILD/gemrb-sim.wasm" -s GameType=demo -s GamePath=/game -s GemRBPath=/gemrb \
		-s CachePath=/cache -s SavePath=/cache --io-stats > "$WORK/wasm.log" 2>&1 || fail "wasm run"
	grep -E "checkpoints|io:|decompressed|linear memory" "$WORK/wasm.log" || true
	[ "$(grep -c '19/19 checkpoints match' "$WORK/wasm.log")" = 2 ] || fail "wasm: golden hashes differ on the install"
else
	echo "== wasm: skipped (no WASM_BUILD/gemrb-sim.wasm or wasmtime)"
fi

# 3. Valhalla: the install bound to the engine ROM, against the loose demo bound the same way
if [ -n "${VALHALLA:-}" ] && [ -n "$WASM_BUILD" ] && [ -f "$WASM_BUILD/gemrb-valhalla-client.opt.wasm" ] && [ -n "${CPYTHON:-}" ]; then
	echo "== Valhalla: bound ROMs played from a save"
	mkdir -p "$WORK/saves"
	"$SIM" -s GameType=demo -s GamePath="$SRC/demo" -s GemRBPath="$SRC/gemrb" -s PluginsPath="$PLUGINS" \
		-s CachePath="$WORK/cache-native" -s SavePath="$WORK/saves" --new-game --party protagon,protagon --ticks 30 \
		--save Valhalla > "$WORK/save.log" 2>&1 || fail "making the save"
	save="$(find "$WORK/saves/save" -mindepth 1 -maxdepth 1 -type d -name '*-Valhalla' | head -1)"
	# the loose demo as the game folder: what a ROM made with pack-rom.sh reads (without the
	# demo's own GemRB files, which bind would refuse or are not the game's)
	mkdir -p "$WORK/loose"
	cp -R "$SRC/demo/." "$WORK/loose/"
	rm -f "$WORK/loose/tester.cfg" "$WORK/loose/GemRB.log" "$WORK/loose/gemrb_console.txt" "$WORK/loose/gemrb_path.txt"
	for game in install loose; do
		# the real game's engine rune (its manifest and configs: saves under the game, the newest
		# one started from) with the demo's GUI scripts
		EXTRA_SERVER_CFG="ValhallaIOStats = 1" GAME_TYPE=demo NAME="GemRB demo ($game)" ID="org.gemrb.test.$game" \
			MANIFEST="$SRC/platforms/wasm/valhalla/game/manifest.toml" SERVER_CFG="$SRC/platforms/wasm/valhalla/game/server.cfg" \
			CLIENT_CFG="$SRC/platforms/wasm/valhalla/game/client.cfg" \
			"$SRC/platforms/wasm/valhalla/pack-game-rom.sh" "$WASM_BUILD" "$CPYTHON" "$WORK/$game" "$WORK/rom-$game" "$save" \
			> "$WORK/pack-$game.log" 2>&1 || { cat "$WORK/pack-$game.log"; fail "packing the $game ROM"; continue; }
		(cd "$WORK" && "$VALHALLA" run "rom-$game/game.hall" --frames "$FRAMES" --players 1 > "run-$game.log" 2>&1) ||
			fail "valhalla run ($game)"
		grep -E "frames in|io at host tick $((FRAMES > 64 ? 64 : 1)):" "$WORK/run-$game.log" || true
		grep -q "valhalla_server_init failed\|could not load\|no savegame" "$WORK/run-$game.log" && fail "$game: the server did not start"
	done
	"$VALHALLA" info "$WORK/rom-install/game.hall" | grep -E "Chunked server/game|chunked\)" || true
	# the game's state hash (GemRB's), not Valhalla's hash of the module's memory: that one
	# differs with how the game's files are stored, the game must not
	a="$(grep -o 'io at host tick [0-9]*: game state 0x[0-9A-F]*' "$WORK/run-install.log" | tr '\n' ' ' || true)"
	b="$(grep -o 'io at host tick [0-9]*: game state 0x[0-9A-F]*' "$WORK/run-loose.log" | tr '\n' ' ' || true)"
	if [ -n "$a" ] && [ "$a" = "$b" ]; then
		echo "Valhalla: the bound install and the loose demo give the same game states ($(echo "$a" | grep -o '0x[0-9A-F]*' | tail -1) at the end)"
	else
		fail "Valhalla: game states differ: install '$a', loose '$b'"
	fi
	# only a part of the archives was read
	chunks="$(grep -o 'io at host tick [0-9]*: .* distinct 64 KiB chunks of [0-9]*' "$WORK/run-install.log" | tail -1 || true)"
	read -r touched of <<< "$(echo "$chunks" | sed -E 's/.* ([0-9]+) distinct 64 KiB chunks of ([0-9]+)/\1 \2/')"
	if [ -n "${touched:-}" ] && [ "$touched" -gt 0 ] && [ "$touched" -lt "$of" ]; then
		echo "Valhalla: the server read $touched of the archives' $of 64 KiB chunks ($total bytes in data/)"
	else
		fail "Valhalla: no read statistics, or the archives were read whole ($chunks)"
	fi
else
	echo "== Valhalla: skipped (needs VALHALLA, CPYTHON and WASM_BUILD with the client module)"
fi

[ $status = 0 ] && echo "large-install test: ok" || echo "large-install test: FAILED"
exit $status
