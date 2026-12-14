#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Turns GemRB's demo game into a synthetic "large install": its override files packed into the
three BIF formats behind a new chitin.key, as a real Infinity Engine install keeps them.

    make-bif-install.py DEMO_DIR OUT_DIR [--filler-mib N] [--bg2ee [--no-bg2-resources] [--evil-key]]

OUT_DIR is made afresh:

  chitin.key           the demo's KEY entries, with every packed resource pointing into a BIF
  data/BIG.BIF         BIFF V1, plain, larger than Valhalla's 4 MiB chunking threshold: a filler
                       of N MiB (default 6) of random bytes sits between the resources, so they
                       lie on both sides of it (the key names it data\\big.bif: the case differs)
  data/blocks.cbf      BIFC V1.0: 8 KiB blocks compressed one by one (the key names it
                       data\\blocks.bif, as originals do for .cbf files)
  data/zlib.bif        BIF V1.0: one zlib stream with 3 MiB of compressible filler in it, so the
                       reader needs its checkpoints to reach the resources behind it
  override/            what was not packed (PNG, TTF, OGG, names longer than 8 characters, TIS)
  everything else      copied from DEMO_DIR

The golden scenarios give the same state hashes on this install as on the demo when every
resource is read back correctly from the archives.

--bg2ee shapes it like a Baldur's Gate II: Enhanced Edition install, for the converter
(valhalla/converter, run-converter-test.sh): what the converter checks and what it must leave out

  lang/en_US/dialog.tlk   the demo's dialog.tlk (none next to chitin.key: the EE layout), with a
                          lang/en_US/movies/ it leaves out
  lang/de_DE/dialog.tlk   a second language (the converter takes en_US)
  engine.lua              engine_name = "Baldur's Gate II - Enhanced Edition"
  chitin.key              also names AR0602.ARE and BALDUR25.BCS (BIF-less, as the demo's own
                          entries: never read), BG2's markers; --no-bg2-resources leaves them out
  Movies/, Manuals/, Baldur.exe, baldur.ini, lang/de_DE/   what GemRB does not read

--evil-key names the first archive ..\\data\\big.bif in chitin.key (a path out of the game folder,
which the converter refuses).
"""

import os
import random
import shutil
import struct
import sys
import zlib

# extension -> KEY type (gemrb/includes/SClassID.h)
TYPES = {
    "2da": 0x3F4, "are": 0x3F2, "bam": 0x3E8, "bcs": 0x3EF, "bmp": 0x001, "chu": 0x3EA,
    "cre": 0x3F1, "dlg": 0x3F3, "gam": 0x3F5, "ids": 0x3F0, "ini": 0x802, "itm": 0x3ED,
    "mos": 0x3EC, "pvrz": 0x404, "wed": 0x3E9, "wmp": 0x3F7, "spl": 0x3EE, "sto": 0x3F6,
    "eff": 0x3F8, "vvc": 0x3FB, "pro": 0x3FD,
}
FILLER_TYPE = 0x3F4  # a 2DA nobody asks for
NO_BIF = 0xFFF << 20  # the demo's own BIFF-less entries: a BIF index past the list, as before


def biff(entries):
    """entries: [(locator, type, bytes)] -> a BIFF V1 archive (table first, then the data)."""
    count = len(entries)
    table_at = 20
    data_at = table_at + 16 * count
    table = b""
    data = b""
    for locator, rtype, payload in entries:
        table += struct.pack("<IIIHH", locator, data_at + len(data), len(payload), rtype, 0)
        data += payload
        data += b"\0" * (-len(data) % 4)
    return b"BIFFV1  " + struct.pack("<III", count, 0, table_at) + table + data


def bifc(plain, block=8192):
    out = [b"BIFCV1.0", struct.pack("<I", len(plain))]
    for at in range(0, len(plain), block):
        chunk = plain[at:at + block]
        packed = zlib.compress(chunk, 9)
        out.append(struct.pack("<II", len(chunk), len(packed)))
        out.append(packed)
    return b"".join(out)


def bif_zlib(plain, name):
    packed = zlib.compress(plain, 6)
    raw_name = name.encode() + b"\0"
    return b"BIF V1.0" + struct.pack("<I", len(raw_name)) + raw_name + struct.pack("<II", len(plain), len(packed)) + packed


def key(bifs, resources):
    """bifs: [(name, length)], resources: [(resref, type, locator)] -> KEY V1."""
    bif_at = 24
    names_at = bif_at + 12 * len(bifs)
    names = b""
    bif_table = b""
    for name, length in bifs:
        raw = name.encode() + b"\0"
        bif_table += struct.pack("<IIHH", length, names_at + len(names), len(raw), 1)
        names += raw
    res_at = names_at + len(names)
    res_table = b""
    for resref, rtype, locator in resources:
        res_table += struct.pack("<8sHI", resref.encode(), rtype, locator)
    return b"KEY V1  " + struct.pack("<IIII", len(bifs), len(resources), bif_at, res_at) + bif_table + names + res_table


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def bg2ee_layout(out):
    """The Enhanced Edition's folders around the packed demo (see --bg2ee)."""
    lang = os.path.join(out, "lang", "en_US")
    os.makedirs(lang)
    shutil.move(os.path.join(out, "dialog.tlk"), os.path.join(lang, "dialog.tlk"))
    write(os.path.join(lang, "movies", "intro.wbm"), b"\x1aE\xdf\xa3 not a movie")
    german = os.path.join(out, "lang", "de_DE")
    os.makedirs(german)
    shutil.copy(os.path.join(lang, "dialog.tlk"), os.path.join(german, "dialog.tlk"))
    write(os.path.join(out, "engine.lua"), b'engine_name = "Baldur\'s Gate II - Enhanced Edition"\nengine_mode = 1\n')
    write(os.path.join(out, "Movies", "logo.wbm"), b"\x1aE\xdf\xa3 not a movie either")
    write(os.path.join(out, "Manuals", "manual.pdf"), b"%PDF-1.4 not a manual")
    write(os.path.join(out, "Baldur.exe"), b"MZ not a program")
    write(os.path.join(out, "baldur.ini"), b"[Program Options]\nVolume Music=40\n")


def main():
    args = sys.argv[1:]
    filler_mib = 6
    if "--filler-mib" in args:
        i = args.index("--filler-mib")
        filler_mib = int(args[i + 1])
        del args[i:i + 2]
    flags = {f: f in args for f in ("--bg2ee", "--no-bg2-resources", "--evil-key")}
    args = [a for a in args if a not in flags]
    if len(args) != 2:
        sys.exit(__doc__)
    demo, out = args
    if os.path.exists(out):
        shutil.rmtree(out)
    shutil.copytree(demo, out, ignore=shutil.ignore_patterns("GemRB.log", "gemrb_console.txt", "gemrb_path.txt", "tester.cfg"))

    override = os.path.join(out, "override")
    packable = []
    for name in sorted(os.listdir(override)):
        stem, _, ext = name.rpartition(".")
        if ext.lower() in TYPES and 0 < len(stem) <= 8:
            packable.append((name, stem.upper(), TYPES[ext.lower()]))

    # deterministic: the same demo gives the same install
    rng = random.Random(0x5EED)
    groups = [[], [], []]
    for i, item in enumerate(packable):
        groups[i % 3].append(item)

    key_entries = []
    archives = []
    for b, group in enumerate(groups):
        entries = []
        for i, (name, resref, rtype) in enumerate(group):
            with open(os.path.join(override, name), "rb") as f:
                payload = f.read()
            locator = (b << 20) | i
            entries.append((locator, rtype, payload))
            key_entries.append((resref, rtype, locator))
            os.remove(os.path.join(override, name))
            if i == len(group) // 2:
                # the filler in the middle: half the resources behind it
                if b == 0:
                    filler = rng.randbytes(filler_mib << 20)
                elif b == 2:
                    filler = bytes(rng.choice(b"abcdefgh \n") for _ in range(3 << 20))
                else:
                    filler = None
                if filler is not None:
                    j = len(entries)
                    entries.append(((b << 20) | (0x3000 + j), FILLER_TYPE, filler))
                    key_entries.append(("ZZFILL%d" % b, FILLER_TYPE, (b << 20) | (0x3000 + j)))
        archives.append(biff(entries))

    os.makedirs(os.path.join(out, "data"), exist_ok=True)
    files = [
        ("data/BIG.BIF", "..\\data\\big.bif" if flags["--evil-key"] else "data\\big.bif", archives[0]),
        ("data/blocks.cbf", "data\\blocks.bif", bifc(archives[1])),
        ("data/zlib.bif", "data\\zlib.bif", bif_zlib(archives[2], "zlib.bif")),
    ]
    for disk, _, data in files:
        with open(os.path.join(out, disk), "wb") as f:
            f.write(data)

    # the demo's own entries (BIFF-less: served from override, or nothing) after ours
    with open(os.path.join(demo, "chitin.key"), "rb") as f:
        old = f.read()
    _, old_res, _, old_res_at = struct.unpack("<IIII", old[8:24])
    ours = {(r.upper(), t) for r, t, _ in key_entries}
    for i in range(old_res):
        raw, rtype, _ = struct.unpack("<8sHI", old[old_res_at + 14 * i:old_res_at + 14 * i + 14])
        resref = raw.rstrip(b"\0").decode("latin-1")
        if resref and (resref.upper(), rtype) not in ours:
            key_entries.append((resref, rtype, NO_BIF))
    if flags["--bg2ee"] and not flags["--no-bg2-resources"]:
        key_entries += [("AR0602", TYPES["are"], NO_BIF), ("BALDUR25", TYPES["bcs"], NO_BIF)]
    with open(os.path.join(out, "chitin.key"), "wb") as f:
        f.write(key([(k, len(d)) for _, k, d in files], key_entries))
    if flags["--bg2ee"]:
        bg2ee_layout(out)

    total = sum(len(d) for _, _, d in files)
    print("packed %d resources into 3 BIFs (%.1f MiB: %s)" % (len(packable), total / (1 << 20),
          ", ".join("%s %.1f MiB" % (disk, len(d) / (1 << 20)) for disk, _, d in files)))


if __name__ == "__main__":
    main()
