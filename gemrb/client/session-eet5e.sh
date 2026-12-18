#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Two players start Baldur's Gate on EET with the bg5e mod, live (fork/VALHALLA.md, "A new game";
# fork/BG1-EET.md): a session server (gemrb-valhalla-smoke --live) and a client per seat
# (gemrb-valhalla-client-host --live), in lockstep. The host chooses the 5e options (the standard
# array) and campaign 2 (Baldur's Gate); each seat makes a 5e character with chargen's steps and a
# background (session-eet5e.py), the host typing its name on the keyboard (--type) and seat 1 taking
# a Random name; the host starts the game in Candlekeep at level 1. Then both walk, Imoen talks to
# the protagonist and the host answers with the keyboard ("3"), the host (a trusted seat here,
# ValhallaHostSeat=0, as a console would be) makes a gibberling appear and both attack it, the host
# saves under a typed name and loads that save. At the end both clients report the party, which must be the same; the server checks
# every view and event. Shots of every step go to WORKDIR/shots.
# usage: session-eet5e.sh SMOKE CLIENT_HOST MANIFEST GEMRBPATH PLUGINSPATH GAMEPATH WORKDIR
set -eu
smoke=$1 host=$2 manifest=$3 gemrbpath=$4 pluginspath=$5 gamepath=$6 work=$7
here=$(cd "$(dirname "$0")" && pwd)
rm -rf "$work"
mkdir -p "$work/shots" "$work/saves-server"
sock="$work/session.sock"
rom() {
	mkdir -p "$work/rom$1/client" "$work/saves-seat$1"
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
}
rom 0
rom 1
lib="CHECKS_DIR='$here'; WORK='$work'; exec(open('$here/session-eet5e.py').read())"
py() {
	echo "$1:$lib; $2"
}
shot() {
	echo "--shot-at $1:$work/shots/$2.ppm"
}
client() {
	seat=$1 name=$2
	shift 2
	"$host" --rom "$work/rom$seat" --live "$sock" --seat "$seat" --display 1280x720 --renders-per-update 1 "$@" > "$work/$name.log" 2>&1
}
array="import ValhallaStart, GameOptions5e; v = GameOptions5e.Defaults (); v['ABILITY_SCORES'] = 2; ValhallaStart.StartNewGame (2, GameOptions5e.Encode (v))"

"$smoke" -s GameType=bg2ee -s "GamePath=$gamepath" -s GameLanguagePath=lang/en_US -s "GemRBPath=$gemrbpath" \
	-s "PluginsPath=$pluginspath" -s "SavePath=$work/saves-server" -s "CachePath=$work/cache-server" -s ValhallaLoadSave=menu \
	-s ValhallaHostSeat=0 --play 30000 --seats 6 --live "$sock" > "$work/server.log" 2>&1 &
server=$!
while [ ! -S "$sock" ]; do sleep 0.2; done

# shellcheck disable=SC2046
client 0 host --updates "${HOST_UPDATES:-2100}" --report-party \
	$(shot 10 01-host-lobby) --python "12:$array" \
	$(shot 40 02-host-new-game) --python "45:import ValhallaStart; ValhallaStart.CreateCharacter ()" \
	$(shot 70 03-host-chargen) --python "$(py 85 'Prepare (0)')" --python "$(py 88 'OpenName ()')" --type "90:Ana Hoste^" $(shot 111 04-host-typed-name) \
	--python "$(py 112 'Finish (0)')" $(shot 140 05-host-made) \
	$(shot 300 07-host-before-start) --python "305:import ValhallaStart; ValhallaStart.StartGame ()" \
	$(shot 650 08-host-candlekeep) --python "$(py 652 "Where ('host start')")" \
	--python "$(py 656 'ChooseOne (1)')" --python "$(py 664 'ChooseOne (1)')" --python "$(py 672 'ChooseOne (1)')" \
	--python "$(py 680 'Ready (1)')" $(shot 690 09-host-ready) \
	--python "$(py 692 "Act (1, 'MoveToOffset([60.40])')")" $(shot 760 10-host-walked) \
	$(shot 1250 11-host-talk) --type "1255:3" $(shot 1270 11b-host-answered) \
	--python "1280:import GUIWORLD; GUIWORLD.CloseContinueWindow ()" --python "1295:import GUIWORLD; GUIWORLD.CloseContinueWindow ()" \
	$(shot 1310 11c-host-talked) --python "$(py 1311 "Where ('host after talk')")" \
	$(shot 1336 12a-host-spawned) --python "1330:import GemRB; GemRB.ExecuteString ('CreateCreature(\"GIBBER\",[2860.1900],0)')" \
	--python "$(py 1340 "Act (1, 'Attack(NearestEnemyOf(Myself))')")" $(shot 1360 12b-host-fight) --python "$(py 1380 "Act (1, 'Attack(NearestEnemyOf(Myself))')")" $(shot 1400 12-host-fight) \
	--python "$(py 1600 "Where ('host after fight')")" $(shot 1600 13-host-after-fight) \
	--python "$(py 1610 'OpenSave ()')" --type "1612:Typed Save" $(shot 1634 14-host-save-name) \
	--python "$(py 1636 'Save ()')" $(shot 1700 15-host-saved) \
	--python "$(py 1750 "Load ('Typed Save')")" $(shot 1900 16-host-loaded) \
	--python "$(py 2000 "Where ('host end')")" $(shot 2090 17-host-end) &
host0=$!
sleep 1
client 1 seat1 --updates "${SEAT1_UPDATES:-4000}" --report-party \
	$(shot 10 01-seat1-lobby) $(shot 100 05-seat1-new-game) \
	--python "105:import ValhallaStart; ValhallaStart.CreateCharacter ()" $(shot 130 05-seat1-chargen) \
	--python "$(py 135 'Prepare (1)')" --python "$(py 138 'OpenName ()')" --python "$(py 140 'RandomName ()')" $(shot 142 06-seat1-random-name) \
	--python "$(py 150 'Finish (1)')" $(shot 200 06-seat1-made) \
	$(shot 640 09-seat1-candlekeep) --python "$(py 654 "Where ('seat1 start')")" \
	--python "$(py 658 'ChooseOne (2)')" --python "$(py 666 'ChooseOne (2)')" --python "$(py 682 'Ready (2)')" \
	--python "$(py 695 "Act (2, 'MoveToPoint([2800.1900])')")" $(shot 765 10-seat1-walked) \
	--python "$(py 1298 "Act (2, 'Attack(NearestEnemyOf(Myself))')")" $(shot 1360 12-seat1-fight) \
	$(shot 1860 16-seat1-loaded) --python "$(py 1950 "Where ('seat1 end')")" $(shot 2000 17-seat1-end) || true
wait $host0 || true
wait $server || true
if python3 -c "import PIL" 2> /dev/null; then
	for ppm in "$work"/shots/*.ppm; do
		[ -f "$ppm" ] || continue
		python3 -c "import sys; from PIL import Image; Image.open(sys.argv[1]).save(sys.argv[2])" "$ppm" "${ppm%.ppm}.png" && rm "$ppm"
	done
fi
status=0
for log in host seat1; do
	if grep -q "Traceback\|the GUIScript failed" "$work/$log.log"; then
		echo "$log: a script failed"
		grep -B2 -A8 "Traceback\|the GUIScript failed" "$work/$log.log" | grep -v "^\[rom\] \[CharAnim\|ResourceManager" | head -30
		status=1
	fi
done
# the same party on both machines: the clients' reports after their last update
grep "^pc " "$work/host.log" | sed 's/ hp [0-9]*\/[0-9]*//' > "$work/party-host.txt" || true
grep "^pc " "$work/seat1.log" | sed 's/ hp [0-9]*\/[0-9]*//' > "$work/party-seat1.txt" || true
if ! cmp -s "$work/party-host.txt" "$work/party-seat1.txt"; then
	echo "the clients' parties differ:"
	diff "$work/party-host.txt" "$work/party-seat1.txt" || true
	status=1
fi
cat "$work/notes.txt" 2> /dev/null || true
grep "^live:\|^play:\|FAILED\|^ok" "$work/server.log" || true
exit $status
