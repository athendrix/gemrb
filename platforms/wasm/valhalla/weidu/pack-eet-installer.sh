#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Makes EET's installer rune (fork/VALHALLA.md, "WeiDU in the sandbox"; Valhalla docs/SPEC.md §31):
#
#   pack-eet-installer.sh EET.wasm CONVERTER.rune RELEASES.toml OUT.rune
#
#   EET.wasm        build-weidu.sh's second module
#   CONVERTER.rune  the BG2:EE converter rune (pack-converter.sh) whose engine the game gets, with its source rune
#                   beside it
#   RELEASES.toml   the known releases (baldurs-gate-5e, tools/Bg5e.Generator/Store/releases.toml)
#
# A player then runs, on a folder with BG:EE + Siege of Dragonspear, BG2:EE, and the archives of EET 15.0 and DLC Merger 2.1:
#
#   valhalla install OUT.rune FOLDER -o eet.rune
#
# The rune holds nothing of the games, and its source inside it (src/; SPEC §31.12).
#
# Environment: VALHALLA (default valhalla on PATH), and
#   MODS  a folder holding eet/EET, eet/EET_end and dlcmerger/DlcMerger: the installer then brings the two mods and does not
#         ask for them. EET's art has no licence that allows passing it on: only for a rune that stays with you.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ENGINE="$(cd "$HERE/../../../.." && pwd)"
# shellcheck source=platforms/wasm/valhalla/weidu/sources.sh
. "$HERE/sources.sh"
usage="usage: pack-eet-installer.sh EET.wasm CONVERTER.rune RELEASES.toml OUT.rune"
MODULE="${1:?$usage}"
CONVERTER="${2:?$usage}"
RELEASES="${3:?$usage}"
OUT="${4:?$usage}"
VALHALLA="${VALHALLA:-valhalla}"
MODS="${MODS:-}"
command -v "$VALHALLA" > /dev/null || { echo "no valhalla CLI (set VALHALLA)" >&2; exit 1; }
[ -f "${CONVERTER%.rune}.source.rune" ] || { echo "no source rune beside $CONVERTER" >&2; exit 1; }
case "$OUT" in *.rune) ;; *) echo "$usage (OUT ends in .rune)" >&2; exit 1 ;; esac
git -C "$ENGINE" diff --quiet HEAD -- || { echo "$ENGINE has uncommitted changes: commit them first" >&2; exit 1; }

STAGE="${OUT%.rune}.stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/rune/LICENSES"
trap 'rm -rf "$STAGE"' EXIT
python3 -I "$HERE/take-engine.py" "$CONVERTER" "$STAGE/rune/engine"
if [ -n "$MODS" ]; then
	# the files eet-mods.txt lists, and no other versions of them
	while read -r digest _ path; do
		[ "$(sha256sum < "$MODS/$path")" = "$digest  -" ] || { echo "$MODS/$path is not the file eet-mods.txt lists" >&2; exit 1; }
		mkdir -p "$STAGE/rune/mods/$(dirname "$path")"
		cp "$MODS/$path" "$STAGE/rune/mods/$path"
	done < <(grep -v '^#' "$HERE/eet-mods.txt")
	find "$STAGE/rune/mods" -type f -exec chmod 644 {} +
fi
python3 -I "$HERE/eet-needs.py" "$RELEASES" "$([ -n "$MODS" ] && echo - || echo "$HERE/eet-mods.txt")" "$STAGE/rune"
cat "$HERE/eet-manifest.toml" "$STAGE/rune/needs.toml" > "$STAGE/rune/manifest.toml"
rm "$STAGE/rune/needs.toml"
cp "$MODULE" "$STAGE/rune/install.wasm"
cp "$HERE/THIRD-PARTY.txt" "$STAGE/rune/"

echo "its source and licences"
S="$STAGE/rune/src"
"$VALHALLA" rune source "$CONVERTER" -o "$STAGE/engine-source" > /dev/null
mkdir -p "$S/installer/third-party"
mv "$STAGE/engine-source" "$S/engine"
git -C "$ENGINE" archive --format=tar HEAD -- platforms/wasm/valhalla LICENSES COPYING | tar -x -C "$S/installer"
for name in weidu ocaml elkhound; do archiveSource "$name" "$S/installer/third-party"; done
cp "$RELEASES" "$S/installer/releases.toml"
cat > "$S/SOURCE.txt" << EOF2
EET's installer for Valhalla: its source

engine/     the engine it puts into the game: the source of the BG2:EE converter rune it was taken from
installer/  install.wasm and the rune: platforms/wasm/valhalla of GemRB's 5e fork at $(git -C "$ENGINE" rev-parse HEAD)
            (weidu/build-weidu.sh, weidu/pack-eet-installer.sh), releases.toml, and in third-party/ WeiDU 251, OCaml 4.14.2
            and the elkhound parser generator, at the commits weidu/sources.sh pins
EOF2
# rune build --license-file reads only the first 256 KiB of a manifest, and this one is larger: the texts go to where it
# would put them
L="$STAGE/rune/LICENSES"
cp "$ENGINE/LICENSES/GPL-2.0-or-later.txt" "$HERE/../LICENSES/"*.txt "$HERE/LICENSES/LGPL-2.1-or-later.txt" "$L/"
rm -f "$L/"*-Demo.txt
tar -xzO -f "$S"/installer/third-party/weidu-*.tar.gz weidu/COPYING > "$L/GPL-2.0-only.txt"
tar -xzO -f "$S"/installer/third-party/ocaml-*.tar.gz ocaml/LICENSE > "$L/LGPL-2.1-only.txt"
{ printf '\n--- elkhound (WeiDU) ---\n\n'; tar -xzO -f "$S"/installer/third-party/elkhound-*.tar.gz elkhound/license.txt; } >> "$L/BSD-3-Clause.txt"
python3 -I - "$STAGE/rune" << 'EOF2'
import pathlib, re, sys, tomllib
rune = pathlib.Path(sys.argv[1])
named = {part.split(" WITH ")[0] for part in re.split(r" (?:AND|OR) ", tomllib.loads((rune / "manifest.toml").read_text())["rom"]["license"])}
texts = {text.name.removesuffix(".txt") for text in (rune / "LICENSES").iterdir()}
if named != texts:
    sys.exit(f"the licences the manifest names and their texts differ: {sorted(named ^ texts)}")
EOF2
rm -f "$OUT"
"$VALHALLA" rune build "$STAGE/rune" -o "$OUT"
ls -l "$OUT"
