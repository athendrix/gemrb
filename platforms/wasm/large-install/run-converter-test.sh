#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The converter test (fork/VALHALLA.md, "Converter"): the BG2:EE converter rune's checks and
# reproducibility on a synthetic BG2:EE-shaped install (make-bif-install.py --bg2ee: GemRB's demo
# behind a chitin.key, in the Enhanced Edition's folders), with a test converter whose engine
# runs the demo (pack-converter.sh with GAME_TYPE=demo; convert.wasm is the same).
#
#   run-converter-test.sh WASM_BUILD CPYTHON_DIR
#
#   1. the whole folder converted twice, from two copies (one with other file times): the same
#      rune, byte for byte (`valhalla convert --verify`, and the hashes);
#   2. the split the real game needs (its data/ is over Valhalla's 2 GiB of converter input):
#      chitin.key, engine.lua, lang/en_US, music, sounds, override, gem-demo.ini converted, data/ as a layer
#      on top (make-data-layer.sh); twice, the same runes;
#   3. both games play (`valhalla run`, ValhallaIOStats): the same game states as the demo
#      ROM (pack-rom.sh), and `valhalla check` passes on the split one;
#   4. what it refuses: no chitin.key, another game (engine.lua, no BG2 resources), the classic
#      layout, a missing or damaged archive, a KEY naming a path out of the game, a truncated KEY;
#      and what Valhalla refuses before the converter runs: names that differ only in case.
#
# Environment: VALHALLA (the CLI, required), FRAMES (default 60), KEEP (keep the files there).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../.." && pwd)"
usage="usage: run-converter-test.sh WASM_BUILD CPYTHON_DIR"
WASM_BUILD="$(cd "${1:?$usage}" && pwd)"
CPYTHON="$(cd "${2:?$usage}" && pwd)"
VALHALLA="${VALHALLA:?set VALHALLA to the valhalla CLI}"
FRAMES="${FRAMES:-60}"
VH="$SRC/platforms/wasm/valhalla"
if [ -n "${KEEP:-}" ]; then
	WORK="$KEEP"
	rm -rf "$WORK"
	mkdir -p "$WORK"
else
	WORK="$(mktemp -d)"
	trap 'rm -rf "$WORK"' EXIT
fi
status=0
fail() {
	echo "FAILED: $*"
	status=1
}
hash() { sha256sum "$1" | cut -c1-16; }

echo "== the test converter and the demo ROM"
GAME_TYPE=demo VALHALLA="$VALHALLA" EXTRA_SERVER_CFG="ValhallaIOStats = 1" "$VH/pack-converter.sh" "$WASM_BUILD" "$CPYTHON" "$WORK/converter.rune" > "$WORK/pack-converter.log" 2>&1 ||
	{ cat "$WORK/pack-converter.log"; echo "FAILED: pack-converter.sh"; exit 1; }
VALHALLA="$VALHALLA" EXTRA_SERVER_CFG="ValhallaIOStats = 1" "$VH/pack-rom.sh" "$WASM_BUILD" "$CPYTHON" "$WORK/demo" > "$WORK/pack-rom.log" 2>&1 ||
	{ cat "$WORK/pack-rom.log"; echo "FAILED: pack-rom.sh"; exit 1; }
ls -l "$WORK/converter.rune" "$WORK/demo.hall" | awk '{print $5, $9}'

python3 -I "$HERE/make-bif-install.py" "$SRC/demo" "$WORK/a" --bg2ee --filler-mib 1
# the second copy: the same files, other file times (Valhalla reads only names and bytes)
cp -R "$WORK/a" "$WORK/b"
find "$WORK/b" -type f -exec touch -d "2001-02-03 04:05:06" {} +

convert() { # OUT INPUT... -> log in OUT.log
	local out="$1"
	shift
	"$VALHALLA" convert "$WORK/converter.rune" "$@" -o "$out" > "$out.log" 2>&1
}

echo "== 1. the whole folder, from two copies"
convert "$WORK/whole-a.rune" "$WORK/a" || { cat "$WORK/whole-a.rune.log"; fail "converting copy a"; }
convert "$WORK/whole-b.rune" "$WORK/b" || { cat "$WORK/whole-b.rune.log"; fail "converting copy b"; }
grep '^converter: ' "$WORK/whole-a.rune.log" | sed 's/^/  /'
if [ -f "$WORK/whole-a.rune" ] && [ "$(hash "$WORK/whole-a.rune")" = "$(hash "$WORK/whole-b.rune")" ]; then
	echo "same rune from both copies: $(hash "$WORK/whole-a.rune")"
else
	fail "the copies gave different runes"
fi
"$VALHALLA" convert "$WORK/converter.rune" "$WORK/b" --verify "$WORK/whole-a.rune" > "$WORK/verify.log" 2>&1 ||
	{ cat "$WORK/verify.log"; fail "convert --verify"; }
for left in movies manuals baldur.exe baldur.ini readme.md todo lang; do
	grep -q "left out: $left " "$WORK/whole-a.rune.log" || fail "the converter did not leave out $left"
done

echo "== 2. the split: the converter without data/, the archives as a layer"
split() { # copy name
	local copy="$1" name="$2"
	convert "$WORK/$name-base.rune" "$WORK/$copy/chitin.key" "$WORK/$copy/engine.lua" "$WORK/$copy/lang/en_US" "$WORK/$copy/music" \
		"$WORK/$copy/sounds" "$WORK/$copy/override" "$WORK/$copy/gem-demo.ini" || { cat "$WORK/$name-base.rune.log"; fail "converting $copy without data"; return 1; }
	VALHALLA="$VALHALLA" "$VH/make-data-layer.sh" "$WORK/$copy" "$WORK/$name-base.rune" "$WORK/$name-data.rune" > "$WORK/$name-data.log" 2>&1 ||
		{ cat "$WORK/$name-data.log"; fail "the data layer of $copy"; return 1; }
	"$VALHALLA" rune bundle "$WORK/$name-base.rune" "$WORK/$name-data.rune" -o "$WORK/$name.hall" > /dev/null 2>&1 || fail "bundling $copy"
}
split a split-a && split b split-b
grep '^converter: ' "$WORK/split-a-base.rune.log" | sed 's/^/  /'
for part in -base.rune -data.rune .hall; do
	if [ -f "$WORK/split-a$part" ] && [ "$(hash "$WORK/split-a$part")" = "$(hash "$WORK/split-b$part")" ]; then
		echo "split $part: the same from both copies ($(hash "$WORK/split-a$part"))"
	else
		fail "split $part differs between the copies"
	fi
done

echo "== 3. playing them"
state() { grep -o 'io at host tick [0-9]*: game state 0x[0-9A-F]*' "$1" | tr '\n' ' ' || true; }
for rom in demo.hall whole-a.rune split-a.hall; do
	(cd "$WORK" && "$VALHALLA" run "$rom" --frames "$FRAMES" > "run-$rom.log" 2>&1) || fail "valhalla run $rom"
	grep -q "server start failed\|could not load\|Cannot find data/" "$WORK/run-$rom.log" && { grep "server start failed\|Cannot find data/" "$WORK/run-$rom.log" | head -5; fail "$rom: the server did not start"; }
done
ref="$(state "$WORK/run-demo.hall.log")"
for rom in whole-a.rune split-a.hall; do
	got="$(state "$WORK/run-$rom.log")"
	if [ -n "$ref" ] && [ "$got" = "$ref" ]; then
		echo "$rom: the demo ROM's game states ($(echo "$ref" | grep -o '0x[0-9A-F]*' | tail -1) at the end)"
	else
		fail "$rom: game states '$got', the demo ROM's '$ref'"
	fi
done
"$VALHALLA" check "$WORK/split-a.hall" --frames 120 > "$WORK/check.log" 2>&1 || { tail -20 "$WORK/check.log"; fail "valhalla check on the split game"; }
tail -3 "$WORK/check.log" | sed 's/^/  /'

echo "== 4. what is refused"
refused() { # name expected-message input...
	local name="$1" expected="$2"
	shift 2
	if convert "$WORK/refused-$name.rune" "$@"; then
		fail "$name: converted"
	elif grep -qi -- "$expected" "$WORK/refused-$name.rune.log"; then
		echo "$name: refused ($(grep -i -m1 -- "$expected" "$WORK/refused-$name.rune.log" | sed 's/^converter: //' | cut -c1-110))"
	else
		cat "$WORK/refused-$name.rune.log"
		fail "$name: refused without \"$expected\""
	fi
}
variant() { # name -> a fresh copy of a in $WORK/v-name
	rm -rf "$WORK/v-$1"
	cp -R "$WORK/a" "$WORK/v-$1"
	echo "$WORK/v-$1"
}
v="$(variant nokey)" && rm "$v/chitin.key" && refused no-key "no chitin.key" "$v"
v="$(variant bgee)" && printf 'engine_name = "Baldur'"'"'s Gate - Enhanced Edition"\n' > "$v/engine.lua" && refused bgee "not Baldur's Gate II" "$v"
rm -rf "$WORK/v-iwdee" && python3 -I "$HERE/make-bif-install.py" "$SRC/demo" "$WORK/v-iwdee" --bg2ee --no-bg2-resources --filler-mib 1 > /dev/null &&
	rm "$WORK/v-iwdee/engine.lua" && refused other-key "has no AR0602" "$WORK/v-iwdee"
v="$(variant classic)" && mv "$v/lang/en_US/dialog.tlk" "$v/dialog.tlk" && rm -rf "$v/lang" && refused classic "classic Infinity Engine install" "$v"
v="$(variant missing)" && rm "$v/data/zlib.bif" && refused missing-bif "1 of the 3 archives" "$v"
v="$(variant damaged)" && printf 'NOTABIF!' | dd of="$v/data/BIG.BIF" conv=notrunc status=none && refused damaged-bif "is not a BIF archive" "$v"
v="$(variant truncated)" && head -c 100 "$WORK/a/chitin.key" > "$v/chitin.key" && refused truncated-key "lies outside the file" "$v"
rm -rf "$WORK/v-evil" && python3 -I "$HERE/make-bif-install.py" "$SRC/demo" "$WORK/v-evil" --bg2ee --evil-key --filler-mib 1 > /dev/null &&
	refused evil-key "outside the game folder" "$WORK/v-evil"
v="$(variant case)" && cp "$v/override/$(ls "$v/override" | head -1)" "$v/override/$(ls "$v/override" | head -1 | tr '[:lower:]' '[:upper:]')" 2> /dev/null &&
	refused case-clash "case" "$v"

[ $status = 0 ] && echo "converter test: ok" || echo "converter test: FAILED"
exit $status
