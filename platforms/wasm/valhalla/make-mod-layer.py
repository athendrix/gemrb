#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""A mod as a layer (fork/VALHALLA.md, "Mods"; Valhalla docs/SPEC.md §28.1): what a mod installer
(WeiDU) changed in a copy of the game, as a folder `valhalla rune build --parent` turns into an
upper rune on the game's runes.

    make-mod-layer.py VANILLA MODDED OUT [--base converted|converted-whole|bound] [--name NAME] [--id ID]
    valhalla rune build OUT --parent GAME_TOP.rune -o mod.rune

VANILLA is the game folder the game's runes were made from, MODDED a copy of it the mod was
installed into (natively: WeiDU cannot run inside Valhalla). OUT is made afresh:

  every file GemRB reads (chitin.key, engine.lua, the BIFs, the language folder, override, music,
  scripts, sounds, portraits) that the mod added or changed, at the path the game's runes keep it;
  a whiteout (.wh.<name>, empty) for each such file the mod deleted;
  game.toml: the modded game's name and id (its own saves), and it keeps OUT from being unwrapped.

What the installer leaves beside the game (weidu.log, the mod's own folder and backups, setup
programs, movies, other languages) is not GemRB's and is left out; the script says what.

--base says how the game's runes keep the files:
  converted  the converter's (default): lower-case paths under server/game/, the language folder
             as lang/<language in lower case>, and the KEY's BIFs in the data layer
             (make-data-layer.sh) as server/game/data/<name as in data/>;
  converted-whole  a game converted whole (the converter given data/ too, under 2 GiB): the BIFs
             under server/game/data/ in lower case, like the rest;
  bound      pack-game-rom.sh's: the folder as it is, under the engine's mount (paths relative to
             it, in the spelling the bound folder has).

Both folders are read as untrusted: links and special files are refused, sizes and counts are
bounded, every name is checked before it is used, and nothing is written outside OUT.
"""

import argparse
import filecmp
import json
import os
import shutil
import stat
import sys

MAX_FILES = 200000
MAX_DEPTH = 32
MAX_NAME = 255
# folders of the game GemRB reads (the converter's list), and the files next to chitin.key
GAME_FOLDERS = ("override", "music", "scripts", "sounds", "portraits")
ROOT_FILES = ("chitin.key", "engine.lua")
LANGUAGE_SKIP = ("movies",)


def bad_component(name):
    return (not name or len(name.encode("utf-8", "surrogateescape")) > MAX_NAME or name in (".", "..")
            or any(c in name for c in "/\\:") or any(ord(c) < 0x20 or ord(c) == 0x7F for c in name)
            or name.startswith(".wh."))


def scan(root):
    """{relative path: absolute path} of the regular files under root (no links)."""
    files = {}

    def walk(folder, rel, depth):
        if depth > MAX_DEPTH:
            sys.exit(f"{folder}: nested more than {MAX_DEPTH} folders deep")
        with os.scandir(folder) as it:
            entries = sorted(it, key=lambda e: e.name)
        for e in entries:
            if bad_component(e.name):
                sys.exit(f"unusable name in {folder}: {e.name!r}")
            path = rel + [e.name]
            mode = os.lstat(e.path).st_mode
            if stat.S_ISLNK(mode):
                sys.exit(f"{'/'.join(path)} in {root} is a link: links are not followed")
            if stat.S_ISDIR(mode):
                walk(e.path, path, depth + 1)
            elif stat.S_ISREG(mode):
                if len(files) >= MAX_FILES:
                    sys.exit(f"{root} has more than {MAX_FILES} files")
                files["/".join(path)] = e.path
            else:
                sys.exit(f"{'/'.join(path)} in {root} is not a regular file")

    walk(root, [], 0)
    return files


def key_bifs(path):
    """The lower-case base names of the BIFs a chitin.key names (bounded, untrusted)."""
    with open(path, "rb") as f:
        data = f.read(64 << 20)
    if len(data) < 24 or data[:8] != b"KEY V1  ":
        sys.exit(f"{path} is not a KEY V1 file")
    count = int.from_bytes(data[8:12], "little")
    at = int.from_bytes(data[16:20], "little")
    if count > 4096 or at + 12 * count > len(data):
        sys.exit(f"{path}: its BIF table is out of bounds")
    names = set()
    for i in range(count):
        entry = data[at + 12 * i:at + 12 * i + 12]
        name_at = int.from_bytes(entry[4:8], "little")
        name_len = int.from_bytes(entry[8:10], "little")
        if name_at + name_len > len(data):
            sys.exit(f"{path}: BIF {i}'s name is out of bounds")
        name = data[name_at:name_at + name_len].rstrip(b"\0").decode("latin-1").replace("\\", "/")
        names.add(name.rsplit("/", 1)[-1].lower())
    return names


def game_path(rel, bifs, language):
    """Where GemRB reads rel (a path in the game folder) from, as (kind, rest), or None."""
    parts = rel.split("/")
    low = [p.lower() for p in parts]
    if len(parts) == 1:
        if low[0] in ROOT_FILES:
            return ("game", rel)
        if low[0].endswith(".ini") and low[0] != "baldur.ini":
            return ("game", rel)
        return None
    if low[0] == "data" and len(parts) == 2 and low[1].endswith((".bif", ".cbf")):
        stem = low[1].rsplit(".", 1)[0]
        if low[1] in bifs or stem + ".bif" in bifs:
            return ("bif", parts[1])
        return ("game", rel)  # an archive the KEY does not name (yet): kept where it lies
    if low[0] == "lang" and len(parts) >= 3 and low[1] == language:
        if low[2] in LANGUAGE_SKIP:
            return None
        return ("lang", "/".join(parts[2:]))
    if low[0] in GAME_FOLDERS:
        return ("game", rel)
    return None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("vanilla")
    ap.add_argument("modded")
    ap.add_argument("out")
    ap.add_argument("--base", choices=("converted", "converted-whole", "bound"), default="converted")
    ap.add_argument("--language", default="en_US", help="the language folder under lang/ (default en_US)")
    ap.add_argument("--name", default="Baldur's Gate II: EE + bg5e (GemRB co-op)")
    ap.add_argument("--id", default="org.gemrb.bg2ee.bg5e", help="the modded game's rom.id (its saves are its own)")
    args = ap.parse_args()
    if bad_component(args.language):
        sys.exit("bad --language")
    vanilla = os.path.realpath(args.vanilla)
    modded = os.path.realpath(args.modded)
    out = os.path.realpath(args.out)
    for d in (vanilla, modded):
        if not os.path.isfile(os.path.join(d, "chitin.key")):
            sys.exit(f"{d} has no chitin.key: give the game folders")
        if out == d or out.startswith(d + os.sep) or d.startswith(out + os.sep):
            sys.exit("OUT must be outside both game folders")

    before = scan(vanilla)
    after = scan(modded)
    language = args.language.lower()
    bifs = key_bifs(os.path.join(vanilla, "chitin.key")) | key_bifs(os.path.join(modded, "chitin.key"))

    def target(rel, spelling):
        """The layer path of game file rel; spelling maps lower-case paths to the bound names."""
        where = game_path(rel, bifs, language)
        if where is None:
            return None
        kind, rest = where
        if args.base == "bound":
            return spelling.get(rel.lower(), rel)
        if kind == "bif" and args.base == "converted":
            return "server/game/data/" + rest  # the data layer (make-data-layer.sh): data/ as it is
        if kind == "lang":
            return f"server/game/lang/{language}/{rest.lower()}"
        if kind == "bif":
            return "server/game/data/" + rest.lower()
        return "server/game/" + rest.lower()

    spelling = {rel.lower(): rel for rel in before}
    old = {}
    for rel, path in before.items():
        t = target(rel, spelling)
        if t is not None:
            old[t.lower()] = (t, path)
    new = {}
    ignored = {}
    for rel, path in after.items():
        t = target(rel, spelling)
        if t is None:
            if rel not in before or not filecmp.cmp(path, before[rel], shallow=False):
                top = rel.split("/")[0]
                ignored[top] = ignored.get(top, 0) + 1
            continue
        if t.lower() in new:
            sys.exit(f"{rel} and {new[t.lower()][2]} differ only in case")
        new[t.lower()] = (t, path, rel)

    if os.path.exists(out):
        shutil.rmtree(out)
    os.makedirs(out)
    added = changed = deleted = 0
    for key in sorted(new):
        t, path, rel = new[key]
        if key in old:
            if filecmp.cmp(path, old[key][1], shallow=False):
                continue
            t = old[key][0]  # the spelling the runes below have
            changed += 1
        else:
            added += 1
        dest = os.path.join(out, *t.split("/"))
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        shutil.copyfile(path, dest)
    for key in sorted(old):
        if key in new:
            continue
        t = old[key][0]
        parts = t.split("/")
        dest = os.path.join(out, *parts[:-1], ".wh." + parts[-1])
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        open(dest, "wb").close()
        deleted += 1
    with open(os.path.join(out, "game.toml"), "w", encoding="utf-8") as f:
        f.write(f"name = {json.dumps(args.name)}\nid = {json.dumps(args.id)}\n")
    print(f"mod layer in {out}: {added} added, {changed} changed, {deleted} deleted")
    for top in sorted(ignored):
        print(f"  left out (not read by GemRB): {top} ({ignored[top]} new or changed file(s))")
    if not added + changed + deleted:
        print("  (the mod changed nothing GemRB reads)")


if __name__ == "__main__":
    main()
