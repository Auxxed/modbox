#!/usr/bin/env python3
"""Refuse a tree copy that can follow a symlink out of a dropped folder."""

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MESSAGE = "QFile::copy follows links; use pathStaysInside() so a dropped folder cannot pull in files from outside"
SOURCE = ROOT / "src" / "deployer.cpp"


def function_body(text, name):
    marker = name if "(" in name else f"{name}("
    start = text.find(marker)
    if start < 0:
        return ""
    brace = text.find("{", start)
    if brace < 0:
        return ""
    depth = 0
    for i in range(brace, len(text)):
        depth += text[i] == "{"
        depth -= text[i] == "}"
        if depth == 0:
            return text[brace : i + 1]
    return ""


def main():
    text = SOURCE.read_text()
    failed = 0
    for name in ("copyDirRecursive", "copyStaged"):
        signature = name if name == "copyDirRecursive" else "Deployer::" + name
        body = function_body(text, f"bool {signature}(")
        if "pathStaysInside(" not in body:
            failed += 1
            print(f"src/deployer.cpp: {name}: {MESSAGE}")
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if "QFile::copy(localPath" not in line:
            continue
        window = "\n".join(lines[max(0, i - 20) : i + 1])
        if "pathStaysInside(" not in window:
            failed += 1
            print(f"src/deployer.cpp:{i + 1}: {MESSAGE}")
            print(f"    {line.strip()}")
    if failed:
        print(f"{failed} copy site(s) need pathStaysInside()", file=sys.stderr)
        return 1
    print("pathStaysInside() is used before copying a dropped file or folder")
    return 0


if __name__ == "__main__":
    sys.exit(main())
