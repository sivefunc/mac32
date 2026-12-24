#!/usr/bin/env python3
"""Make the list of shader pairs that Mac32 hands to a Source game.

    shader-list.py OUT glshaders.cfg...

Source writes <mod>/glshaders.cfg when it quits: every pair of shaders it drew
with. This merges such files into OUT, each pair once, in the same format.
"""
import re
import sys
from pathlib import Path

KEYS = ("vs", "ps", "vs_static", "ps_static", "vs_dynamic", "ps_dynamic")
HEAD = '"glshadercachev002"'


def pairs(path):
    text = Path(path).read_text(encoding="latin-1")
    if not text.lstrip().startswith(HEAD):
        sys.exit(f"{path}: not a list of shader pairs")
    for body in re.findall(r"\{([^{}]*)\}", text):
        values = dict(re.findall(r'"([^"]*)"\s+"([^"]*)"', body))
        yield tuple(values[k] for k in KEYS)


def main():
    out, *files = sys.argv[1:]
    seen = {}
    for path in files:
        for pair in pairs(path):
            seen.setdefault(pair)
    lines = [HEAD, "{"]
    for number, pair in enumerate(seen, 1):
        lines += [f'\t"{number}"', "\t{"]
        lines += [f'\t\t"{key}"\t\t"{value}"' for key, value in zip(KEYS, pair)]
        lines.append("\t}")
    lines.append("}")
    Path(out).write_text("\n".join(lines) + "\n")
    print(f"{len(seen)} pairs")


main()
