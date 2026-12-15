#!/usr/bin/env bash
# Turns your own BG2:EE install into one Valhalla game file (.hall) for the GemRB fork.
#
#   make-bg2ee-hall.sh GAME_FOLDER [SAVE_FOLDER|new] [PLAYERS] [OUT_DIR]
#
#   GAME_FOLDER  the folder holding chitin.key (a clean, unmodded BG2:EE 2.6 or 2.7 install)
#   SAVE_FOLDER  a save slot folder to start from, or "new" (default) to start in the lobby
#                (new Shadows of Amn / Throne of Bhaal game with character creation)
#   PLAYERS      how many people may join, 1..6 (default 2)
#   OUT_DIR      where to write (default: the current folder)
#
# Needs only the Valhalla CLI: on PATH as `valhalla`, or set VALHALLA=/path/to/valhalla.
# The result holds your game files: keep it private (family who own the game only).
set -euo pipefail
usage="usage: make-bg2ee-hall.sh GAME_FOLDER [SAVE_FOLDER|new] [PLAYERS] [OUT_DIR]"
GAME="${1:?$usage}"
SAVE="${2:-new}"
PLAYERS="${3:-2}"
OUT="${4:-.}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export VALHALLA="${VALHALLA:-valhalla}"
command -v "$VALHALLA" > /dev/null || { echo "Valhalla CLI not found: put it on PATH or set VALHALLA" >&2; exit 1; }
[ -f "$GAME/chitin.key" ] || { echo "$GAME has no chitin.key: give the BG2:EE game folder" >&2; exit 1; }
[ -f "$GAME/engine.lua" ] || { echo "$GAME has no engine.lua: this needs the Enhanced Edition" >&2; exit 1; }
case "$PLAYERS" in [1-6]) ;; *) echo "PLAYERS must be 1 to 6" >&2; exit 1 ;; esac
if [ "$SAVE" != new ]; then
	[ -f "$SAVE/BALDUR.gam" ] || [ -f "$SAVE/baldur.gam" ] || { echo "$SAVE is not a save slot (no BALDUR.gam)" >&2; exit 1; }
	name="bg2ee-$(basename "$SAVE" | tr -c 'A-Za-z0-9._-\n' '_')-${PLAYERS}p"
else
	name="bg2ee-new-${PLAYERS}p"
fi
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
work="$(mktemp -d "$OUT/.bg2ee-work.XXXXXX")"
trap 'rm -rf "$work"' EXIT

echo "1/4 converting the game (seconds)"
"$VALHALLA" convert "$HERE/bg2ee-converter.rune" "$GAME/chitin.key" "$GAME/engine.lua" "$GAME/lang/en_US" \
	"$GAME/music" "$GAME/scripts" -o "$work/bg2ee.rune" | grep -E "^converter:|^error|rror" || true
[ -f "$work/bg2ee.rune" ] || { echo "the conversion failed (see above)" >&2; exit 1; }
echo "2/4 the game's archives as a layer (about a minute)"
"$HERE/make-data-layer.sh" "$GAME" "$work/bg2ee.rune" "$work/bg2ee-data.rune" > "$work/data.log" 2>&1 || { cat "$work/data.log" >&2; exit 1; }
echo "3/4 players and start"
if [ "$SAVE" = new ]; then
	PLAYERS="$PLAYERS" "$HERE/make-save-layer.sh" - "$work/bg2ee-data.rune" "$work/start.rune" > "$work/save.log" 2>&1 || { cat "$work/save.log" >&2; exit 1; }
else
	PLAYERS="$PLAYERS" "$HERE/make-save-layer.sh" "$SAVE" "$work/bg2ee-data.rune" "$work/start.rune" > "$work/save.log" 2>&1 || { cat "$work/save.log" >&2; exit 1; }
fi
echo "4/4 bundling into one file (a few minutes; about 2.4 GB)"
"$VALHALLA" rune bundle "$work/bg2ee.rune" "$work/bg2ee-data.rune" "$work/start.rune" -o "$OUT/$name.hall" > "$work/bundle.log" 2>&1 || { cat "$work/bundle.log" >&2; exit 1; }
echo "done: $OUT/$name.hall"
echo "play: valhalla-launcher \"$OUT/$name.hall\"   (keep it private: it holds your game)"
