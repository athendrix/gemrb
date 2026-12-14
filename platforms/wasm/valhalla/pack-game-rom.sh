#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# A real Infinity Engine game as layers (fork/VALHALLA.md, "Packaging"; Valhalla docs/SPEC.md
# §28.1), without the converter: GemRB's engine rune, the unmodified game folder as a data rune on
# it, and optionally a savegame as a third rune; all bundled into one .hall:
#
#   pack-game-rom.sh BUILD_DIR CPYTHON_DIR GAME_FOLDER OUT [SAVE_FOLDER]
#
#   OUT/engine.rune   pack-engine.sh (GAME_TYPE, default bg2ee): nothing of the game in it
#   OUT/game.rune     GAME_FOLDER (the folder holding chitin.key), as it is, under server/game:
#                     `valhalla rune build GAME_FOLDER --parent OUT/engine.rune`
#   OUT/save.rune     with SAVE_FOLDER (a slot folder such as .../save/000000001-Quick-Save):
#                     that save under server/game/save/<slot>, where the session can start from
#                     it (ValhallaLoadSave = auto: the newest save there and in the session's own
#                     save layer)
#   OUT/game.hall     the runes bundled: the game to run
#
# The converter (pack-converter.sh) is the other way to the same game: it checks the folder, takes
# only what GemRB reads and gives everyone with the same release the same rune. This way binds the
# folder as it is, so two copies are the same game only if every file is the same; it also works
# for installs too large for the converter's inputs (2 GiB).
#
# game.rune and save.rune hold your game's files and your save: keep them to yourself (they are
# closed for sharing by default).
#
# Environment: VALHALLA (the CLI; default valhalla on PATH), GAME_TYPE (default bg2ee), NAME and ID
# (the game's name and rom.id; default "Baldur's Gate II: EE (GemRB co-op, bound)" and
# org.gemrb.bg2ee: the converter's id, so both share their saves), MEMORY_MB, MANIFEST, SERVER_CFG,
# CLIENT_CFG (pack-engine.sh's), EXTRA_SERVER_CFG,
# EXTRA_CLIENT_CFG (lines appended to the engine's configs, e.g. ValhallaIOStats = 1).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
usage="usage: pack-game-rom.sh BUILD_DIR CPYTHON_DIR GAME_FOLDER OUT [SAVE_FOLDER]"
BUILD="${1:?$usage}"
CPYTHON="${2:?$usage}"
GAME="${3:?$usage}"
OUT="${4:?$usage}"
SAVE="${5:-}"
VALHALLA="${VALHALLA:-valhalla}"
GAME_TYPE="${GAME_TYPE:-bg2ee}"
NAME="${NAME:-Baldur's Gate II: EE (GemRB co-op, bound)}"
ID="${ID:-org.gemrb.bg2ee}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -f "$GAME/chitin.key" ] || { echo "$GAME has no chitin.key: give the game's folder" >&2; exit 1; }
if [ -n "$SAVE" ]; then
	SAVE="$(cd "$SAVE" && pwd)"
	[ -n "$(find "$SAVE" -maxdepth 1 -iname '*.gam' -print -quit)" ] || { echo "$SAVE has no .gam: give one save slot's folder" >&2; exit 1; }
	slot="$(basename "$SAVE")"
	portable="^[0-9]+-[A-Za-z0-9 ._'+-]+\$"
	[[ "$slot" =~ $portable ]] || { echo "unsupported save folder name: $slot (GemRB's are like 000000001-Quick-Save)" >&2; exit 1; }
fi

# Names that differ only in letter case cannot be in a rune (SPEC §23.5): say which before the long part
python3 -I "$HERE/case-clashes.py" "$GAME"

rm -rf "$OUT"
mkdir -p "$OUT"
GAME_TYPE="$GAME_TYPE" VALHALLA="$VALHALLA" "$HERE/pack-engine.sh" "$BUILD" "$CPYTHON" "$OUT/engine.rune"
setArgs=(--name "$NAME" --id "$ID")
[ -n "${MEMORY_MB:-}" ] && setArgs+=(--memory-mb "$MEMORY_MB")
"$VALHALLA" rune build "$GAME" --parent "$OUT/engine.rune" -o "$OUT/game.rune" "${setArgs[@]}"
runes=("$OUT/engine.rune" "$OUT/game.rune")
if [ -n "$SAVE" ]; then
	# under the engine's mount; game.toml (never part of the rune) keeps the save/ folder from being
	# unwrapped (SPEC §23.5, wrapper folders) and the game's name and id as they are
	stage="$OUT/save.data"
	mkdir -p "$stage/save"
	cp -R "$SAVE" "$stage/save/$slot"
	python3 -I - "$stage/game.toml" "$NAME" "$ID" <<'PY'
import json, sys
path, name, rom_id = sys.argv[1:]
open(path, "w", encoding="utf-8").write(f"name = {json.dumps(name)}\nid = {json.dumps(rom_id)}\n")
PY
	"$VALHALLA" rune build "$stage" --parent "$OUT/game.rune" -o "$OUT/save.rune"
	rm -rf "$stage"
	runes+=("$OUT/save.rune")
fi
"$VALHALLA" rune bundle "${runes[@]}" -o "$OUT/game.hall"
ls -l "${runes[@]}" "$OUT/game.hall"
echo "next: $VALHALLA run $OUT/game.hall (keep game.rune, save.rune and game.hall private: they hold your game)"
