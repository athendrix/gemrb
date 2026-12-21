#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Makes the source tree of GemRB's engine and converter runes (fork/VALHALLA.md, "Licence and
# source"; Valhalla docs/SPEC.md §31.12): `valhalla rune build --source` turns it into the source
# rune that travels with them.
#
#   make-engine-source.sh OUT_DIR
#
# OUT_DIR gets
#   gemrb/        this repository at the commit the modules were built from (git archive of HEAD;
#                 with uncommitted changes to tracked files, of a commit holding them, `git stash
#                 create`, which SOURCE.txt names; untracked files are left out and listed)
#   third-party/  the source tarballs of the libraries linked into the modules (platforms/wasm/
#                 README.md, "Toolchain"), checked against their pinned SHA-256
#   SOURCE.txt    what the tree is and how the modules are built from it
# Building the modules from it is platforms/wasm/README.md; the wasi-sdk toolchain (34.0) is not
# included: its libraries are under permissive licences (LICENSES/
# LicenseRef-Redistributable-GemRB-Bundled.txt) and it is available from its project.
#
# Environment: TARBALLS (the folder with the tarballs; default ~/tools/dl).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$(cd "$HERE/../../.." && pwd)"
OUT="${1:?usage: make-engine-source.sh OUT_DIR}"
TARBALLS="${TARBALLS:-$HOME/tools/dl}"

rm -rf "$OUT"
mkdir -p "$OUT/gemrb" "$OUT/third-party"
head="$(git -C "$SRC" rev-parse HEAD)"
commit="$(git -C "$SRC" stash create)"
note="the commit $head"
if [ -n "$commit" ]; then
	note="the commit $head with uncommitted changes (their commit: $commit)"
else
	commit="$head"
fi
git -C "$SRC" archive --format=tar "$commit" | tar -x -C "$OUT/gemrb"
untracked="$(git -C "$SRC" ls-files --others --exclude-standard)"

# the pinned tarballs of the README's table: | name | version, `file` | `sha256` |
grep -E '^\| [^|]+\(client\)|^\| zlib ' "$SRC/platforms/wasm/README.md" |
	sed -E 's/^[^`]*`([^`]+)`[^`]*`([0-9a-f]{64})`.*$/\2  \1/' > "$OUT/third-party/SHA256SUMS"
[ "$(wc -l < "$OUT/third-party/SHA256SUMS")" -eq 6 ] || { echo "expected 6 pinned tarballs in platforms/wasm/README.md" >&2; exit 1; }
while read -r _ file; do
	cp "$TARBALLS/$file" "$OUT/third-party/"
done < "$OUT/third-party/SHA256SUMS"
(cd "$OUT/third-party" && sha256sum --quiet -c SHA256SUMS)

{
	echo "GemRB (5e co-op fork) for Valhalla: the source of the engine and converter runes"
	echo
	echo "gemrb/        the GemRB repository at $note"
	echo "third-party/  the libraries linked into the modules, as released (SHA256SUMS)"
	echo
	echo "Licences: GemRB is GPL-2.0-or-later (gemrb/LICENSES, gemrb/REUSE.toml); the libraries"
	echo "linked in are listed, with their licences, in"
	echo "gemrb/platforms/wasm/valhalla/LICENSES/LicenseRef-Redistributable-GemRB-Bundled.txt."
	echo "Building: gemrb/platforms/wasm/README.md (wasi-sdk 34.0, then build.sh, build-cpython.sh,"
	echo "build-client-libs.sh, build-client.sh and valhalla/pack-engine.sh)."
	if [ -n "$untracked" ]; then
		echo
		echo "Untracked files in the working tree, not included:"
		echo "$untracked" | sed 's/^/  /'
	fi
} > "$OUT/SOURCE.txt"
du -sh "$OUT"
