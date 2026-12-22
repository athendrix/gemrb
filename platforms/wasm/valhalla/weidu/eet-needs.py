#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Contributors to the GemRB project <https://gemrb.org>
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""The files EET's installer asks for, as Valhalla's [[installer.needs]] (docs/SPEC.md §31.5):

    python3 -I eet-needs.py RELEASES.toml MODS.txt OUT_DIR

RELEASES.toml is the store tool's list of known releases (baldurs-gate-5e, tools/Bg5e.Generator/Store), MODS.txt
eet-mods.txt, or - when the installer brings the mods itself. Writes OUT_DIR/needs.toml (the end of the manifest),
OUT_DIR/files.txt ("SHA256 SIZE PATH" for each, for eet.c) and OUT_DIR/result.txt (the known result's hash and number of
files). Movies are left out: GemRB's modules play none, and EET copies none of the games'."""
import json
import re
import sys
import tomllib

GAMES = {"bg2ee": "bg2ee", "bgee": "bgee"}  # the release's game: its folder in the sandbox


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    releases, mods, out = sys.argv[1:]
    with open(releases, "rb") as f:
        known = tomllib.load(f)["installer"]
    # the installer's own result: natively the order of files in EET's archives is the disk's
    results = [r for r in known["results"] if r["id"].endswith("-installer")]
    if len(results) != 1 or len(known["releases"]) != len(GAMES):
        sys.exit("eet-needs: releases.toml does not know exactly one installer's result: say here which releases go together")
    result = results[0]
    release_id = result["id"].removesuffix("-installer")
    folder = {r["id"]: GAMES[r["game"]] for r in known["releases"]}
    if sorted(result["release"]) != sorted(folder):
        sys.exit("eet-needs: the known result is not of the known releases")
    needs = []
    for n in known["needs"]:
        if re.match(r"(lang/[^/]+/)?movies/", n["path"], re.I):
            continue
        for release in n["release"]:
            needs.append((f"{folder[release]}/{n['path']}", n["size"], n["sha256"]))
    if mods != "-":
        with open(mods, encoding="utf-8") as f:
            for line in f:
                if not line.startswith("#"):
                    digest, size, path = line.rstrip("\n").split(" ", 2)
                    needs.append((path, int(size), [digest]))
    needs.sort()
    label = " and ".join(r["label"] for r in known["releases"])
    with open(f"{out}/needs.toml", "w", encoding="utf-8", newline="\n") as f:
        f.write(f"\n[[installer.releases]]\nid = {json.dumps(release_id)}\nlabel = {json.dumps(label, ensure_ascii=False)}\n")
        for path, size, digests in needs:
            f.write(f"\n[[installer.needs]]\npath = {json.dumps(path, ensure_ascii=False)}\n")
            f.write(f"release = [{json.dumps(release_id)}]\nsha256 = {json.dumps(digests)}\n")
            # with a size for every file Valhalla would not look at files of other sizes, and so not find those of
            # another release (eet.c asks for them by hash)
            if path != "bg2ee/chitin.key":
                f.write(f"size = {size}\n")
    with open(f"{out}/files.txt", "w", encoding="utf-8", newline="\n") as f:
        f.writelines(f"{digests[0]} {size} {path}\n" for path, size, digests in needs)
    with open(f"{out}/result.txt", "w", encoding="utf-8", newline="\n") as f:
        f.write(f"{result['tree']} {result['files']}\n")
    print(f"{len(needs)} files, {sum(n[1] for n in needs) >> 20} MiB")


main()
