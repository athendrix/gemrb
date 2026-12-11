#!/bin/sh
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Party members in other areas (fork/CLIENT.md, M4): the second party member starts in the
# demo's other area; seat 0's views carry both areas, and the Valhalla client's engine side
# must mirror each actor on its own area's map, the whole party included, in every view.
# usage: split-party-check.sh SERVER VALHALLA_CLIENT_SMOKE TESTER_CFG WORKDIR TICKS
set -eu
server=$1 smoke=$2 cfg=$3 work=$4 ticks=$5
rm -rf "$work"
mkdir -p "$work"
: > "$work/none"
"$server" -c "$cfg" -s CachePath="$work/cache-server" --combat --split --seats 1 --ticks "$ticks" \
	--replay "$work/none" --dump-views "$work/views.gvd"
"$smoke" -c "$cfg" -s CachePath="$work/cache-smoke" --views "$work/views.gvd" --check > "$work/smoke.log" 2>&1 || {
	grep -v '^\[' "$work/smoke.log" | tail -5
	exit 1
}
grep "views" "$work/smoke.log" | grep -v '^\[' || true
if ! grep -q ', 2 party sheets imported' "$work/smoke.log"; then echo "the party's details were not imported"; exit 1; fi
if ! grep -q "the mirror matched all $ticks views, up to 2 areas in one" "$work/smoke.log"; then echo "the views did not carry both areas"; exit 1; fi
echo "split party check: $ticks views, each actor on its own area's map"
