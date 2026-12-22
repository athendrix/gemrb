#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Lays out GemRB's engine for a Valhalla session (fork/VALHALLA.md, fork/CLIENT.md M5): the
# folder pack-engine.sh makes an engine rune of and pack-converter.sh puts into the converter:
#
#   stage-engine.sh BUILD_DIR CPYTHON_DIR OUT_DIR
#
# BUILD_DIR is where build.sh and build-client.sh put the modules, CPYTHON_DIR build-cpython.sh's
# directory. OUT_DIR is made afresh:
#
#   manifest.toml            MANIFEST (default this directory's, the demo's)
#   THIRD-PARTY.txt          the libraries linked into the modules, with their licences
#   server.wasm, client.wasm the modules (stripped, client.wasm through wasm-opt)
#   server/gemrb.cfg, client/gemrb.cfg
#   server/gemrb/            GemRB's GUI scripts, override and unhardcoded data for GAME_TYPE
#                            (under server/: the only part of a ROM a server module sees, SPEC
#                            §19.2; clients see the whole ROM, so both read the same copy)
#   python/lib/python3.13/   the standard library subset the GUI scripts need (stdlib.txt)
#
# The game itself goes under server/game, as a layer (pack-engine.sh, pack-rom.sh) or copied by
# the converter (pack-converter.sh). Python files are precompiled (unchecked-hash .pyc: the ROM's
# timestamps do not matter).
#
# Environment: GAME_TYPE (default demo), MANIFEST, SERVER_CFG, CLIENT_CFG (default this
# directory's manifest.toml, server.cfg and client.cfg), EXTRA_SERVER_CFG, EXTRA_CLIENT_CFG (lines
# appended to server/gemrb.cfg and client/gemrb.cfg).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../.." && pwd)"
BUILD="${1:?usage: stage-engine.sh BUILD_DIR CPYTHON_DIR OUT_DIR}"
CPYTHON="${2:?usage: stage-engine.sh BUILD_DIR CPYTHON_DIR OUT_DIR}"
OUT="${3:?usage: stage-engine.sh BUILD_DIR CPYTHON_DIR OUT_DIR}"
GAME_TYPE="${GAME_TYPE:-demo}"
MANIFEST="${MANIFEST:-$HERE/manifest.toml}"
SERVER_CFG="${SERVER_CFG:-$HERE/server.cfg}"
CLIENT_CFG="${CLIENT_CFG:-$HERE/client.cfg}"
BUILD_PYTHON="$CPYTHON/build-python/python"
for f in "$BUILD/gemrb-valhalla-server.stripped.wasm" "$BUILD/gemrb-valhalla-client.opt.wasm" "$BUILD_PYTHON" "$MANIFEST" "$SERVER_CFG" "$CLIENT_CFG"; do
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
cp "$HERE/THIRD-PARTY.txt" "$OUT/THIRD-PARTY.txt"
cp "$BUILD/gemrb-valhalla-server.stripped.wasm" "$OUT/server.wasm"
cp "$BUILD/gemrb-valhalla-client.opt.wasm" "$OUT/client.wasm"
sed "s/^GameType = .*/GameType = $GAME_TYPE/" "$SERVER_CFG" > "$OUT/server/gemrb.cfg"
sed "s/^GameType = .*/GameType = $GAME_TYPE/" "$CLIENT_CFG" > "$OUT/client/gemrb.cfg"
if [ -n "${EXTRA_SERVER_CFG:-}" ]; then printf '%s\n' "$EXTRA_SERVER_CFG" >> "$OUT/server/gemrb.cfg"; fi
if [ -n "${EXTRA_CLIENT_CFG:-}" ]; then printf '%s\n' "$EXTRA_CLIENT_CFG" >> "$OUT/client/gemrb.cfg"; fi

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

