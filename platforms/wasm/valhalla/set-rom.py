#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Sets the [rom] id and name of a manifest.toml (only in its [rom] table), optionally appending
another file (pack-engine.sh: game/engine.toml).

    set-rom.py MANIFEST ID NAME [APPEND]
"""

import json
import re
import sys


def main():
    if len(sys.argv) not in (4, 5):
        sys.exit(__doc__)
    path, rom_id, name = sys.argv[1:4]
    if not re.fullmatch(r"[a-z0-9.-]+", rom_id):
        sys.exit(f"bad id: {rom_id}")
    text = open(path, encoding="utf-8").read()
    head, sep, rest = text.partition("[rom]\n")
    if not sep:
        sys.exit(f"{path}: no [rom] section")
    rom, nxt, tail = rest.partition("\n[")
    rom = re.sub(r"(?m)^id = .*$", lambda _: f"id = {json.dumps(rom_id)}", rom, count=1)
    rom = re.sub(r"(?m)^name = .*$", lambda _: f"name = {json.dumps(name, ensure_ascii=False)}", rom, count=1)
    extra = open(sys.argv[4], encoding="utf-8").read() if len(sys.argv) == 5 else ""
    open(path, "w", encoding="utf-8").write(head + sep + rom + nxt + tail + extra)


if __name__ == "__main__":
    main()
