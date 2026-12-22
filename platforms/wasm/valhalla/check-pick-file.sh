#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# A player's own files in `valhalla run` (fork/VALHALLA.md, "Portraits and voice sets"; Valhalla SPEC
# §20.11): one seat starts a new Shadows of Amn game and creates a character through every window of
# the 5e character creation, picking its own portrait and voice set at the host's file prompt
# (`--pick-file`) and typing its name (`--seat-type`); the files reach the server with the character.
# In a second run it cancels the voice prompt, which must leave the window usable (cancelling the
# portrait prompt opens the ROM's own list of custom portraits instead: not clicked through here).
#
#   check-pick-file.sh GAME.rune WORKDIR
#
# GAME.rune: BG2:EE with the 5e mod, without a save layer (make-bg2ee-hall.sh's bg5e.rune). The clicks
# are for 1024x768, the manifest's logical size (after a change of a window, take --screenshot of the
# frames before each step). Environment: VALHALLA (the CLI; default valhalla on PATH).
set -euo pipefail
usage="usage: check-pick-file.sh GAME.rune WORKDIR"
GAME="${1:?$usage}"
WORK="${2:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
HERE="$(cd "$(dirname "$0")" && pwd)"
rm -rf "$WORK"
mkdir -p "$WORK"
python3 -I "$HERE/../../../gemrb/client/session-own-files.py" "$WORK"
# FRAME:X,Y: a left click
clicks=(
	40:243,331 80:539,660             # Shadows of Amn, the options' Done
	140:243,331                       # Create your character
	200:192,241 250:135,415 280:538,738 # Gender: male, Done
	320:508,664 380:192,274           # Custom portrait (the prompt); Race
	420:192,241 450:538,738           # human, Done
	490:192,307 540:192,229 580:538,738 # Class: fighter, no kit, Done
	620:192,340 660:192,273 690:538,738 # Alignment: neutral good, Done
	730:192,373 800:538,660           # Abilities: as rolled, Done
	850:57,437 890:538,738            # Background: soldier, Done
	940:100,255 980:538,738           # +2 strength, +1 dexterity, Done
	1020:192,406 1070:445,266 1095:445,319 1120:445,376 1145:445,430 1170:538,738 # four proficiencies
	1220:192,439 1270:670,659         # Appearance: the colours' Done
	1320:115,491 1370:538,738         # Your own voice set (the prompt), Done
	1420:192,472 1500:510,461 1550:538,738 # Name (typed), Done, Accept
	1700:243,331                      # Start the game
)
inputs=()
for c in "${clicks[@]}"; do
	f="${c%%:*}" p="${c#*:}"
	inputs+=(--seat-pointer "0:$((f - 6))-$((f + 14)):$p" --seat-pointer "0:$f-$((f + 8)):$p:L")
done
run() { # NAME PORTRAIT VOICE
	"$VALHALLA" run --no-gpu --timing --frames 1900 --size 1024x768 "${inputs[@]}" --seat-type 0:1470:Tester \
		--pick-file "0:portrait:$2" --pick-file "0:voice:$3" --screenshot "$WORK/$1.png" "$GAME" > "$WORK/$1.log" 2>&1 \
		|| { tail -20 "$WORK/$1.log"; echo "FAILED: valhalla run ($1)"; exit 1; }
}
status=0
want() { grep -Eq "$2" "$WORK/$1.log" || { echo "$1: $3 (see $WORK/$1.log, .png)"; status=1; }; }
run picked "$WORK/my-portrait.bmp" "$WORK/my-voice.zip"
want picked 'seat 0 picks my-portrait.bmp' "the client did not ask for a portrait"
want picked 'seat 0 picks my-voice.zip' "the client did not ask for a voice set"
# the portrait's two sizes (...l, ...s) and the voice set
[ "$(grep -Ec "server: seat 0 uploaded #" "$WORK/picked.log")" = 3 ] || { echo "picked: not the portrait's two sizes and the voice set"; status=1; }
run cancelled "$WORK/my-portrait.bmp" -
want cancelled 'seat 0 cancels its "voice" request' "the client did not ask for a voice set"
[ "$(grep -Ec "server: seat 0 uploaded #" "$WORK/cancelled.log")" = 2 ] || { echo "cancelled: not just the portrait uploaded"; status=1; }
for r in picked cancelled; do
	want "$r" 'server: the new game started at tick [0-9]+ with 1 characters' "the game did not start"
	if grep -q "\[Python\]" "$WORK/$r.log"; then echo "$r: a script error"; grep "\[Python\]" "$WORK/$r.log" | tail -n 1; status=1; fi
done
[ "$status" = 0 ] && echo "pick-file check: the seat's portrait and voice set reached the server; a cancelled prompt left character creation usable"
exit "$status"
