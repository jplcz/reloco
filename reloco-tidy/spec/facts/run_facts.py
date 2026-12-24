#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause
"""Golden tests of the facts-file parser (reloco-facts parse).

parse/NAME.rfacts    must parse; its canonical form must equal parse/NAME.expected, and parsing that form again must
                     give it back unchanged.
errors/NAME.rfacts   must fail; the error, as LINE:COLUMN: error: MESSAGE, must equal errors/NAME.expected.
resolve/NAME.cpp     is checked by reloco-facts with resolve/NAME.rfacts as its facts file, tracing which entry
                     applies where (RELOCO_TIDY_TRACE_FACTS); the diagnostics, paths relative to resolve/, sorted,
                     must equal resolve/NAME.expected.

usage: run_facts.py --tool build/reloco-facts [--clang-tidy clang-tidy --plugin libreloco-tidy.so] [--update]
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def run(tool, path):
    proc = subprocess.run([tool, "parse", str(path)], capture_output=True, text=True, timeout=60)
    return proc.returncode, proc.stdout, proc.stderr


DIAG = re.compile(r"^(?P<file>[^:\n]+):(?P<line>\d+):(?P<col>\d+): (?:warning|error): (?P<msg>.*) \[reloco-facts\]$")


def resolve(args, cpp):
    """The reloco-facts diagnostics for resolve/NAME.cpp, as `file:line:col: message` relative to resolve/."""
    facts = cpp.with_suffix(".rfacts")
    text = cpp.read_text()
    m = re.search(r"^// header-filter: (\S+)$", text, re.M)
    # Stated either way: clang-tidy's own default selects every header, the stand-in library's too.
    header_filter = f", HeaderFilterRegex: '{m.group(1) if m else '^$'}'"
    config = "{CheckOptions: {reloco.FactFiles: '%s'}%s}" % (facts, header_filter)
    env = dict(os.environ, RELOCO_TIDY_TRACE_FACTS="1")
    if re.search(r"^// validate-std$", text, re.M):
        env["RELOCO_TIDY_VALIDATE_STD_FACTS"] = "1"
    std = re.search(r"^// std: (c\+\+\d+)$", text, re.M)
    proc = subprocess.run([args.clang_tidy, f"--load={args.plugin}", "--checks=-*,reloco-facts", "--quiet",
                           f"--config={config}", str(cpp), "--", "-std=" + (std.group(1) if std else "c++20")],
                          capture_output=True, text=True, timeout=600, env=env)
    lines = set()
    for line in proc.stdout.splitlines():
        m = DIAG.match(line)
        if m:
            path = os.path.relpath(m.group("file"), cpp.parent)
            # Which rule of the built-in std.rfacts applies is pinned by its kind (entry, kind rule, blanket rule),
            # not by its line, which every edit of that file moves.
            msg = re.sub(r"\bstd\.rfacts:\d+", "std.rfacts", m.group("msg"))
            lines.add(f"{path}:{m.group('line')}:{m.group('col')}: {msg}")
        elif " error: " in line:
            lines.add("compile error: " + line)
    diags = [l for l in lines if not l.startswith("compile")]
    errors = sorted(l for l in lines if l.startswith("compile"))
    order = sorted(diags, key=lambda l: (l.split(":")[0], *map(int, l.split(":")[1:3]), l))
    return "".join(l + "\n" for l in order + errors)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", required=True)
    ap.add_argument("--clang-tidy", help="clang-tidy, to run the resolver cases")
    ap.add_argument("--plugin", help="libreloco-tidy.so, to run the resolver cases")
    ap.add_argument("--update", action="store_true", help="rewrite the .expected files from the current output")
    args = ap.parse_args()
    failures = 0
    total = 0
    for path in sorted((HERE / "parse").glob("*.rfacts")):
        total += 1
        expected = path.with_suffix(".expected")
        code, out, err = run(args.tool, path)
        if code != 0:
            print(f"FAIL parse/{path.name}: {err.strip()}")
            failures += 1
            continue
        if args.update:
            expected.write_text(out)
        elif not expected.exists() or expected.read_text() != out:
            print(f"FAIL parse/{path.name}: canonical form differs from {expected.name}")
            failures += 1
            continue
        code, again, err = run(args.tool, expected)
        if code != 0 or again != out:
            print(f"FAIL parse/{path.name}: the canonical form does not parse back to itself")
            failures += 1
            continue
        print(f"ok   parse/{path.name}")
    for path in sorted((HERE / "errors").glob("*.rfacts")):
        total += 1
        expected = path.with_suffix(".expected")
        code, _, err = run(args.tool, path)
        got = err.strip().removeprefix(str(path) + ":")
        if code == 0:
            print(f"FAIL errors/{path.name}: parsed without an error")
            failures += 1
            continue
        if args.update:
            expected.write_text(got + "\n")
        elif not expected.exists() or expected.read_text().strip() != got:
            print(f"FAIL errors/{path.name}: got {got!r}")
            failures += 1
            continue
        print(f"ok   errors/{path.name}")
    if args.clang_tidy and args.plugin:
        for cpp in sorted((HERE / "resolve").glob("*.cpp")):
            total += 1
            expected = cpp.with_suffix(".expected")
            got = resolve(args, cpp)
            if args.update:
                expected.write_text(got)
            elif not expected.exists() or expected.read_text() != got:
                want = expected.read_text().splitlines() if expected.exists() else []
                have = got.splitlines()
                print(f"FAIL resolve/{cpp.name}:"
                      + "".join(f"\n       missing {l}" for l in want if l not in have)
                      + "".join(f"\n       unexpected {l}" for l in have if l not in want))
                failures += 1
                continue
            print(f"ok   resolve/{cpp.name}")
    print(f"\n{total - failures} of {total} facts cases hold")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
