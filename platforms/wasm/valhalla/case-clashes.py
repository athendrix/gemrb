#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Lists the names in a folder that differ only in letter case (or Unicode normalisation), which a
Valhalla rune cannot hold (SPEC §23.5: `valhalla rune build`, `bind` and `convert` refuse them).

    case-clashes.py FOLDER

Exit status 1 if there are any. GemRB looks names up case-insensitively, so of each pair only one
was ever used: keep the newer one (the one a mod installed) and delete the other.
"""

import os
import sys
import unicodedata


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = sys.argv[1]
    seen = {}
    clashes = []
    for folder, dirs, files in os.walk(root):
        dirs.sort()
        for name in sorted(dirs + files):
            path = os.path.relpath(os.path.join(folder, name), root)
            key = unicodedata.normalize("NFC", path).casefold()
            if key in seen:
                clashes.append((seen[key], path))
            else:
                seen[key] = path
    if clashes:
        print("these names differ only in letter case; keep one of each pair (the newer, the one a mod installed):", file=sys.stderr)
        for a, b in clashes[:50]:
            print(f"  {a}\n  {b}", file=sys.stderr)
        if len(clashes) > 50:
            print(f"  ... and {len(clashes) - 50} more pairs", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
