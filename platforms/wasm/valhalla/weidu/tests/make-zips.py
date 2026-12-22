#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""The zip files installer-test.c reads: one good, the others each wrong in one way. make-zips.py OUT_DIR"""
import os
import struct
import sys
import zlib

out = sys.argv[1]


def entry(name, data, packed=False, **change):
    e = {"name": name.encode(), "method": 8 if packed else 0, "flags": 0, "crc": zlib.crc32(data), "size": len(data), "made": 20, "attr": 0}
    c = zlib.compressobj(9, zlib.DEFLATED, -15)
    e["data"] = c.compress(data) + c.flush() if packed else data
    e.update(change)
    return e


def zipFile(name, entries, cut=0, table=0, count=0, at=None):
    body, index = b"", b""
    for e in entries:
        offset = len(body) if at is None else at
        body += struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, e["flags"], e["method"], 0, 0, e["crc"], len(e["data"]), e["size"], len(e["name"]), 0)
        body += e["name"] + e["data"]
        index += struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, e["made"], 20, e["flags"], e["method"], 0, 0, e["crc"], len(e["data"]), e["size"],
                             len(e["name"]), 0, 0, 0, 0, e["attr"], offset) + e["name"]
    n = len(entries) + count
    end = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, n, n, len(index), len(body) + table, 0)
    data = body + index + end
    with open(os.path.join(out, name + ".zip"), "wb") as f:
        f.write(data[: len(data) - cut] if cut else data)


x = b"escaped"
zipFile("good", [entry("stored.txt", b"stored as it is"), entry("data/", b""), entry("data/deep/packed.txt", b"packed packed packed packed packed", True),
                 entry("mod.key", b"KEY")])
for name, path in {
    "dotdot": "../escaped.txt", "dotdot-inside": "a/../../escaped.txt", "absolute": "/escaped.txt", "drive": "C:escaped.txt", "backslash": "..\\escaped.txt",
    "double-slash": "a//b", "dot": "./a", "control": "a\nb", "long": "a" * 300, "deep": "a/" * 20 + "b", "empty-name": "",
}.items():
    zipFile(name, [entry(path, x)])
zipFile("link", [entry("a", b"/etc/passwd", made=3 << 8 | 20, attr=0o120777 << 16)])
zipFile("locked", [entry("a", x, flags=1)])
zipFile("crc", [entry("a", x, crc=1)])
zipFile("shorter", [entry("a", x, True, size=3)])
zipFile("longer", [entry("a", x, True, size=30)])
zipFile("bomb", [entry("a", b"", True, size=0xFFFFFFFF), entry("b", bytes(1 << 20), True, size=1000)])
zipFile("method", [entry("a", x, method=12)])
zipFile("truncated", [entry("a", x)], cut=5)
zipFile("no-end", [entry("a", x)], cut=22)
zipFile("table", [entry("a", x)], table=9)
zipFile("outside", [entry("a", x)], at=0x7FFFFFF0)
zipFile("count", [entry("a", x)], count=3)
