#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# A 5e reaction prompt reaches the right seat, live (fork/5e/README.md, "Action economy"): a session
# server (gemrb-valhalla-smoke --live) on a game with the 5e rules (ACTION_ECONOMY in 5erules.2da),
# started from a save, and one client per seat (gemrb-valhalla-client-host --live). The host gives
# party slot 1 to seat 1; the server then asks party slot 1 about an opportunity attack
# (--ask-reaction, a test hook in place of a real fight). Seat 1's client must show the question
# (Reactions5e.py), the host's must say whom the game waits for, and seat 1's answer must reach the
# server and close the prompt for both. Shots go to WORKDIR/shots.
# usage: session-reaction-prompt.sh SMOKE CLIENT_HOST MANIFEST GEMRBPATH PLUGINSPATH GAMEPATH SAVEFOLDER WORKDIR
set -eu
smoke=$1 host=$2 manifest=$3 gemrbpath=$4 pluginspath=$5 gamepath=$6 save=$7 work=$8
rm -rf "$work"
mkdir -p "$work/shots" "$work/saves-server/save"
cp -r "$save" "$work/saves-server/save/"
slot=$(basename "$save")
sock="$work/session.sock"
rom() {
	mkdir -p "$work/rom$1/client" "$work/saves-seat$1/save"
	cp -r "$save" "$work/saves-seat$1/save/"
	cp "$manifest" "$work/rom$1/manifest.toml"
	cat > "$work/rom$1/client/gemrb.cfg" << CFG
GameType = bg2ee
GamePath = $gamepath
GameLanguagePath = lang/en_US
GemRBPath = $gemrbpath
PluginsPath = $pluginspath
CachePath = $work/cache-seat$1
SavePath = $work/saves-seat$1
ValhallaLoadSave = $work/saves-seat$1/save/$slot
CFG
}
rom 0
rom 1
# what a client's Reactions5e.py sees, appended to WORKDIR/reactions.txt
state="import GemRB, Reactions5e; P = GemRB.GetReactionPrompts5e (); open ('$work/reactions.txt', 'a').write ('REACTION-STATE seat=%s prompts=%s shown=%s window=%s\\n' % (Reactions5e.MySeat (), [(p['ID'], GemRB.GetPlayerSeat (p['Actor'])) for p in P], Reactions5e.Shown, Reactions5e.PromptWindow is not None))"
answer="import GemRB; P = GemRB.GetReactionPrompts5e (); GemRB.AnswerReaction5e (P[0]['ID'], P[0]['Actor'], 0); open ('$work/reactions.txt', 'a').write ('REACTION-ANSWERED %d\\n' % P[0]['ID'])"
# seat 1's reaction settings window, and the slot chooser of an upcastable spell (Magic Missile)
settings="import GemRB, Reactions5e; Reactions5e.OpenSettings (2); open ('$work/reactions.txt', 'a').write ('REACTION-SETTINGS %s\\n' % (GemRB.GetReactions5e (2),))"
upcast="import GemRB, ActionsWindow; i = GemRB.GetSpelldataIndex (2, 'SPWI112', 2); w = ActionsWindow.Upcast5eOffer (2, i + 2000) if i >= 0 else None; open ('$work/reactions.txt', 'a').write ('UPCAST index=%d offered=%s choices=%s\\n' % (i, w, ActionsWindow.Upcast5eChoices (2, 1, 'SPWI112', 1)))"
bar="import GemRB, ActionsWindow; ActionsWindow.Upcast5eWindow.Close (); ActionsWindow.SetupDisengage5e (GemRB.GetView ('ACTWIN'), 2, 0); open ('$work/reactions.txt', 'a').write ('BAR %s\\n' % (GemRB.GetPlayerActionRow (2),))"
shot() {
	echo "--shot-at $1:$work/shots/$2.ppm"
}
client() {
	seat=$1 name=$2
	shift 2
	"$host" --rom "$work/rom$seat" --live "$sock" --seat "$seat" --display 1280x720 --renders-per-update 1 "$@" > "$work/$name.log" 2>&1
}

"$smoke" -s GameType=bg2ee -s "GamePath=$gamepath" -s GameLanguagePath=lang/en_US -s "GemRBPath=$gemrbpath" \
	-s "PluginsPath=$pluginspath" -s "SavePath=$work/saves-server" -s "CachePath=$work/cache-server" \
	-s "ValhallaLoadSave=$work/saves-server/save/$slot" \
	--play 3000 --seats 2 --live "$sock" --assign 150:1:1 --ask-reaction 300:1:0 > "$work/server.log" 2>&1 &
server=$!
while [ ! -S "$sock" ]; do sleep 0.2; done

# shellcheck disable=SC2046
client 0 host --updates 520 --report-party \
	$(shot 280 01-host-before) --python "340:$state" $(shot 350 02-host-waiting) --python "470:$state" $(shot 480 04-host-after) &
host0=$!
sleep 1
# shellcheck disable=SC2046
client 1 seat1 --updates 500 --report-party \
	$(shot 280 01-seat1-before) --python "340:$state" $(shot 350 02-seat1-asked) \
	--python "400:$answer" --python "460:$state" $(shot 470 03-seat1-after) \
	--python "475:$settings" $(shot 480 05-seat1-reactions) --python "482:import Reactions5e; Reactions5e.CloseSettings ()" \
	--python "485:$upcast" $(shot 490 06-seat1-upcast) --python "492:$bar" || true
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
	# (only the reaction scripts' failures count: the game's own start scripts are not checked here)
	if grep -A12 Traceback "$work/$log.log" | grep -q "Reactions5e\|<string>"; then
		echo "$log: a script failed"
		grep -A12 Traceback "$work/$log.log" | head -24
		status=1
	fi
done
cat "$work/reactions.txt" 2> /dev/null || true
grep "^ask:\|^live:\|FAILED\|^ok" "$work/server.log" || true
# seat 1 was shown the question, the host was told it waits, the answer closed it for both
grep -q "REACTION-STATE seat=1 prompts=\[(1, 1)\] shown=1 window=True" "$work/reactions.txt" || { echo "seat 1 was not asked"; status=1; }
grep -q "REACTION-STATE seat=0 prompts=\[(1, 1)\] shown=1 window=False" "$work/reactions.txt" || { echo "the host did not wait for seat 1"; status=1; }
grep -q "REACTION-STATE seat=1 prompts=\[\] " "$work/reactions.txt" || { echo "seat 1's answer did not close the prompt"; status=1; }
grep -q "REACTION-STATE seat=0 prompts=\[\] " "$work/reactions.txt" || { echo "the host still sees the prompt"; status=1; }
grep -q "^UPCAST index=[0-9]* offered=True" "$work/reactions.txt" || { echo "no upcast offer"; status=1; }
grep -q "^BAR " "$work/reactions.txt" || { echo "the Disengage button failed"; status=1; }
grep -q "^ask: 0 prompt(s) still open" "$work/server.log" || { echo "the server's prompt is still open"; status=1; }
[ $status -eq 0 ] && echo "reaction prompt check: seat 1 asked, the host waited, the answer closed it"
exit $status
