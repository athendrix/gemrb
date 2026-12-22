#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""Takes the engine out of a converter rune (pack-converter.sh), so that EET's installer makes games with the same one.

    python3 -I take-engine.py CONVERTER.rune OUT_DIR

Writes the rune's engine/ folder to OUT_DIR (which must not exist). Every file is checked against its hash in the
rune's index (Valhalla docs/SPEC.md §3.2 to §3.4); compressed entries, which `valhalla rune build` does not make of these
files, are refused."""
import hashlib
import os
import struct
import sys

CHUNK = 65536
MAX_ENTRIES, MAX_INDEX, MAX_FILE = 100_000, 64 << 20, 1 << 30


def fail(text):
    sys.exit(f"take-engine: {text}")


def content(data, compression, raw, digest):
    """The file's bytes, checked: stored whole, or in chunks under a Merkle root."""
    if compression == 0:
        if len(data) != raw or hashlib.sha256(data).digest() != digest:
            fail("a file does not match its hash")
        return data
    if compression != 2:
        fail("a compressed file")
    count = (raw + CHUNK - 1) // CHUNK
    head = 40 * count
    if len(data) != head + raw:
        fail("a compressed chunk")
    level = []
    for i in range(count):
        chunk = data[head + i * CHUNK : head + min((i + 1) * CHUNK, raw)]
        end = struct.unpack_from("<Q", data, 8 * i)[0]
        leaf = hashlib.sha256(b"\0" + chunk).digest()
        if end != min((i + 1) * CHUNK, raw) or leaf != data[8 * count + 32 * i : 8 * count + 32 * i + 32]:
            fail("a chunk does not match its hash")
        level.append(leaf)
    while len(level) > 1:
        level = [
            hashlib.sha256(b"\1" + level[i] + level[i + 1]).digest() if i + 1 < len(level) else level[i]
            for i in range(0, len(level), 2)
        ]
    if level[0] != digest:
        fail("a file does not match its hash")
    return data[head:]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    rune, out = sys.argv[1:]
    os.mkdir(out)
    taken = 0
    with open(rune, "rb") as f:
        head = f.read(64)
        if len(head) != 64 or head[:8] != b"VHALL\0\r\n":
            fail(f"{rune} is not a rune")
        entries, indexSize = struct.unpack_from("<IQ", head, 12)
        if entries > MAX_ENTRIES or indexSize > MAX_INDEX:
            fail("too large an index")
        index = f.read(indexSize)
        if hashlib.sha256(head[:24] + index).digest() != head[24:56]:
            fail("the index does not match its hash")
        at = 0
        for _ in range(entries):
            size = struct.unpack_from("<H", index, at)[0]
            name = index[at + 2 : at + 2 + size].decode("utf-8")
            at += 2 + size
            compression, offset, stored, raw = struct.unpack_from("<BQQQ", index, at)
            digest = index[at + 25 : at + 57]
            at += 57
            if not name.startswith("engine/"):
                continue
            parts = name.split("/")[1:]
            if any(p in ("", ".", "..") or "\\" in p or ":" in p for p in parts) or max(raw, stored) > MAX_FILE:
                fail(f"a bad entry: {name}")
            f.seek(offset)
            target = os.path.join(out, *parts)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            with open(target, "xb") as t:
                t.write(content(f.read(stored), compression, raw, digest))
            taken += 1
    if not taken:
        fail(f"{rune} holds no engine/ folder")
    print(f"{taken} files of the engine")


main()
