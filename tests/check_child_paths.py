#!/usr/bin/env python3
"""Refuse data-folder paths built by sticking an id on with +."""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MESSAGE = "path is built by concatenation; use childFile() so an id cannot leave this directory"

# A directory prefix plus a non-literal. childFile() takes the directory and the
# name as two arguments, so this shape cannot appear in a safe join.
DIR_JOIN = re.compile(
    r"""["'][^"']*/(?:staging|backups|deployments|state|kept|downloads|cache|launchers|packs|GamesConfig|Games)/[^"']*["']\s*\+\s*(?!["'])"""
)
# "thunderstore-<slug>.json" and "loot-<repo>.yaml" are file names, safe only as
# the name argument of childFile().
PREFIX_JOIN = re.compile(
    r"""["'][^"']*(?:thunderstore-|loot-)[^"']*["']\s*\+\s*(?!["'])"""
)
CONTENTS_JOIN = re.compile(
    r"""["'][^"']*mods/contents/[^"']*["']\s*\+\s*(?!["'])"""
)


def logical_lines(text):
    raw = text.splitlines()
    out = []
    buf = ""
    start = 1
    for i, line in enumerate(raw):
        if not buf:
            start = i + 1
            buf = line
        else:
            buf += " " + line.strip()
        nxt = raw[i + 1] if i + 1 < len(raw) else ""
        if line.rstrip().endswith("+") or nxt.lstrip().startswith("+"):
            continue
        out.append((start, buf))
        buf = ""
    if buf:
        out.append((start, buf))
    return out


def main():
    failed = 0
    for path in sorted((ROOT / "src").rglob("*.cpp")):
        for number, line in logical_lines(path.read_text()):
            hit = DIR_JOIN.search(line) or CONTENTS_JOIN.search(line)
            if hit is None and PREFIX_JOIN.search(line) and "childFile(" not in line:
                hit = PREFIX_JOIN.search(line)
            if hit is None:
                continue
            failed += 1
            print(f"{path.relative_to(ROOT)}:{number}: {MESSAGE}")
            print(f"    {line.strip()}")
    if failed:
        print(f"{failed} path join(s) need childFile()", file=sys.stderr)
        return 1
    print("childFile() is used for every data-folder join")
    return 0


if __name__ == "__main__":
    sys.exit(main())
