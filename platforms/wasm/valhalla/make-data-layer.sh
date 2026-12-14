#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The game's archives as a layer on a converted game (fork/VALHALLA.md, "Converter"): BG2:EE's
# data/ folder (2.18 GB in 2.7.3) is more than a converter may be given (Valhalla takes at most
# 2 GiB of converter input), so the converter makes the game without it and this puts data/, as it
# is, on top:
#
#   make-data-layer.sh GAME_FOLDER BASE.rune OUT.rune
#
#   OUT.rune   an upper rune on BASE.rune holding GAME_FOLDER/data as server/game/data, where
#              GemRB looks for the archives chitin.key names (`valhalla rune build --parent`:
#              byte-identical for the same data/ files and the same BASE.rune)
#
# The folder it builds from links the files rather than copying them where it can (hard links
# on the same file system; a copy otherwise), next to OUT.rune, and is removed afterwards.
#
# Environment: VALHALLA (the CLI; default valhalla on PATH).
set -euo pipefail
usage="usage: make-data-layer.sh GAME_FOLDER BASE.rune OUT.rune"
GAME="${1:?$usage}"
BASE="${2:?$usage}"
OUT="${3:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -d "$GAME/data" ] || { echo "$GAME has no data folder: give the game's folder (the one with chitin.key)" >&2; exit 1; }
[ -f "$BASE" ] || { echo "no $BASE: convert the game first" >&2; exit 1; }
case "$OUT" in *.rune) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac

stage="${OUT%.rune}.stage"
rm -rf "$stage"
mkdir -p "$stage/server/game"
trap 'rm -rf "$stage"' EXIT
# links are refused in a rune's input, hard links are ordinary files; GemRB reads, never writes them
cp -al "$GAME/data" "$stage/server/game/data" 2> /dev/null || {
	rm -rf "$stage/server/game/data"
	echo "copying data/ (not on the same file system as $stage: no hard links)"
	cp -R "$GAME/data" "$stage/server/game/data"
}
# a top-level game.toml keeps the folder from being unwrapped down to data/'s files (SPEC §23.5);
# empty: the game keeps its name and id
: > "$stage/game.toml"
rm -f "$OUT"
"$VALHALLA" rune build "$stage" --parent "$BASE" -o "$OUT"
