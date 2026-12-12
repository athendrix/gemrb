#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Makes a Valhalla session ROM of a real Infinity Engine game (fork/VALHALLA.md, "A real game"):
# an engine ROM (GemRB's modules, GUI scripts and data, CPython's library, the configs and the
# save the session starts from) with the game folder bound to it, unmodified:
#
#   pack-game-rom.sh BUILD_DIR CPYTHON_DIR GAME_FOLDER SAVE_FOLDER OUT_DIR
#
# BUILD_DIR is where build.sh and build-client.sh put the modules, CPYTHON_DIR build-cpython.sh's
# directory. GAME_FOLDER is the installed game (the folder holding chitin.key), SAVE_FOLDER one
# of its savegames (a slot folder such as ".../save/000000001-Quick-Save"): there is no character
# generation in a session, the server starts from this save and every client loads it too.
# OUT_DIR is made afresh and gets:
#
#   engine/        the engine ROM's folder (pack-rom.sh's layout without server/game, plus
#                  server/saves/<save dir>/<slot>)
#   engine.hall    that folder packed
#   game.hall      engine.hall with GAME_FOLDER bound under server/game: the ROM to run
#
# Both .hall files hold your game's files or your save: keep them to yourself.
#
# Environment:
#   VALHALLA       the valhalla CLI (default: valhalla on PATH)
#   GAME_TYPE      GemRB's game type (default bg2ee)
#   MASTER_SCRIPT  the global script and world map(s) the start screen would pick for the save:
#                  BALDUR,WORLDMAP (bg2ee's default: Shadows of Amn) or BALDUR25,WORLDM25 (Throne
#                  of Bhaal); - for none (other game types' default: the demo has no master script)
#   EXTRA_SERVER_CFG, EXTRA_CLIENT_CFG
#                  lines appended to server/gemrb.cfg and client/gemrb.cfg (e.g. ValhallaIOStats = 1)
#   NAME, PLAYERS, MEMORY_MB
#                  the bound ROM's name (default "Baldur's Gate II (GemRB co-op)"), seats
#                  (default the engine's 6) and module memory in MiB (default the engine's 1024)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
usage="usage: pack-game-rom.sh BUILD_DIR CPYTHON_DIR GAME_FOLDER SAVE_FOLDER OUT_DIR"
BUILD="${1:?$usage}"
CPYTHON="${2:?$usage}"
GAME="${3:?$usage}"
SAVE="${4:?$usage}"
OUT="${5:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
GAME_TYPE="${GAME_TYPE:-bg2ee}"
if [ -z "${MASTER_SCRIPT:-}" ]; then
	MASTER_SCRIPT=-
	[ "$GAME_TYPE" = bg2ee ] && MASTER_SCRIPT=BALDUR,WORLDMAP
fi
defaultName="Baldur's Gate II (GemRB co-op)"
NAME="${NAME:-$defaultName}"

command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -f "$GAME/chitin.key" ] || { echo "$GAME has no chitin.key: give the game's folder" >&2; exit 1; }
SAVE="$(cd "$SAVE" && pwd)"
SLOT="$(basename "$SAVE")"
SAVE_DIR="$(basename "$(dirname "$SAVE")")"
[ -n "$(find "$SAVE" -maxdepth 1 -iname '*.gam' -print -quit)" ] || { echo "$SAVE has no .gam: give one save slot's folder" >&2; exit 1; }
# the names go into the configs and the ROM's paths as they are
portable="^[A-Za-z0-9 ._'+-]+\$"
for part in "$SLOT" "$SAVE_DIR"; do
	if ! [[ "$part" =~ $portable ]] || [[ "$part" == .* ]]; then
		echo "unsupported save folder name: $part (rename it)" >&2
		exit 1
	fi
done
case "$MASTER_SCRIPT" in -) ;; *[!A-Za-z0-9_,]*) echo "bad MASTER_SCRIPT: $MASTER_SCRIPT" >&2; exit 1 ;; esac

# Names that differ only in letter case cannot be bound (valhalla bind refuses them, SPEC §23.5):
# say which before the long part
python3 -I - "$GAME" <<'PY'
import os, sys, unicodedata
root = sys.argv[1]
seen = {}
clashes = []
for folder, dirs, files in os.walk(root):
    for name in dirs + files:
        path = os.path.relpath(os.path.join(folder, name), root)
        key = unicodedata.normalize("NFC", path).casefold()
        if key in seen:
            clashes.append((seen[key], path))
        else:
            seen[key] = path
if clashes:
    print("these names differ only in letter case; keep one of each pair (see the guide):", file=sys.stderr)
    for a, b in clashes[:50]:
        print(f"  {a}\n  {b}", file=sys.stderr)
    sys.exit(1)
PY

rm -rf "$OUT"
mkdir -p "$OUT"
# the engine ROM's folder: pack-rom.sh's layout without the game
GAME_TYPE="$GAME_TYPE" GAME_DIR=- MANIFEST="$HERE/game/manifest.toml" SERVER_CFG="$HERE/game/server.cfg" \
	CLIENT_CFG="$HERE/game/client.cfg" VALHALLA= "$HERE/pack-rom.sh" "$BUILD" "$CPYTHON" "$OUT/engine" > /dev/null
mkdir -p "$OUT/engine/server/saves/$SAVE_DIR"
cp -R "$SAVE" "$OUT/engine/server/saves/$SAVE_DIR/$SLOT"
for cfg in server client; do
	printf 'ValhallaLoadSave = /server/saves/%s/%s\n' "$SAVE_DIR" "$SLOT" >> "$OUT/engine/$cfg/gemrb.cfg"
	[ "$MASTER_SCRIPT" = - ] || printf 'ValhallaMasterScript = %s\n' "$MASTER_SCRIPT" >> "$OUT/engine/$cfg/gemrb.cfg"
done
if [ -n "${EXTRA_SERVER_CFG:-}" ]; then printf '%s\n' "$EXTRA_SERVER_CFG" >> "$OUT/engine/server/gemrb.cfg"; fi
"$VALHALLA" pack "$OUT/engine" -o "$OUT/engine.hall"

bindArgs=(--name "$NAME")
[ -n "${PLAYERS:-}" ] && bindArgs+=(--players "$PLAYERS")
[ -n "${MEMORY_MB:-}" ] && bindArgs+=(--memory-mb "$MEMORY_MB")
"$VALHALLA" bind "$OUT/engine.hall" "$GAME" -o "$OUT/game.hall" "${bindArgs[@]}"
ls -l "$OUT/engine.hall" "$OUT/game.hall"
echo "next: $VALHALLA run $OUT/game.hall (keep the .hall files private: they hold your game)"
