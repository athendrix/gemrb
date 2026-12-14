#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# A real Infinity Engine game as layers (fork/VALHALLA.md, "Packaging"; Valhalla docs/SPEC.md
# §28.1), without the converter: GemRB's engine rune and the unmodified game folder as a data rune
# on it (with a savegame to start from, optionally), bundled into one .hall:
#
#   pack-game-rom.sh BUILD_DIR CPYTHON_DIR GAME_FOLDER OUT [SAVE_FOLDER]
#
#   OUT/engine.rune   pack-engine.sh (GAME_TYPE, default bg2ee): nothing of the game in it
#   OUT/game.rune     GAME_FOLDER (the folder holding chitin.key), as it is, under server/game
#                     (`valhalla rune build --parent OUT/engine.rune`); with SAVE_FOLDER (a slot
#                     folder such as .../save/000000001-Quick-Save) also that save under
#                     server/game/save/<slot>, where the session can start from it
#                     (ValhallaLoadSave = auto: the newest save there and in the session's own
#                     save layer); with PLAYERS=N also valhalla.cfg with ValhallaSeats = N
#   OUT/game.hall     the runes bundled: the game to run
#
# The converter (pack-converter.sh) is the other way to the same game: it checks the folder, takes
# only what GemRB reads and gives everyone with the same release the same rune. This way binds the
# folder as it is, so two copies are the same game only if every file is the same; it also works
# for installs too large for the converter's inputs (2 GiB).
#
# game.rune and game.hall hold your game's files and your save: keep them to yourself (they are
# closed for sharing by default).
#
# Environment: VALHALLA (the CLI; default valhalla on PATH), PLAYERS (1..16), GAME_TYPE (default bg2ee), NAME and ID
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
defaultName="Baldur's Gate II: EE (GemRB co-op, bound)" # (a quote inside ${...:-} would be parsed)
NAME="${NAME:-$defaultName}"
ID="${ID:-org.gemrb.bg2ee}"
PLAYERS="${PLAYERS:-}"
if [ -n "$PLAYERS" ] && ! [[ "$PLAYERS" =~ ^([1-9]|1[0-6])$ ]]; then echo "PLAYERS must be 1..16" >&2; exit 1; fi
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -f "$GAME/chitin.key" ] || { echo "$GAME has no chitin.key: give the game's folder" >&2; exit 1; }
if [ -n "$SAVE" ]; then
	SAVE="$(cd "$SAVE" && pwd)"
	[ -n "$(find "$SAVE" -maxdepth 1 -iname '*.gam' -print -quit)" ] || { echo "$SAVE has no .gam: give one save slot's folder" >&2; exit 1; }
	[ -z "$(find "$SAVE" -mindepth 1 -not -type f -print -quit)" ] || { echo "$SAVE holds folders or links: give one save slot's folder" >&2; exit 1; }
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
# One rune for the game: Valhalla checks every rune on a bound engine against its [engine] section
# (require = chitin.key), so the save and the seats can't be a rune of their own here. The folder
# it is built from links the game's files (hard links where it can, a copy otherwise) and adds the
# save and valhalla.cfg as new files: never written through a link into the game folder.
stage="$OUT/game.data"
trap 'rm -rf "$stage"' EXIT
cp -al "$GAME" "$stage" 2> /dev/null || {
	rm -rf "$stage"
	echo "copying the game folder (not on the same file system as $OUT: no hard links)"
	cp -R "$GAME" "$stage"
}
rm -rf "$stage/game.toml" "$stage/valhalla.cfg"
if [ -n "$SAVE" ]; then
	mkdir -p "$stage/save"
	rm -rf "$stage/save/$slot"
	cp -R "$SAVE" "$stage/save/$slot"
fi
if [ -n "$PLAYERS" ]; then
	printf '# pack-game-rom.sh: the people who play (fork/VALHALLA.md, "Seats")\nValhallaSeats = %s\n' "$PLAYERS" > "$stage/valhalla.cfg"
fi
"$VALHALLA" rune build "$stage" --parent "$OUT/engine.rune" -o "$OUT/game.rune" "${setArgs[@]}"
"$VALHALLA" rune bundle "$OUT/engine.rune" "$OUT/game.rune" -o "$OUT/game.hall"
ls -l "$OUT/engine.rune" "$OUT/game.rune" "$OUT/game.hall"
echo "next: $VALHALLA run $OUT/game.hall (keep game.rune and game.hall private: they hold your game and your save)"
