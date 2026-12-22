#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Makes the 5e layer's installer rune, with its source inside (src/, Valhalla docs/SPEC.md §31.12; fork/VALHALLA.md,
# "WeiDU in the sandbox"):
#
#   pack-5e-installer.sh WEIDU.wasm MOD_REPO EET_GAME OUT.rune
#
#   WEIDU.wasm  build-weidu.sh's module
#   MOD_REPO    the 5e mod's git repository (baldurs-gate-5e), its Generator built (GENERATOR)
#   EET_GAME    an EET install without the mod, only read: the mod's generated files are made from it, and hold
#               none of its data (natural weapons are described by their changes, make-derived.py)
#
# A player then runs, on the game made of their own files:
#
#   valhalla install OUT.rune EMPTY_FOLDER --parent eet-data.rune -o eet-5e.rune --no-input
#
# The mod is taken from MOD_REPO's HEAD; uncommitted changes to tracked files are refused, since the source in it must
# be what it was made from. The same for this repository.
#
# Environment: VALHALLA (default valhalla on PATH), GENERATOR (default MOD_REPO's Release build), COMPONENTS (WeiDU
# component numbers), and build-weidu.sh's source clones.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ENGINE="$(cd "$HERE/../../../.." && pwd)"
# shellcheck source=platforms/wasm/valhalla/weidu/sources.sh
. "$HERE/sources.sh"
usage="usage: pack-5e-installer.sh WEIDU.wasm MOD_REPO EET_GAME OUT.rune"
MODULE="${1:?$usage}"
MOD="${2:?$usage}"
GAME="${3:?$usage}"
OUT="${4:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
GENERATOR="${GENERATOR:-$MOD/tools/Bg5e.Generator/bin/Release/net10.0/Bg5e.Generator}"
COMPONENTS="${COMPONENTS:-5 0 10 20 30 40 50 60 70 80 90 100 95 110 120 130}"
functions="EET/other/EET_functions.tph"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -x "$GENERATOR" ] || { echo "no $GENERATOR: dotnet build -c Release $MOD/tools" >&2; exit 1; }
[ -f "$GAME/$functions" ] || { echo "$GAME is not an EET install (no $functions)" >&2; exit 1; }
[[ "$COMPONENTS" =~ ^[0-9]+(\ [0-9]+)*$ ]] || { echo "COMPONENTS takes numbers separated by spaces" >&2; exit 1; }
case "$OUT" in *.rune) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac
for repo in "$MOD" "$ENGINE"; do
	git -C "$repo" diff --quiet HEAD -- || { echo "$repo has uncommitted changes: commit them first" >&2; exit 1; }
done
if [ -d "$GAME/bg5e" ] || grep -qi "bg5e.tp2" "$GAME/WeiDU.log"; then
	echo "$GAME has the 5e mod installed: give an EET install without it" >&2
	exit 1
fi

STAGE="${OUT%.rune}.stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/work" "$STAGE/rune/mod" "$STAGE/licenses" "$STAGE"/rune/src/{bg5e,gemrb,third-party}
trap 'rm -rf "$STAGE"' EXIT

echo "the mod: exporting the game's files and generating it"
git -C "$MOD" archive --format=tar HEAD -- mod/bg5e | tar -x -C "$STAGE/work"
mv "$STAGE/work/mod/bg5e" "$STAGE/rune/mod/bg5e"
# `git archive` writes these with CRLF (.gitattributes), and a few strings of several lines would carry it into the
# game's dialog.tlk: the lines as they are committed
find "$STAGE/rune/mod/bg5e" -type f \( -name '*.baf' -o -name '*.d' -o -name '*.tp?' \) -exec sed -i 's/\r$//' {} +
"$GENERATOR" export --game "$GAME" --out "$STAGE/work/export" > "$STAGE/work/export.log"
rm -rf "$STAGE/rune/mod/bg5e/generated"
"$GENERATOR" --game-data "$STAGE/work/export" --out "$STAGE/rune/mod/bg5e/generated" --engine gemrb > "$STAGE/work/generate.log"
# reports for the mod's developers, with the names of the game's creatures and spells
rm -f "$STAGE/rune/mod/bg5e/generated/"*.{csv,md}
# the monsters' natural weapons are changed copies of the game's: only the changes go in
python3 -I "$HERE/make-derived.py" "$STAGE/rune/mod/bg5e" generated/monsters-itm "$STAGE/work/export" "$STAGE/rune/derived.txt"
# EET's functions for mods (GPL-3.0), which Xan's component uses; the converted game has no mod folders
mkdir -p "$STAGE/rune/mod/$(dirname "$functions")"
[ "$(sha256sum < "$GAME/$functions")" = "$EET_FUNCTIONS_SHA256  -" ] || { echo "$functions is not EET 15.0's" >&2; exit 1; }
cp "$GAME/$functions" "$STAGE/rune/mod/$functions"
find "$STAGE/rune/mod" -type d -empty -delete
find "$STAGE/rune/mod" -type f -exec chmod 644 {} +

cp "$MODULE" "$STAGE/rune/install.wasm"
cp "$HERE/manifest.toml" "$HERE/THIRD-PARTY.txt" "$STAGE/rune/"
# shellcheck disable=SC2086
printf '%s\n' ./setup-bg5e --use-lang en_US --skip-at-view --noautoupdate --no-exit-pause --force-install-list $COMPONENTS > "$STAGE/rune/weidu-args.txt"
# shellcheck disable=SC2086
printf '%s\n' $COMPONENTS > "$STAGE/rune/components.txt"
# as the store tool names the layer (Store.cs, LayerName and LayerId): saves go by the id
cat > "$STAGE/rune/layer.toml" << 'EOF'
name = "Baldur's Gate EET + 5e (GemRB co-op)"
id = "org.gemrb.eet.bg5e"
EOF

echo "its source and licences"
git -C "$MOD" archive --format=tar HEAD -- . ':(exclude)game-data' | tar -x -C "$STAGE/rune/src/bg5e"
git -C "$ENGINE" archive --format=tar HEAD -- platforms/wasm/valhalla LICENSES COPYING | tar -x -C "$STAGE/rune/src/gemrb"
for name in weidu ocaml elkhound; do archiveSource "$name" "$STAGE/rune/src/third-party"; done
cat > "$STAGE/rune/src/SOURCE.txt" << EOF
The 5e layer's installer for Valhalla: its source

bg5e/         the mod's repository at the commit $(git -C "$MOD" rev-parse HEAD), without game-data/
              (files of the games, not ours to pass on)
gemrb/        the installer: platforms/wasm/valhalla/weidu of GemRB's 5e fork at $(git -C "$ENGINE" rev-parse HEAD)
third-party/  WeiDU 251, OCaml 4.14.2 and the elkhound parser generator, at the commits sources.sh pins

install.wasm: gemrb/platforms/wasm/valhalla/weidu/build-weidu.sh. The rune: pack-5e-installer.sh there. mod/bg5e/generated
and derived.txt come from bg5e/tools/Bg5e.Generator, run on an EET install. mod/EET is EET 15.0's own source file
(https://github.com/Gibberlings3/EET, GPL-3.0).
Licences: THIRD-PARTY.txt in the installer (gemrb/platforms/wasm/valhalla/weidu/).
EOF

# the licence texts the manifest names
L="$STAGE/licenses"
cp "$ENGINE/LICENSES/"{GPL-2.0-or-later,CC-BY-4.0}.txt "$HERE/../LICENSES/"{MIT,Zlib,Apache-2.0}.txt "$HERE/LICENSES/"*.txt "$L/"
tar -xzO -f "$STAGE"/rune/src/third-party/weidu-*.tar.gz weidu/COPYING > "$L/GPL-2.0-only.txt"
tar -xzO -f "$STAGE"/rune/src/third-party/elkhound-*.tar.gz elkhound/license.txt > "$L/BSD-3-Clause.txt"
tar -xzO -f "$STAGE"/rune/src/third-party/ocaml-*.tar.gz ocaml/LICENSE > "$L/LGPL-2.1-only.txt"
licenses=()
for text in "$L"/*.txt; do licenses+=(--license-file "$text"); done
rm -f "$OUT"
"$VALHALLA" rune build "$STAGE/rune" -o "$OUT" "${licenses[@]}"
ls -l "$OUT"
