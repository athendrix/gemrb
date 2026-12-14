#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Session saves (fork/VALHALLA.md, "Saves"): GemRB saving into Valhalla's save layer and loading
# from it inside a session, and whether a game loaded mid-session plays on as one started from
# that save:
#
#   run-save-test.sh GAME.rune WORK_DIR
#
#   GAME.rune  the top rune of a converted game (its parents beside it), e.g. the save rune of
#              make-save-layer.sh, or the converter test's demo game
#
# Three `valhalla run`s, each with a test layer on GAME.rune holding server/game/valhalla.cfg:
#   A  plays FRAMES ticks, logging the game state every tick;
#   B  the same, but saves after tick SAVE_AT (ValhallaTestSave: into the session's save layer,
#      which `valhalla run` keeps in memory) and loads that save at once (ValhallaTestLoad);
#   C  saves after tick SAVE_AT too, but loads LATER ticks later.
# Checks: B wrote and loaded the save, its client received it and loaded it too; A and B agree
# up to the save (saving changes nothing); B and C agree tick for tick after their loads (a load
# replaces the game whatever came before, as a session that starts from the save does: the same
# Server::LoadNow/StartEngine steps). How A and B differ after SAVE_AT is reported: the IE
# formats do not keep the runtime state (actions, script ticks), fork/ARCHITECTURE.md.
#
# Environment: VALHALLA (the CLI), FRAMES (default 120), SAVE_AT (default 40), LATER (default
# 20), PLAYERS (local players, default 1), LOG_LEVEL (B's ValhallaLogLevel, default 1).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
usage="usage: run-save-test.sh GAME.rune WORK_DIR"
GAME="${1:?$usage}"
WORK="${2:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
FRAMES="${FRAMES:-120}"
SAVE_AT="${SAVE_AT:-40}"
LATER="${LATER:-20}"
PLAYERS="${PLAYERS:-1}"
LAYERS="$HERE/../valhalla"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
GAME="$(cd "$(dirname "$GAME")" && pwd)/$(basename "$GAME")"
rm -rf "$WORK"
mkdir -p "$WORK"
WORK="$(cd "$WORK" && pwd)"

# a layer with only server/game/valhalla.cfg
cfg_layer() { # PARENT OUT LINES...
	local parent="$1" out="$2"
	shift 2
	local stage="${out%.rune}.stage"
	rm -rf "$stage"
	mkdir -p "$stage/server/game"
	printf '%s\n' "$@" > "$stage/server/game/valhalla.cfg"
	: > "$stage/game.toml"
	"$VALHALLA" rune build "$stage" --parent "$parent" -o "$out" > /dev/null
	rm -rf "$stage"
}

# "tick N: game state 0x..." lines of a run's log, as "N HASH"
hashes() {
	sed -n 's/.*server: tick \([0-9]*\): game state \(0x[0-9A-F]*\).*/\1 \2/p' "$1"
}

run() { # RUNE LOG [ARGS...]
	local rune="$1" log="$2"
	shift 2
	(cd "$WORK" && "$VALHALLA" run "$rune" --layer "$(dirname "$GAME")" --players "$PLAYERS" --frames "$FRAMES" --hashes "${log%.log}.hashes" "$@") > "$log" 2>&1 || {
		echo "valhalla run failed; the end of $log:" >&2
		tail -n 20 "$log" >&2
		exit 1
	}
}

echo "== A: $FRAMES ticks"
cfg_layer "$GAME" "$WORK/test-a.rune" "ValhallaLogHashEvery = 1"
run "$WORK/test-a.rune" "$WORK/a.log"
hashes "$WORK/a.log" > "$WORK/a.txt"
[ "$(wc -l < "$WORK/a.txt")" -ge "$FRAMES" ] || { echo "A logged $(wc -l < "$WORK/a.txt") ticks, not $FRAMES (see $WORK/a.log)" >&2; exit 1; }

echo "== B: save after tick $SAVE_AT and load it"
cfg_layer "$GAME" "$WORK/test-b.rune" "ValhallaLogHashEvery = 1" "ValhallaLogLevel = ${LOG_LEVEL:-1}" "ValhallaTestSave = $SAVE_AT" "ValhallaTestLoad = $SAVE_AT"
run "$WORK/test-b.rune" "$WORK/b.log"
hashes "$WORK/b.log" > "$WORK/b.txt"
grep -E "saved .* at tick $SAVE_AT|loaded .* at tick $SAVE_AT|failed" "$WORK/b.log" | sed 's/^/  /' || true
grep -q "saved .* at tick $SAVE_AT" "$WORK/b.log" || { echo "B did not save (see $WORK/b.log)" >&2; exit 1; }
grep -q "loaded .* at tick $SAVE_AT" "$WORK/b.log" || { echo "B did not load (see $WORK/b.log)" >&2; exit 1; }
if grep -q "the server's savegame" "$WORK/b.log"; then
	grep "the server's savegame" "$WORK/b.log" | sed 's/^/  client: /'
else
	echo "B's client never received a save (see $WORK/b.log)" >&2
	exit 1
fi
before_a="$(awk -v s="$SAVE_AT" '$1 < s' "$WORK/a.txt" | sha256sum)"
before_b="$(awk -v s="$SAVE_AT" '$1 < s' "$WORK/b.txt" | sha256sum)"
[ "$before_a" = "$before_b" ] || { echo "A and B differ before the save" >&2; exit 1; }
echo "  A and B agree up to the save (ticks 1..$((SAVE_AT - 1)))"

echo "== C: the same save, loaded $LATER ticks later"
cfg_layer "$GAME" "$WORK/test-c.rune" "ValhallaLogHashEvery = 1" "ValhallaTestSave = $SAVE_AT" "ValhallaTestLoad = $((SAVE_AT + LATER))"
run "$WORK/test-c.rune" "$WORK/c.log"
hashes "$WORK/c.log" > "$WORK/c.txt"
grep -q "loaded .* at tick $((SAVE_AT + LATER))" "$WORK/c.log" || { echo "C did not load (see $WORK/c.log)" >&2; exit 1; }
# B's tick SAVE_AT+k is C's tick SAVE_AT+LATER+k
awk -v s="$SAVE_AT" '$1 > s { print $1 - s, $2 }' "$WORK/b.txt" > "$WORK/b-after.txt"
awk -v s="$((SAVE_AT + LATER))" '$1 > s { print $1 - s, $2 }' "$WORK/c.txt" > "$WORK/c-after.txt"
n="$(wc -l < "$WORK/c-after.txt")"
head -n "$n" "$WORK/b-after.txt" > "$WORK/b-head.txt"
if [ "$n" -gt 0 ] && cmp -s "$WORK/b-head.txt" "$WORK/c-after.txt"; then
	echo "  after the load B and C play alike: $n ticks (a load does not depend on what came before it)"
else
	echo "B and C differ after their loads:" >&2
	diff "$WORK/b-head.txt" "$WORK/c-after.txt" | head -n 6 >&2
	exit 1
fi
if grep -q "ValhallaJoin\] no savegame" "$WORK/b.log"; then
	grep "ValhallaJoin\] no savegame" "$WORK/b.log" >&2
	echo "B's client did not find the save it received" >&2
	exit 1
fi

awk -v s="$SAVE_AT" '$1 >= s { print $1, $2 }' "$WORK/a.txt" > "$WORK/a-after.txt"
awk -v s="$SAVE_AT" '$1 >= s { print $1, $2 }' "$WORK/b.txt" > "$WORK/b-from.txt"
same="$(awk 'NR == FNR { a[$1] = $2; next } ($1 in a) && a[$1] == $2' "$WORK/a-after.txt" "$WORK/b-from.txt" | wc -l)"
total="$(awk 'NR == FNR { a[$1] = $2; next } ($1 in a)' "$WORK/a-after.txt" "$WORK/b-from.txt" | wc -l)"
echo "  A (no reload) and B (reloaded) from tick $SAVE_AT: $same of $total ticks with equal game states"
echo "save test: ok"
