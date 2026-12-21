#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The demo game as a Valhalla session game (fork/CLIENT.md M5, fork/VALHALLA.md "Packaging"), as
# layers (Valhalla docs/SPEC.md §28.1): GemRB's engine rune with the demo's files as a data rune on
# it, and both bundled into one .hall:
#
#   pack-rom.sh BUILD_DIR CPYTHON_DIR OUT
#
#   OUT/engine.rune   pack-engine.sh with GAME_TYPE=demo: the modules, GemRB's data, CPython's
#                     library, this directory's manifest.toml, server.cfg and client.cfg
#   OUT/demo.rune     the demo folder (without GemRB's tester.cfg) under server/game
#   OUT.hall          the two runes bundled: the game to run (`valhalla check OUT.hall`)
#
# BUILD_DIR is where build.sh and build-client.sh put the modules, CPYTHON_DIR build-cpython.sh's
# directory. Environment: VALHALLA (the CLI; default valhalla on PATH), EXTRA_SERVER_CFG,
# EXTRA_CLIENT_CFG (lines appended to the engine's server/gemrb.cfg and client/gemrb.cfg).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../.." && pwd)"
usage="usage: pack-rom.sh BUILD_DIR CPYTHON_DIR OUT"
BUILD="${1:?$usage}"
CPYTHON="${2:?$usage}"
OUT="${3:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }

rm -rf "$OUT" "$OUT.hall"
mkdir -p "$OUT"
GAME_TYPE=demo ENGINE_ID=org.gemrb.bg5e.engine.demo ENGINE_NAME="GemRB (5e co-op) engine, demo" VALHALLA="$VALHALLA" \
	"$HERE/pack-engine.sh" "$BUILD" "$CPYTHON" "$OUT/engine.rune"
# the demo as the game folder, without the files GemRB's own test runs keep in it
DATA="$OUT/demo.data"
mkdir -p "$DATA"
cp -R "$SRC/demo/." "$DATA/"
rm -f "$DATA/tester.cfg" "$DATA/GemRB.log" "$DATA/gemrb_console.txt" "$DATA/gemrb_path.txt"
"$VALHALLA" rune build "$DATA" --parent "$OUT/engine.rune" -o "$OUT/demo.rune" --name "GemRB demo (5e co-op)" \
	--id org.gemrb.bg5e.demo --game-version 0.2.0 --license "GPL-2.0-or-later AND LicenseRef-Redistributable-GemRB-Demo" \
	--license-file "$SRC/LICENSES/GPL-2.0-or-later.txt" --license-file "$HERE/LICENSES/LicenseRef-Redistributable-GemRB-Demo.txt" \
	--source "$DATA" --description "GemRB's demo game, co-op: a deterministic server and GemRB as each seat's client"
rm -rf "$DATA"
"$VALHALLA" rune bundle "$OUT/engine.rune" "$OUT/demo.rune" -o "$OUT.hall"
ls -l "$OUT/engine.rune" "$OUT/demo.rune" "$OUT.hall"
