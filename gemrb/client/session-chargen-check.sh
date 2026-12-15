#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# A session's character creation against single player chargen, on a real BG2:EE install
# (fork/VALHALLA.md, "A new game"): a server (gemrb-valhalla-smoke) starts a new Shadows of Amn
# game from its start menu, and a client (gemrb-valhalla-client-host on its views) opens the
# chargen of its start screen and runs session-chargen-check.py, which makes characters both ways
# (CharGenEnd.py and the server's SessionCharGen::Create) and compares them, for a Shadows of Amn
# and a Throne of Bhaal start (made at level 1 with no experience, then the campaign's experience as the
# start gives it), then session-levelup-check.py, which levels characters up both ways, one level per
# level-up until none is due (LevelUp.py and the server's SessionLevelUp). Also writes shots of the host's start screen, a
# guest's, and the chargen window.
# usage: session-chargen-check.sh SMOKE CLIENT_HOST MANIFEST GEMRBPATH PLUGINSPATH GAMEPATH WORKDIR
set -eu
smoke=$1 host=$2 manifest=$3 gemrbpath=$4 pluginspath=$5 gamepath=$6 work=$7
here=$(cd "$(dirname "$0")" && pwd)
rm -rf "$work"
mkdir -p "$work/rom/client" "$work/saves"
set -- -s GameType=bg2ee -s "GamePath=$gamepath" -s GameLanguagePath=lang/en_US -s "GemRBPath=$gemrbpath" \
	-s "PluginsPath=$pluginspath" -s "SavePath=$work/saves"
# the lobby (seat 1 sees it too), then the host's new game at tick 2
"$smoke" "$@" -s CachePath="$work/cache-server" -s ValhallaLoadSave=menu --play 20 --seats 2 \
	--dump-views "$work/lobby.gvd" --dump-seat 1 > "$work/lobby.log" 2>&1 || { echo "the lobby failed"; tail -5 "$work/lobby.log"; exit 1; }
"$smoke" "$@" -s CachePath="$work/cache-server" -s ValhallaLoadSave=menu --play 80 --seats 1 \
	--session 2:0:newgame:0 --dump-views "$work/chargen.gvd" > "$work/chargen.log" 2>&1 || { echo "the new game failed"; tail -5 "$work/chargen.log"; exit 1; }
cp "$manifest" "$work/rom/manifest.toml"
cat > "$work/rom/client/gemrb.cfg" << EOF
GameType = bg2ee
GamePath = $gamepath
GameLanguagePath = lang/en_US
GemRBPath = $gemrbpath
PluginsPath = $pluginspath
CachePath = $work/cache-client
SavePath = $work/saves
ValhallaTickHz = 15
ValhallaLoadSave = menu
EOF
run() {
	name=$1
	shift
	"$host" --rom "$work/rom" --display 1280x720 "$@" > "$work/$name.log" 2>&1 || { echo "$name: the client failed"; tail -5 "$work/$name.log"; exit 1; }
	if grep -q Traceback "$work/$name.log"; then
		echo "$name: a script failed"
		grep -A8 Traceback "$work/$name.log" | head -20
		exit 1
	fi
}
run start-host --views "$work/lobby.gvd" --updates 30 --shot-at "25:$work/start-host.ppm"
run start-seat1 --views "$work/lobby.gvd" --seat 1 --updates 30 --shot-at "25:$work/start-seat1.ppm"
run compare --views "$work/chargen.gvd" --updates 60 --python "30:import ValhallaStart; ValhallaStart.CreateCharacter()" \
	--shot-at "40:$work/chargen.ppm" \
	--python "45:CHECK_OUT='$work/compare.txt'; exec(open('$here/session-chargen-check.py').read())"
# the same characters starting a Throne of Bhaal game
run compare-tob --views "$work/chargen.gvd" --updates 60 --python "30:import ValhallaStart; ValhallaStart.CreateCharacter()" \
	--python "45:CHECK_OUT='$work/compare-tob.txt'; CHECK_TOB=1; exec(open('$here/session-chargen-check.py').read())"
# level-ups: single player's LevelUp.py against the server's SessionLevelUp
run levelup --views "$work/chargen.gvd" --updates 60 --python "30:import ValhallaStart; ValhallaStart.CreateCharacter()" \
	--python "45:CHECK_OUT='$work/levelup.txt'; CHECKS_DIR='$here'; exec(open('$here/session-levelup-check.py').read())"
status=0
for result in compare compare-tob levelup; do
	echo "== $result"
	cat "$work/$result.txt"
	grep -qx "RESULT ok" "$work/$result.txt" || status=1
done
exit $status
