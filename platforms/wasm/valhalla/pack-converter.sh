#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Makes the BG2:EE converter rune (fork/VALHALLA.md, "Converter"; Valhalla docs/SPEC.md §28.8):
#
#   pack-converter.sh BUILD_DIR CPYTHON_DIR OUT.rune
#
#   OUT.rune
#     manifest.toml      converter/manifest.toml: [converter] entry = "convert.wasm"
#     convert.wasm       converter/convert.c built with wasi-sdk (a wasm32-wasip1 command)
#     engine/            stage-engine.sh's layout with game/manifest.toml (no [engine] section:
#                        the game it makes is a base rune whose files mod layers may replace)
#
# Then, for each player with their own copy of the game (GAME: the folder holding chitin.key):
#
#   valhalla convert OUT.rune GAME/chitin.key GAME/engine.lua GAME/lang/en_US GAME/music \
#       GAME/scripts -o bg2ee.rune                          # the game without its archives
#   make-data-layer.sh GAME bg2ee.rune bg2ee-data.rune     # data/ as a layer (over 2 GiB)
#   make-save-layer.sh SAVE_SLOT bg2ee-data.rune bg2ee-save.rune   # optional: a save to start from
#
# (A game whose files are under Valhalla's 2 GiB of converter input converts whole:
# `valhalla convert OUT.rune GAME -o game.rune`.)
#
# The converter holds no game data: it can be passed on (with its source rune); the rune it makes
# holds the player's game and is closed for sharing. The same converter rune and the same game
# files give the same game rune, byte for byte, on every machine: share this file, not a rebuilt one.
#
# Environment: VALHALLA (the CLI; default valhalla on PATH), WASI_SDK (default ~/tools/wasi-sdk),
# GAME_TYPE (default bg2ee; demo makes a test converter whose output runs GemRB's demo game, see
# large-install/run-converter-test.sh), EXTRA_SERVER_CFG, EXTRA_CLIENT_CFG.
#
# The rune's licence is its manifest's (GPL-2.0-or-later and the licences of the libraries linked in,
# listed in THIRD-PARTY.txt); a text per licence goes in LICENSES/, and the source tree
# (make-engine-source.sh, or ENGINE_SOURCE: one made already) becomes OUT.source.rune beside it,
# which goes wherever the rune goes. ENGINE_SOURCE, TARBALLS: make-engine-source.sh's.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
usage="usage: pack-converter.sh BUILD_DIR CPYTHON_DIR OUT.rune"
BUILD="${1:?$usage}"
CPYTHON="${2:?$usage}"
OUT="${3:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
WASI_SDK="${WASI_SDK:-$HOME/tools/wasi-sdk}"
GAME_TYPE="${GAME_TYPE:-bg2ee}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -x "$WASI_SDK/bin/clang" ] || { echo "no wasi-sdk at $WASI_SDK (run fetch-tools.sh)" >&2; exit 1; }
case "$OUT" in *.rune | *.hall) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac

STAGE="${OUT%.*}.stage"
rm -rf "$STAGE"
mkdir -p "$STAGE"
"$WASI_SDK/bin/clang" --target=wasm32-wasip1 -Os -Wall -Wextra -Werror -o "$STAGE/convert.wasm" "$HERE/converter/convert.c"
"$WASI_SDK/bin/llvm-strip" "$STAGE/convert.wasm"
cp "$HERE/converter/manifest.toml" "$STAGE/manifest.toml"
engineManifest="$HERE/game/manifest.toml"
if [ "$GAME_TYPE" = demo ]; then
	# a test converter: the same convert.wasm, its output runs the demo (detection unchanged)
	python3 -I "$HERE/set-rom.py" "$STAGE/manifest.toml" org.gemrb.bg2ee.converter.test "BG2:EE converter test (makes the demo)"
	cp "$HERE/manifest.toml" "$STAGE/game-manifest.toml"
	python3 -I "$HERE/set-rom.py" "$STAGE/game-manifest.toml" org.gemrb.bg2ee.test "Converted test game (GemRB demo)"
	engineManifest="$STAGE/game-manifest.toml"
fi
# the real game's configs (GameType becomes GAME_TYPE): saves under the game, the newest started from
export SERVER_CFG="$HERE/game/server.cfg" CLIENT_CFG="$HERE/game/client.cfg"
GAME_TYPE="$GAME_TYPE" MANIFEST="$engineManifest" "$HERE/stage-engine.sh" "$BUILD" "$CPYTHON" "$STAGE/engine"
rm -f "$STAGE/game-manifest.toml"
rm -f "$OUT"
SOURCE_TREE="${ENGINE_SOURCE:-}"
if [ -z "$SOURCE_TREE" ]; then
	SOURCE_TREE="${OUT%.*}.src"
	"$HERE/make-engine-source.sh" "$SOURCE_TREE" > /dev/null
fi
# a text for every licence the manifest names (LICENSES/ here; the demo's is its layer's)
licenses=(--license-file "$HERE/../../../LICENSES/GPL-2.0-or-later.txt")
for text in "$HERE"/LICENSES/*.txt; do
	case "$text" in *-Demo.txt) ;; *) licenses+=(--license-file "$text") ;; esac
done
"$VALHALLA" rune build "$STAGE" -o "$OUT" --source "$SOURCE_TREE" \
	"${licenses[@]}"
[ -n "${ENGINE_SOURCE:-}" ] || rm -rf "$SOURCE_TREE"
[ -n "${KEEP_STAGE:-}" ] || rm -rf "$STAGE"
ls -l "$OUT" "${OUT%.*}.source.rune"
