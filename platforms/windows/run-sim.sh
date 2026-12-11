#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Runs the cross-compiled gemrb-sim.exe under wine against the demo game.
#
#   run-sim.sh GEMRB_SIM_EXE [gemrb-sim arguments...]
#
# WINE: the wine loader (default: wine64 or wine from PATH). WINEPREFIX: the wine prefix (default
# ~/.wine-gemrb-sim, created on first use). CACHE: the writable cache directory (default: a fresh
# temporary one).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../.." && pwd)"
EXE="${1:?usage: run-sim.sh GEMRB_SIM_EXE [args...]}"
shift
WINE="${WINE:-$(command -v wine64 || command -v /usr/lib/wine/wine64 || command -v wine)}"
WINEPREFIX="${WINEPREFIX:-$HOME/.wine-gemrb-sim}"
CACHE="${CACHE:-$(mktemp -d)}"
mkdir -p "$CACHE"

# wine maps the host's / to drive Z:, so the guest sees Windows paths (backslashes, as GemRB
# uses on Windows)
winpath() { echo "Z:$(cd "$1" && pwd)" | tr / '\\'; }

# A minimal environment: Ubuntu's wine 9.0 aborts at start-up ("free(): invalid pointer") with
# some environments (many or large variables, as in CI and agent shells).
exec env -i PATH=/usr/bin:/bin HOME="$HOME" WINEPREFIX="$WINEPREFIX" WINEDEBUG=-all \
	"$WINE" "$EXE" \
	-s GameType=demo -s "GamePath=$(winpath "$SRC/demo")" -s "GemRBPath=$(winpath "$SRC/gemrb")" \
	-s "CachePath=$(winpath "$CACHE")" -s "SavePath=$(winpath "$CACHE")" \
	"$@"
