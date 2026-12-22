#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Describes a mod folder's changed copies of the game's own files by what changed (derived.c).

    python3 -I make-derived.py MOD_FOLDER SUBFOLDER EXPORT OUT.txt

MOD_FOLDER   the mod (its folder name is where it goes in the game folder)
SUBFOLDER    the folder in it whose files are such copies; it is deleted once every file is described
EXPORT       the game's resources by type, as `Bg5e.Generator export` writes them (EXPORT/itm/NAME.itm)

Each file gets the resource it shares most with. OUT.txt then holds none of the game's data but short runs that differ.
Fails if a file shares less than half of its bytes with every resource of the game: it is no copy, leave it in the mod.
"""

import difflib
import shutil
import sys
import zlib
from collections import Counter, defaultdict
from pathlib import Path

SHINGLE = 12
MIN_COPY = 6  # a shorter match is written out: a copy line would be longer


def shingles(data):
    found = {data[i : i + SHINGLE] for i in range(len(data) - SHINGLE + 1)}
    return {s for s in found if s.strip(b"\0\xff ")}


def operations(source, data):
    """(offset, length) copies and bytes; first the header and the parts that stand still, then the moved ones."""
    matcher = difflib.SequenceMatcher(None, source, data, autojunk=False)
    at = 0
    for match in matcher.get_matching_blocks():
        if match.size < MIN_COPY and match.size:
            continue
        if match.b > at:
            yield data[at : match.b]
        if match.size:
            yield (match.a, match.size)
        at = match.b + match.size


def main():
    if len(sys.argv) != 5:
        sys.exit(__doc__)
    mod, sub, export, out = Path(sys.argv[1]), sys.argv[2], Path(sys.argv[3]), Path(sys.argv[4])
    files = sorted(p for p in (mod / sub).iterdir())
    kinds = {p.suffix.lower()[1:] for p in files}
    if not files or not kinds <= {"itm", "spl", "cre", "2da"}:
        sys.exit(f"{mod / sub}: expected ITM, SPL, CRE or 2DA files, found {sorted(kinds)}")
    index, sources = defaultdict(list), {}
    for kind in sorted(kinds):
        for p in sorted((export / kind).iterdir()):
            sources[p.name] = p.read_bytes()
            for s in shingles(sources[p.name]):
                index[s].append(p.name)
    lines, copied, written = [], 0, 0
    for p in files:
        data = p.read_bytes()
        votes = Counter()
        for s in shingles(data):
            for name in index.get(s, ()):
                votes[name] += 1
        best = None
        for name, _ in sorted(votes.items(), key=lambda v: (-v[1], v[0]))[:4]:
            if Path(name).suffix.lower() != p.suffix.lower():
                continue
            ops = list(operations(sources[name], data))
            own = sum(len(o) for o in ops if isinstance(o, bytes))
            if best is None or own < best[0]:
                best = (own, name, ops)
        if best is None or best[0] * 2 > len(data):
            sys.exit(f"{p}: shares too little with any of the game's files to be described by it")
        own, name, ops = best
        source = sources[name]
        made = b"".join(o if isinstance(o, bytes) else source[o[0] : o[0] + o[1]] for o in ops)
        assert made == data, p
        lines.append(
            f"file {mod.name}/{sub}/{p.name} {len(data)} {zlib.crc32(data):08x} "
            f"{name} {len(source)} {zlib.crc32(source):08x}"
        )
        for o in ops:
            if isinstance(o, bytes):
                for i in range(0, len(o), 1024):
                    lines.append(f"data {o[i:i + 1024].hex()}")
            else:
                lines.append(f"copy {o[0]} {o[1]}")
        copied += len(data) - own
        written += own
    out.write_text("\n".join(lines) + "\n")
    shutil.rmtree(mod / sub)
    print(f"{len(files)} files made from the game's: {copied} bytes copied from it, {written} bytes in {out.name}")


main()
