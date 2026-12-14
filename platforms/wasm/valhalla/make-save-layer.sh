#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# A savegame as a layer to start a session from (fork/VALHALLA.md, "Saves"): GemRB's own saves
# live in the session's save layer (SPEC §28.3), which `valhalla run` keeps in memory and which
# starts empty; a save rune puts one there for every session of the game:
#
#   [PLAYERS=N] make-save-layer.sh SAVE_FOLDER|- PARENT.rune OUT.rune
#
#   SAVE_FOLDER  one slot, e.g. ".../Baldur's Gate II - Enhanced Edition/save/000000026-Test Save"
#   PARENT.rune  the game's top rune: the data layer of a converted game (or the mod layer)
#   OUT.rune     an upper rune holding the save as server/game/save/<slot>
#
# Only for converted games: on a bound engine (pack-game-rom.sh) Valhalla checks every rune against
# the engine's requirements (chitin.key), so there the save goes into the game rune
# (pack-game-rom.sh's SAVE_FOLDER and PLAYERS).
#
# The server starts from the newest save there (ValhallaLoadSave = auto), or from the last one
# saved or loaded in a session (SaveGameIterator::LatestSaveFolder). SAVE_FOLDER "-": no save (a
# layer with only the seats, below).
#
# Environment: VALHALLA (the CLI; default valhalla on PATH); PLAYERS: the number of people who
# play (1..16): the layer also holds server/game/valhalla.cfg with ValhallaSeats = PLAYERS, so
# the party is dealt out to them only (a converted game's manifest allows 6 players, and a layer
# cannot change a manifest).
set -euo pipefail
usage="usage: [PLAYERS=N] make-save-layer.sh SAVE_FOLDER|- PARENT.rune OUT.rune"
SAVE="${1:?$usage}"
PARENT="${2:?$usage}"
OUT="${3:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
PLAYERS="${PLAYERS:-}"
if [ -n "$PLAYERS" ] && ! [[ "$PLAYERS" =~ ^([1-9]|1[0-6])$ ]]; then echo "PLAYERS must be 1..16" >&2; exit 1; fi
[ "$SAVE" != - ] || [ -n "$PLAYERS" ] || { echo "no save and no PLAYERS: nothing to put in the layer" >&2; exit 1; }
[ $# -le 3 ] || { echo "$usage" >&2; exit 1; }
inside="server/game/save"
cfg="server/game/valhalla.cfg"
case "$OUT" in *.rune) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac
stage="${OUT%.rune}.stage"
rm -rf "$stage"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage"
if [ -n "$PLAYERS" ]; then
	mkdir -p "$(dirname "$stage/$cfg")"
	printf '# make-save-layer.sh: the people who play (fork/VALHALLA.md, "Seats")\nValhallaSeats = %s\n' "$PLAYERS" > "$stage/$cfg"
fi
if [ "$SAVE" != - ]; then
	SAVE="$(cd "$SAVE" && pwd)"
	[ -n "$(find "$SAVE" -maxdepth 1 -iname '*.gam' -print -quit)" ] || { echo "$SAVE has no .gam: give one save slot's folder" >&2; exit 1; }
	[ -z "$(find "$SAVE" -mindepth 1 -not -type f -print -quit)" ] || { echo "$SAVE holds folders or links: give one save slot's folder" >&2; exit 1; }
	slot="$(basename "$SAVE")"
	portable="^[0-9]+-[A-Za-z0-9 ._'+-]+\$"
	[[ "$slot" =~ $portable ]] || { echo "unsupported save folder name: $slot (GemRB's are like 000000001-Quick-Save)" >&2; exit 1; }
	mkdir -p "$stage/$inside"
	cp -R "$SAVE" "$stage/$inside/$slot"
fi
# keeps the folder from being unwrapped (SPEC §23.5); empty: the game keeps its name and id
: > "$stage/game.toml"
rm -f "$OUT"
"$VALHALLA" rune build "$stage" --parent "$PARENT" -o "$OUT"
