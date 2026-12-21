#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Valhalla client module's display handling (fork/CLIENT.md, §2), natively: client.wasm's
# exports under a scripted host (gemrb-valhalla-client-host) on the demo, with the demo ROM's
# manifest. Checks that
# - the screen (and the presented frame) follows the display the host renders at, at least the
#   game's smallest screen, and stays when the display changes once windows are open;
# - a pointer in safe-area units lands on the frame pixel the host measured it on;
# - the open windows lie inside the screen at every size;
# - edge scrolling moves the view as far per second at 2 and at 8 renders per update;
# - the mirrored party members get their sheets (inventory, spells) from the details, and no
#   mirror equips a missing fist ("Invalid item equipped").
# With a 7th argument "gfx2d" the frames go through the host's 2D drawing service (the host's
# reference renderer, --gfx2d): the host's screen is then the display, and the engine's screen is
# drawn fitted into it; and with the service reported as drawing on the CPU (--gfx2d-cpu) the
# client keeps composing frames itself.
# usage: display-check.sh SIM VALHALLA_SMOKE CLIENT_HOST TESTER_CFG MANIFEST WORKDIR [gfx2d]
set -eu
sim=$1 smoke=$2 host=$3 cfg=$4 manifest=$5 work=$6 mode=${7:-fb}
hostflags=
[ "$mode" = gfx2d ] && hostflags=--gfx2d
rm -rf "$work"
mkdir -p "$work/rom/client" "$work/saves"
# a session's start: a save of the demo, which the server plays and the client loads (as
# pack-game-rom.sh's ROMs do)
"$sim" -c "$cfg" -s CachePath="$work/cache-sim" -s SavePath="$work/saves" --new-game --party protagon,protagon \
	--ticks 30 --save Valhalla > "$work/sim.log" 2>&1
save=$(find "$work/saves" -mindepth 2 -maxdepth 2 -type d -name '*-Valhalla' | head -n 1)
[ -n "$save" ] || { echo "no save made"; tail -5 "$work/sim.log"; exit 1; }
gamepath=$(sed -n 's/^GamePath *= *//p' "$cfg")
gemrbpath=$(sed -n 's/^GemRBPath *= *//p' "$cfg")
pluginspath=$(sed -n 's/^PluginsPath *= *//p' "$cfg")
"$smoke" -s GameType=demo -s "GamePath=$gamepath" -s "GemRBPath=$gemrbpath" -s "PluginsPath=$pluginspath" \
	-s CachePath="$work/cache-server" -s "ValhallaLoadSave=$save" --play 160 --seats 1 \
	--dump-views "$work/views.gvd" > "$work/server.log" 2>&1 || { echo "the server failed"; tail -5 "$work/server.log"; exit 1; }
cp "$manifest" "$work/rom/manifest.toml"
# the client's settings: the tester's (game, paths, plugins) with the GUI, joining the save
grep -v '^UseAsLibrary' "$cfg" > "$work/rom/client/gemrb.cfg"
printf 'CachePath = %s\nSavePath = %s\nValhallaTickHz = 15\nValhallaLoadSave = %s\n' "$work/cache-client" "$work/saves" "$save" >> "$work/rom/client/gemrb.cfg"

fail=0
run() {
	name=$1
	shift
	# shellcheck disable=SC2086 # hostflags: none or one word
	if ! "$host" --rom "$work/rom" --views "$work/views.gvd" $hostflags "$@" > "$work/$name.log" 2> "$work/$name.err"; then
		echo "$name: the host failed"
		grep -v '^\[rom\] \[' "$work/$name.err" | tail -5
		cat "$work/$name.log"
		fail=1
	fi
}
expect() {
	name=$1 line=$2
	if ! grep -qx "$line" "$work/$name.log"; then
		echo "$name: expected '$line'"
		cat "$work/$name.log"
		fail=1
	fi
}

# the screen for each display (the demo's smallest is 800x600, its gemrb.ini's default; max_size
# 1920x1080), the aspect kept when it grows or shrinks
for spec in 640x480:800x600 800x600:800x600 1280x720:1280x720 1920x1080:1920x1080 2560x1440:1920x1080 500x400:800x640; do
	display=${spec%%:*} screen=${spec#*:}
	run "size-$display" --display "$display" --updates 40 --report-windows
	presented=$screen
	[ "$mode" = gfx2d ] && presented=$display
	grep -q "^display $display screen $screen presented $presented " "$work/size-$display.log" || {
		echo "size-$display: the screen is not $screen"
		fail=1
	}
	if ! grep -q '^window ' "$work/size-$display.log"; then
		echo "size-$display: no window open"
		fail=1
	fi
	if grep -q ' OUTSIDE$' "$work/size-$display.log"; then
		echo "size-$display: a window is outside the screen"
		grep ' OUTSIDE$' "$work/size-$display.log"
		fail=1
	fi
done

# a display change after the GUI opened its windows: the screen stays, the host scales it
run resize --display 1280x720 --resize-at 60:1024x768 --updates 40
presented=1280x720
[ "$mode" = gfx2d ] && presented=1024x768
grep -q "^display 1024x768 screen 1280x720 presented $presented " "$work/resize.log" || {
	echo "resize: the screen changed with windows open"
	cat "$work/resize.log"
	fail=1
}

# pointers: the safe area (640x480) is scaled by 1.5 and centred on 1280x720 (160 px each side)
run pointer --display 1280x720 --updates 30 --pointer 25:320,240
expect pointer "mouse 640 360"
run pointer-corner --display 1280x720 --updates 30 --pointer 25:0,0
expect pointer-corner "mouse 160 0"
run pointer-letterbox --display 1024x768 --updates 30 --pointer 25:639,479
expect pointer-letterbox "mouse 1022 766"

# edge scrolling: the demo's end screen dismissed (its Done button), then the pointer at the left
# edge from update 30; how far the view moved in the 6 updates (0.4 s) from 32 to 38
for rpu in 1 2 8; do
	run "scroll-$rpu" --display 800x600 --updates 45 --renders-per-update "$rpu" \
		--pointer 20:192,420 --pointer 22:192,420,1 --pointer 24:192,420 --pointer 30:0,160 --viewport-at 32 --viewport-at 38
done
moved() {
	a=$(grep '^viewport 32 ' "$work/$1.log" | cut -d' ' -f3)
	b=$(grep '^viewport 38 ' "$work/$1.log" | cut -d' ' -f3)
	echo $((${a:-0} - ${b:-0}))
}
base=$(moved scroll-1)
echo "edge scrolling over 0.4 s: $base px at 1 render per update, $(moved scroll-2) at 2, $(moved scroll-8) at 8"
if [ "$base" -le 0 ]; then
	echo "scroll: nothing scrolled"
	fail=1
fi
for rpu in 2 8; do
	diff=$(($(moved "scroll-$rpu") - base))
	[ "$diff" -lt 0 ] && diff=$((-diff))
	if [ "$diff" -gt 2 ]; then
		echo "scroll: the distance depends on the frame rate ($rpu renders per update)"
		fail=1
	fi
done

# the party's sheets: the inventory window opened on the details the client imported
run party --display 800x600 --updates 40 --report-party --python 30:"import GUIINV; GUIINV.OpenInventoryWindow ()" --report-windows
if grep -q 'Invalid item equipped' "$work/party.err"; then
	echo "party: a mirror equips an item it does not have"
	grep 'Invalid item equipped' "$work/party.err" | head -3
	fail=1
fi
for slot in 0 1; do
	grep -q "^pc $slot id " "$work/party.log" || {
		echo "party: no sheet for party member $slot"
		cat "$work/party.log"
		fail=1
	}
done
# the demo's protagonists carry a ruby (their CHRs' inventory, from the details)
if [ "$(grep -c '^   items .*:RUBY' "$work/party.log")" -ne 2 ]; then
	echo "party: the inventories did not come with the details"
	cat "$work/party.log"
	fail=1
fi
grep -q '^window GUIINV ' "$work/party.log" || {
	echo "party: the inventory window did not open"
	fail=1
}

# the drawing path the client picks: gfx2d where it draws on a GPU (the reference renderer reports
# one with --gfx2d), the module's own blitters where it draws on the CPU (ValhallaGfx2d = auto)
if [ "$mode" = gfx2d ]; then
	grep -q "frames drawn by the host's 2D service (gfx2d, GPU, wall masks)" "$work/party.err" || {
		echo "gfx2d: the client did not draw through the host's 2D service, with its wall masks"
		fail=1
	}
	hostflags=--gfx2d-cpu
	run cpu --display 800x600 --updates 20
	grep -q 'frames composed in the module (fb_present)' "$work/cpu.err" || {
		echo "gfx2d: on a CPU renderer the client did not keep fb_present"
		fail=1
	}
fi

[ "$fail" = 0 ] && echo "display check: screens, pointers, windows and scrolling as the display asks"
exit "$fail"
