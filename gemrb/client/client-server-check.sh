#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The cross-process check of the presentation split (fork/CLIENT.md, M3):
#  1. a lockstep gemrb-server and a headless gemrb-client (no video, the demo's GUI scripts):
#     the client walks, attacks and pauses through the GUI's own functions and compares its
#     mirror with every view; the server records the command lists and its state hashes;
#  2. the recorded lists fed straight to a server (no network, no client) must give the same
#     state hashes tick for tick.
# usage: client-server-check.sh SERVER CLIENT TESTER_CFG WORKDIR TICKS
set -eu
server=$1 client=$2 cfg=$3 work=$4 ticks=$5
rm -rf "$work"
mkdir -p "$work"

# the client is the game as players run it, without a window: the GUI scripts start a new game
grep -v '^UseAsLibrary' "$cfg" > "$work/client.cfg"
printf 'VideoDriver = none\nSkipIntroVideos = 1\nCachePath = %s/cache-client\nCapFPS = 0\n' "$work" >> "$work/client.cfg"

"$server" -c "$cfg" -s CachePath="$work/cache-server" --combat --lockstep --seats 1 --ticks "$ticks" \
	--port 0 --port-file "$work/port" --record "$work/commands" --hashes "$work/hashes-client" &
pid=$!
trap 'kill $pid 2>/dev/null || true' EXIT
i=0
while [ ! -s "$work/port" ]; do
	i=$((i + 1))
	if [ $i -gt 600 ]; then echo "the server did not start"; exit 1; fi
	sleep 0.1
done
port=$(cat "$work/port")

"$client" --connect "127.0.0.1:$port" --seat 0 --check --script combat --ticks "$ticks" -c "$work/client.cfg"
wait $pid
trap - EXIT

"$server" -c "$cfg" -s CachePath="$work/cache-replay" --combat --seats 1 --ticks "$ticks" \
	--replay "$work/commands" --hashes "$work/hashes-direct"

if [ "$(wc -l < "$work/hashes-client")" -ne "$ticks" ]; then
	echo "the served run has $(wc -l < "$work/hashes-client") ticks, not $ticks"
	exit 1
fi
if ! cmp -s "$work/hashes-client" "$work/hashes-direct"; then
	echo "the state hashes differ between the client's run and the direct feed:"
	diff "$work/hashes-client" "$work/hashes-direct" | head -20
	exit 1
fi
if [ ! -s "$work/commands" ]; then
	echo "the client sent no commands"
	exit 1
fi
echo "client-server check: $ticks ticks, $(wc -l < "$work/commands") command lists, identical state hashes"
