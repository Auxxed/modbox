#!/usr/bin/env python3
"""Refuse a Lutris slug pasted into a shell command."""

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MESSAGE = "a Lutris slug is pasted into a shell command; use lutrisLaunchCommand() so it cannot run other commands"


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
            if "lutris:rungame/" in line and "+" in line:
                failed += 1
                print(f"{path.relative_to(ROOT)}:{number}: {MESSAGE}")
                print(f"    {line.strip()}")
    if failed:
        print(f"{failed} Lutris launch command(s) need lutrisLaunchCommand()", file=sys.stderr)
        return 1
    print("lutrisLaunchCommand() builds every Lutris launch command")
    return 0


if __name__ == "__main__":
    sys.exit(main())
