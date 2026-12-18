#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Two players through a new game on a real BG2:EE install, live (fork/VALHALLA.md, "A new game"):
# a session server (gemrb-valhalla-smoke --live) and one client per seat
# (gemrb-valhalla-client-host --live), in lockstep. The host (seat 0) starts a Shadows of Amn
# game and creates the protagonist and a second character, seat 1 creates its own, the host
# starts the game, both play it, the host hands its second character to seat 1, seat 1 leaves
# (its client quits) and rejoins (a new client). The players' presses are the GUI's own calls
# (ValhallaStart.NewGame, CreateCharacter, StartGame; the characters are made by chargen's steps,
# session-chargen-check.py's Make, and finished by CharGenEnd.py; GemRB.AssignPlayerSeat as the
# portrait menu does). Shots of every step go to WORKDIR/shots (PPM; PNG when Pillow is there).
# usage: session-two-seats.sh SMOKE CLIENT_HOST MANIFEST GEMRBPATH PLUGINSPATH GAMEPATH WORKDIR
set -eu
smoke=$1 host=$2 manifest=$3 gemrbpath=$4 pluginspath=$5 gamepath=$6 work=$7
here=$(cd "$(dirname "$0")" && pwd)
rm -rf "$work"
mkdir -p "$work/rom/client" "$work/shots" "$work/saves-server"
sock="$work/session.sock"
cp "$manifest" "$work/rom/manifest.toml"
rom() {
	# a seat's machine: its own cache and save folder
	mkdir -p "$work/rom$1/client"
	cp "$manifest" "$work/rom$1/manifest.toml"
	cat > "$work/rom$1/client/gemrb.cfg" << EOF
GameType = bg2ee
GamePath = $gamepath
GameLanguagePath = lang/en_US
GemRBPath = $gemrbpath
PluginsPath = $pluginspath
CachePath = $work/cache-seat$1
SavePath = $work/saves-seat$1
ValhallaLoadSave = menu
EOF
	mkdir -p "$work/saves-seat$1"
}
rom 0
rom 1
lib="CHECKS_DIR='$here'; exec(open('$here/session-two-seats.py').read())"
# character N (session-two-seats.py): its ability roll, then the character with it
roll() {
	echo "$lib; Roll ($1)"
}
make() {
	echo "$lib; Finish ($1)"
}
# the host gives seat 1 the party member named NAME (the portrait menu's AssignPlayerSeat)
give() {
	echo "[GemRB.AssignPlayerSeat (s, 1) for s in range (1, GemRB.GetPartySize () + 1) if GemRB.GetPlayerName (s, 0) == '$1']"
}
shot() {
	echo "--shot-at $1:$work/shots/$2.ppm"
}
client() {
	seat=$1 name=$2
	shift 2
	"$host" --rom "$work/rom$seat" --live "$sock" --seat "$seat" --display 1280x720 --renders-per-update 1 "$@" > "$work/$name.log" 2>&1
}

"$smoke" -s GameType=bg2ee -s "GamePath=$gamepath" -s GameLanguagePath=lang/en_US -s "GemRBPath=$gemrbpath" \
	-s "PluginsPath=$pluginspath" -s "SavePath=$work/saves-server" -s "CachePath=$work/cache-server" -s ValhallaLoadSave=menu \
	--play 20000 --seats 6 --live "$sock" > "$work/server.log" 2>&1 &
server=$!
while [ ! -S "$sock" ]; do sleep 0.2; done

# shellcheck disable=SC2046
client 0 host --updates 1650 --report-party \
	$(shot 10 01-host-lobby) --python "12:import ValhallaStart; ValhallaStart.NewGame (0)" \
	$(shot 40 02-host-new-game) --python "45:import ValhallaStart; ValhallaStart.CreateCharacter ()" \
	$(shot 70 03-host-chargen) --python "72:$(roll 0)" --python "90:$(make 0)" \
	$(shot 110 04-host-protagonist-made) --python "115:import ValhallaStart; ValhallaStart.CreateCharacter ()" \
	--python "140:$(roll 1)" --python "160:$(make 1)" \
	$(shot 300 06-host-before-start) --python "305:import ValhallaStart; ValhallaStart.StartGame ()" \
	$(shot 650 08-host-in-game) --python "660:$(give 'Host Friend')" \
	--python "700:import PartyControl; PartyControl.OpenPartyControlWindow ()" $(shot 710 10-host-party-control) \
	--python "720:import PartyControl; PartyControl.TogglePartyControl ()" \
	$(shot 1000 12-host-seat1-left) --python "1400:$(give 'Seat Two')" $(shot 1640 15-host-seat1-back) &
host0=$!
sleep 1
client 1 seat1 --updates 760 --report-party \
	$(shot 10 01-seat1-lobby) $(shot 100 05-seat1-new-game) \
	--python "105:import ValhallaStart; ValhallaStart.CreateCharacter ()" $(shot 130 05-seat1-chargen) \
	--python "135:$(roll 2)" --python "155:$(make 2)" $(shot 200 06-seat1-made) \
	$(shot 600 09-seat1-in-game) $(shot 750 11-seat1-given) || true
# seat 1 left (its client quit); a new one joins the running game
client 1 seat1-again --updates 700 --report-party $(shot 250 13-seat1-rejoined) \
	--python "260:import ValhallaStart; ValhallaStart.Join ()" $(shot 680 14-seat1-back-in-game) || true
wait $host0 || true
wait $server || true
if python3 -c "import PIL" 2> /dev/null; then
	for ppm in "$work"/shots/*.ppm; do
		python3 -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])" "$ppm" "${ppm%.ppm}.png" && rm "$ppm"
	done
fi
status=0
for log in host seat1 seat1-again; do
	if grep -q Traceback "$work/$log.log"; then
		echo "$log: a script failed"
		grep -A8 Traceback "$work/$log.log" | head -20
		status=1
	fi
done
grep "^live:\|^play:\|FAILED\|^ok" "$work/server.log" || true
exit $status
