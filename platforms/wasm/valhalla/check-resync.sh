#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Desync recovery between two devices (fork/VALHALLA.md, "Desync recovery"; Valhalla SPEC §20.6a):
# resync-check/ plays GAME on two devices of Valhalla's own networking, makes the joiner's server
# drift, and checks that Valhalla writes the reports, repairs the joiner, and that the joiner's
# client then shows the host's game. The reports are in WORKDIR/{host,joiner}/desync, pictures
# (.ppm) in WORKDIR. They hold the game's memory: private, as a save is.
#
#   check-resync.sh GAME.hall|GAME.rune WORKDIR STR,STREXTRA,INT,WIS,DEX,CON,CHR [PORT]
#
# The seven numbers are one party member's ability scores (STREXTRA: exceptional strength, 0 without),
# which nobody else in the game has. Environment: VALHALLA_SRC (Valhalla's source tree),
# CARGO_TARGET_DIR (default WORKDIR/target), and resync-check's own (see its main.rs). The demo:
#
#   CLICKS="200:320,256 330:219,380" SETTLE=900 check-resync.sh demo.hall WORKDIR 11,0,11,11,10,10,10
#
# (its start screen's Start, the chapter screen's Done). An installed game: with a save layer.
set -euo pipefail
usage="usage: check-resync.sh GAME WORKDIR STR,STREXTRA,INT,WIS,DEX,CON,CHR [PORT]"
GAME="$(realpath "${1:?$usage}")"
WORK="${2:?$usage}"
SCORES="${3:?$usage}"
SRC="$(realpath "${VALHALLA_SRC:?set VALHALLA_SRC to the source tree of Valhalla}")"
HERE="$(cd "$(dirname "$0")" && pwd)"
mkdir -p "$WORK"
WORK="$(realpath "$WORK")"
rm -rf "$WORK/driver" "$WORK/host" "$WORK/joiner"
cp -R "$HERE/resync-check" "$WORK/driver"
python3 -I - "$WORK/driver" "$SRC" <<'PY'
import json, pathlib, sys
Driver, Src = pathlib.Path (sys.argv[1]), sys.argv[2]
Text = (Driver / "Cargo.toml.in").read_text ()
# a TOML basic string escapes as JSON does
(Driver / "Cargo.toml").write_text (Text.replace ("@VALHALLA@", json.dumps (Src, ensure_ascii = False)[1:-1]))
PY
cp "$SRC/Cargo.lock" "$WORK/driver/Cargo.lock" # the dependency versions Valhalla was tested with
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$WORK/target}"
(cd "$WORK/driver" && cargo build --release --quiet)
"$CARGO_TARGET_DIR/release/resync-check" "$GAME" "$WORK" "$SCORES" ${4:+"$4"} | tee "$WORK/run.log"
for side in host joiner; do
	ls "$WORK/$side"/desync/desync-tick*.txt > /dev/null 2>&1 || { echo "FAILED: no desync report of the $side"; exit 1; }
done
