#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Makes GemRB's engine rune (fork/VALHALLA.md, "Packaging"; Valhalla docs/SPEC.md §23.2, §28.1): a
# base rune with an [engine] section holding the two modules, GemRB's GUI scripts and data,
# CPython's library and the configs, but no game. A game folder becomes a layer on it:
#
#   pack-engine.sh BUILD_DIR CPYTHON_DIR OUT.rune
#   valhalla bind OUT.rune GAME_FOLDER -o game.hall      # or: valhalla rune build GAME_FOLDER --parent OUT.rune
#
# The layer's files go under server/game (the engine's mount), unmodified; files over 4 MiB are
# stored as 64 KiB chunks read on demand (SPEC §3.4).
#
# Environment: VALHALLA (the CLI; default valhalla on PATH), GAME_TYPE (default bg2ee), MANIFEST,
# SERVER_CFG, CLIENT_CFG (default game/manifest.toml, game/server.cfg, game/client.cfg; demo:
# this directory's), ENGINE_ID, ENGINE_NAME (the engine rune's own [rom] id and name),
# EXTRA_SERVER_CFG, EXTRA_CLIENT_CFG, KEEP_STAGE (keep the staged folder next to OUT.rune).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
usage="usage: pack-engine.sh BUILD_DIR CPYTHON_DIR OUT.rune"
BUILD="${1:?$usage}"
CPYTHON="${2:?$usage}"
OUT="${3:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
GAME_TYPE="${GAME_TYPE:-bg2ee}"
if [ "$GAME_TYPE" = demo ]; then
	MANIFEST="${MANIFEST:-$HERE/manifest.toml}"
	SERVER_CFG="${SERVER_CFG:-$HERE/server.cfg}"
	CLIENT_CFG="${CLIENT_CFG:-$HERE/client.cfg}"
else
	MANIFEST="${MANIFEST:-$HERE/game/manifest.toml}"
	SERVER_CFG="${SERVER_CFG:-$HERE/game/server.cfg}"
	CLIENT_CFG="${CLIENT_CFG:-$HERE/game/client.cfg}"
fi
ENGINE_ID="${ENGINE_ID:-org.gemrb.bg5e.engine.$GAME_TYPE}"
ENGINE_NAME="${ENGINE_NAME:-GemRB (5e co-op) engine, $GAME_TYPE}"
case "$ENGINE_ID" in *[!a-z0-9.-]* | "") echo "bad ENGINE_ID: $ENGINE_ID" >&2; exit 1 ;; esac
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
case "$OUT" in *.rune | *.hall) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac

STAGE="${OUT%.*}.stage"
GAME_TYPE="$GAME_TYPE" MANIFEST="$MANIFEST" SERVER_CFG="$SERVER_CFG" CLIENT_CFG="$CLIENT_CFG" \
	"$HERE/stage-engine.sh" "$BUILD" "$CPYTHON" "$STAGE"
# the engine's own name, and the [engine] section games are bound with
python3 -I "$HERE/set-rom.py" "$STAGE/manifest.toml" "$ENGINE_ID" "$ENGINE_NAME" "$HERE/game/engine.toml"
rm -f "$OUT"
"$VALHALLA" rune build "$STAGE" -o "$OUT"
[ -n "${KEEP_STAGE:-}" ] || rm -rf "$STAGE"
ls -l "$OUT"
