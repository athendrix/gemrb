#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Assembles the demo game's Valhalla session ROM folder (fork/CLIENT.md M5, fork/VALHALLA.md) and,
# with VALHALLA set, packs it into a .hall file:
#
#   pack-rom.sh BUILD_DIR CPYTHON_DIR OUT_DIR
#
# BUILD_DIR is where build.sh and build-client.sh put the modules, CPYTHON_DIR build-cpython.sh's
# directory. OUT_DIR is made afresh:
#
#   manifest.toml            this directory's
#   server.wasm, client.wasm the modules (stripped, client.wasm through wasm-opt)
#   server/gemrb.cfg, client/gemrb.cfg
#   server/game/             the game's files (the demo; GAME_DIR for another game; none with
#                            GAME_DIR=-, for an engine ROM a game folder is bound to)
#   server/gemrb/            GemRB's GUI scripts, override and unhardcoded data for GAME_TYPE
#                            (under server/: the only part of a ROM a server module sees, SPEC
#                            §19.2; clients see the whole ROM, so both read the same copy)
#   python/lib/python3.13/   the standard library subset the GUI scripts need (stdlib.txt)
#
# Python files are precompiled (unchecked-hash .pyc: the ROM's timestamps do not matter).
#
# Environment: GAME_TYPE (default demo), GAME_DIR (default the demo; - for none), VALHALLA (the
# valhalla CLI; packs OUT_DIR into OUT_DIR.hall), EXTRA_CLIENT_CFG (lines appended to
# client/gemrb.cfg), MANIFEST, SERVER_CFG, CLIENT_CFG (default this directory's manifest.toml,
# server.cfg and client.cfg; pack-game-rom.sh passes the engine ROM's).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../.." && pwd)"
BUILD="${1:?usage: pack-rom.sh BUILD_DIR CPYTHON_DIR OUT_DIR}"
CPYTHON="${2:?usage: pack-rom.sh BUILD_DIR CPYTHON_DIR OUT_DIR}"
OUT="${3:?usage: pack-rom.sh BUILD_DIR CPYTHON_DIR OUT_DIR}"
GAME_TYPE="${GAME_TYPE:-demo}"
GAME_DIR="${GAME_DIR:-$SRC/demo}"
MANIFEST="${MANIFEST:-$HERE/manifest.toml}"
SERVER_CFG="${SERVER_CFG:-$HERE/server.cfg}"
CLIENT_CFG="${CLIENT_CFG:-$HERE/client.cfg}"
BUILD_PYTHON="$CPYTHON/build-python/python"
GAME_KEY="$GAME_DIR/chitin.key"
[ "$GAME_DIR" = - ] && GAME_KEY="$MANIFEST"
for f in "$BUILD/gemrb-valhalla-server.stripped.wasm" "$BUILD/gemrb-valhalla-client.opt.wasm" "$BUILD_PYTHON" "$GAME_KEY" "$SERVER_CFG" "$CLIENT_CFG"; do
	[ -e "$f" ] || { echo "missing $f (build.sh, build-client.sh, build-cpython.sh)" >&2; exit 1; }
done
case "$GAME_TYPE" in *[!a-z0-9]* | "") echo "bad GAME_TYPE: $GAME_TYPE" >&2; exit 1 ;; esac
case "$GAME_TYPE" in
	bg2ee | bgee) SCRIPTS=bg2 ;;
	how) SCRIPTS=iwd ;;
	*) SCRIPTS="$GAME_TYPE" ;;
esac

rm -rf "$OUT"
mkdir -p "$OUT/server/gemrb/GUIScripts" "$OUT/server/gemrb/override" "$OUT/server/gemrb/unhardcoded" "$OUT/client" \
	"$OUT/python/lib/python3.13"
cp "$MANIFEST" "$OUT/manifest.toml"
cp "$BUILD/gemrb-valhalla-server.stripped.wasm" "$OUT/server.wasm"
cp "$BUILD/gemrb-valhalla-client.opt.wasm" "$OUT/client.wasm"
sed "s/^GameType = .*/GameType = $GAME_TYPE/" "$SERVER_CFG" > "$OUT/server/gemrb.cfg"
sed "s/^GameType = .*/GameType = $GAME_TYPE/" "$CLIENT_CFG" > "$OUT/client/gemrb.cfg"
if [ -n "${EXTRA_CLIENT_CFG:-}" ]; then printf '%s\n' "$EXTRA_CLIENT_CFG" >> "$OUT/client/gemrb.cfg"; fi

# the game (without GemRB's own files the demo keeps next to it)
if [ "$GAME_DIR" != - ]; then
	mkdir -p "$OUT/server/game"
	cp -R "$GAME_DIR/." "$OUT/server/game/"
	rm -f "$OUT/server/game/tester.cfg"
fi
# GemRB's data for this game type
cp "$SRC"/gemrb/GUIScripts/*.py "$OUT/server/gemrb/GUIScripts/"
cp -R "$SRC/gemrb/GUIScripts/$SCRIPTS" "$OUT/server/gemrb/GUIScripts/"
for dir in override unhardcoded; do
	for sub in "$GAME_TYPE" shared; do
		[ -d "$SRC/gemrb/$dir/$sub" ] && cp -R "$SRC/gemrb/$dir/$sub" "$OUT/server/gemrb/$dir/"
	done
done
# the standard library subset, and everything precompiled
(cd "$CPYTHON/Python-3.13.18/Lib" && tar cf - $(grep -v '^#' "$HERE/stdlib.txt")) | tar xf - -C "$OUT/python/lib/python3.13"
"$BUILD_PYTHON" -I -m compileall -q --invalidation-mode unchecked-hash -s "$OUT" -p / "$OUT/python" "$OUT/server/gemrb/GUIScripts" > /dev/null

du -sh "$OUT"
if [ -n "${VALHALLA:-}" ]; then
	"$VALHALLA" pack "$OUT" -o "$OUT.hall"
	ls -l "$OUT.hall"
fi
