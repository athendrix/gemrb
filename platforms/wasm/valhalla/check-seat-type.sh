#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# The system keyboard path in `valhalla run` (fork/VALHALLA.md, "A new game"; Valhalla SPEC §7.8): a
# player in the game exports their character, typing its name into the host's text box
# (`--seat-type`), and the export reaches their device (`--save-to`). gemrb/client/
# session-two-seats.sh checks the same with the client host (`--type`); this is the real host.
#
#   check-seat-type.sh GAME.rune WORKDIR
#
# GAME.rune: EET with the 5e mod (the store tool's layers, or a converted EET-5e install) with
# "000000026-Test Save" as a save layer on top (make-save-layer.sh). The inputs are timed for that
# save at 1024x768 (the manifest's logical size, so pointer units are pixels): the client loads it,
# the 5e choices on load are answered with the keys (a background, its abilities, the level 4
# improvement), R opens the record screen, a click on Export opens its name field, the seat types
# the name, a click on Done exports. Another save needs other inputs (take --screenshot of the
# frames before each step).
# Environment: VALHALLA (the CLI; default valhalla on PATH).
set -euo pipefail
usage="usage: check-seat-type.sh GAME.rune WORKDIR"
GAME="${1:?$usage}"
WORK="${2:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
NAME=Valtest
rm -rf "$WORK"
mkdir -p "$WORK/device"
inputs=(
	--seat-keys 0:620-623:1 --seat-keys 0:680-683:7 --seat-keys 0:740-743:1 --seat-keys 0:800-803:1
	--seat-keys 0:860-866:R
	--seat-pointer 0:890-960:768,670 --seat-pointer 0:900-912:768,670:L
	--seat-type "0:930:$NAME"
	--seat-pointer 0:980-1060:380,702 --seat-pointer 0:990-1002:380,702:L
)
# --timing: every frame rendered, as on a real host (the client's loading screen advances with them)
"$VALHALLA" run --no-gpu --timing --frames 1060 --size 1024x768 "${inputs[@]}" --save-to "$WORK/device" \
	--screenshot "$WORK/last.png" "$GAME" > "$WORK/run.log" 2>&1 || { tail -20 "$WORK/run.log"; echo "FAILED: valhalla run"; exit 1; }
status=0
grep -q "text entry yes" "$WORK/run.log" || { echo "the client was not offered text entry"; status=1; }
grep -q "seat 0 typed Some(\"$NAME\")" "$WORK/run.log" || { echo "the seat's text was not typed"; status=1; }
chr="$WORK/device/seat-0/$NAME.chr"
[ "$(head -c 4 "$chr" 2> /dev/null)" = "CHR " ] || { echo "no $NAME.chr on the device (see $WORK/last.png)"; status=1; }
[ "$status" = 0 ] && echo "seat-type check: the name typed in the host's text box named the export on the device"
exit "$status"
