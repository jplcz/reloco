#!/usr/bin/env python3

# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

"""
Checks that LIB_compile.hpp, which builds the shared library, includes every .ipp.

The bodies in an .ipp are compiled only there when LIB_SHARED is defined, so a header that is missing from it gives
its users undefined symbols. Usage:

    check-compile-header.py include/reloco/reloco_compile.hpp [--except error_std.ipp]...
                            [--all-headers tests/compile_all_headers.cpp]

With --all-headers, that file has to include every header of the top directory: it is what shows that they can be used
together.
"""

import argparse
import re
import sys
from pathlib import Path

INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*[<"]([^>"]+)[>"]', re.M)


def reached(header, include_dir):
    seen = set()
    todo = [header.resolve()]
    while todo:
        path = todo.pop()
        if path in seen or not path.is_file():
            continue
        seen.add(path)
        for name in INCLUDE.findall(path.read_text(encoding="utf-8")):
            todo += [(path.parent / name).resolve(), (include_dir / name).resolve()]
    return seen


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[1])
    ap.add_argument("header", type=Path)
    ap.add_argument("--except", dest="exempt", action="append", default=[], help="a file left out on purpose")
    ap.add_argument("--all-headers", type=Path, help="a source file that includes all headers")
    args = ap.parse_args()
    root = args.header.resolve().parent
    seen = reached(args.header, root.parent)
    missing = [p for p in sorted(root.rglob("*.ipp")) if p not in seen and p.name not in args.exempt]
    for p in missing:
        print(f"error: {args.header.name} does not include {p.relative_to(root.parent)}", file=sys.stderr)
    if args.all_headers:
        there = set(INCLUDE.findall(args.all_headers.read_text(encoding="utf-8")))
        for p in sorted(root.glob("*.hpp")):
            name = f"{root.name}/{p.name}"
            if name not in there and p != args.header.resolve() and p.name not in args.exempt:
                print(f"error: {args.all_headers.name} does not include {name}", file=sys.stderr)
                missing.append(p)
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
