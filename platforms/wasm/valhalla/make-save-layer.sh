#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# A savegame as a layer to start a session from (fork/VALHALLA.md, "Saves"): GemRB's own saves
# live in the session's save layer (SPEC §28.3), which `valhalla run` keeps in memory and which
# starts empty; a save rune puts one there for every session of the game:
#
#   make-save-layer.sh SAVE_FOLDER PARENT.rune OUT.rune [bound]
#
#   SAVE_FOLDER  one slot, e.g. ".../Baldur's Gate II - Enhanced Edition/save/000000026-Test Save"
#   PARENT.rune  the game's top rune: the data layer of a converted game (or the mod layer)
#   OUT.rune     an upper rune holding the save as server/game/save/<slot> (with "bound": as
#                save/<slot> under the engine's mount, for pack-game-rom.sh's games)
#
# The server starts from the newest save there (ValhallaLoadSave = auto), or from the last one
# saved or loaded in a session (SaveGameIterator::LatestSaveFolder).
#
# Environment: VALHALLA (the CLI; default valhalla on PATH).
set -euo pipefail
usage="usage: make-save-layer.sh SAVE_FOLDER PARENT.rune OUT.rune [bound]"
SAVE="${1:?$usage}"
PARENT="${2:?$usage}"
OUT="${3:?$usage}"
MODE="${4:-converted}"
VALHALLA="${VALHALLA:-valhalla}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
SAVE="$(cd "$SAVE" && pwd)"
[ -n "$(find "$SAVE" -maxdepth 1 -iname '*.gam' -print -quit)" ] || { echo "$SAVE has no .gam: give one save slot's folder" >&2; exit 1; }
[ -z "$(find "$SAVE" -mindepth 1 -not -type f -print -quit)" ] || { echo "$SAVE holds folders or links: give one save slot's folder" >&2; exit 1; }
slot="$(basename "$SAVE")"
portable="^[0-9]+-[A-Za-z0-9 ._'+-]+\$"
[[ "$slot" =~ $portable ]] || { echo "unsupported save folder name: $slot (GemRB's are like 000000001-Quick-Save)" >&2; exit 1; }
case "$MODE" in
	converted) inside="server/game/save" ;;
	bound) inside="save" ;;
	*) echo "$usage" >&2; exit 1 ;;
esac
case "$OUT" in *.rune) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac

stage="${OUT%.rune}.stage"
rm -rf "$stage"
trap 'rm -rf "$stage"' EXIT
mkdir -p "$stage/$inside"
cp -R "$SAVE" "$stage/$inside/$slot"
# keeps the folder from being unwrapped (SPEC §23.5); empty: the game keeps its name and id
: > "$stage/game.toml"
rm -f "$OUT"
"$VALHALLA" rune build "$stage" --parent "$PARENT" -o "$OUT"
