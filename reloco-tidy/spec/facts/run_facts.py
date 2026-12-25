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
project/NAME/        a project whose .clang-tidy names its facts file relatively; what reloco-facts reports for
                     src/main.cpp, run with no --config, must equal project/NAME/expected.

usage: run_facts.py --tool build/reloco-facts [--clang-tidy clang-tidy --plugin libreloco-tidy.so] [--update]
"""
import argparse
import os
import re
import shlex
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


TOOL_DIAG = re.compile(r"^(?P<file>[^:\n]+):(?P<line>\d+):(?P<col>\d+): error: (?P<msg>.*)$")


def tool_check(args, cpp, facts):
    """`reloco-facts check` of a facts file against a source: its problems, as resolve() gives them."""
    text = cpp.read_text()
    cmd = [args.tool, "check", str(facts), str(cpp)]
    m = re.search(r"^// header-filter: (\S+)$", text, re.M)
    if m:
        cmd.insert(2, "--header-filter=" + m.group(1))
    std = re.search(r"^// std: (c\+\+\d+)$", text, re.M)
    proc = subprocess.run(cmd + ["--", "-std=" + (std.group(1) if std else "c++20"), "-I" + str(HERE / "dump" / "lib"),
                                 "-I" + str(HERE / "resolve" / "lib")],
                          capture_output=True, text=True, timeout=600)
    lines = set()
    for line in proc.stdout.splitlines():
        m = TOOL_DIAG.match(line)
        if m:
            lines.add(f"{os.path.relpath(m.group('file'), cpp.parent)}:{m.group('line')}:{m.group('col')}: "
                      f"{m.group('msg')}")
        else:
            lines.add("unparsed: " + line)
    for line in proc.stderr.splitlines():
        if " error: " in line:
            lines.add("compile error: " + line)
    return "".join(l + "\n" for l in sorted(lines, key=lambda l: (l.split(":")[0], l)))


def problems_only(report):
    """resolve()'s output without the trace lines, sorted as tool_check() sorts."""
    lines = [l for l in report.splitlines() if ": facts: " not in l]
    return "".join(l + "\n" for l in sorted(lines, key=lambda l: (l.split(":")[0], l)))


def dump(args, cpp):
    """`reloco-facts dump` with the arguments the case's `// dump:` line gives, run from the case's directory."""
    m = re.search(r"^// dump: (.*)$", cpp.read_text(), re.M)
    extra = shlex.split(m.group(1)) if m else []
    proc = subprocess.run([args.tool, "dump", *extra, cpp.name, "--", "-std=c++20", "-Ilib"], cwd=cpp.parent,
                          capture_output=True, text=True, timeout=600)
    errors = "".join(f"error: {l}\n" for l in proc.stderr.splitlines() if " error: " in l or proc.returncode)
    return proc.stdout + errors


def update(args, cpp, facts, out):
    """`reloco-facts update` of a facts file, written to out; its summary line."""
    proc = subprocess.run([args.tool, "update", "-o", str(out), str(facts), cpp.name, "--", "-std=c++20",
                           "-I" + str(HERE / "dump" / "lib")], cwd=cpp.parent, capture_output=True, text=True,
                          timeout=600)
    return proc.returncode, proc.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", required=True)
    ap.add_argument("--clang-tidy", help="clang-tidy, to run the resolver cases")
    ap.add_argument("--plugin", help="libreloco-tidy.so, to run the resolver cases")
    ap.add_argument("--update", action="store_true", help="rewrite the .expected files from the current output")
    args = ap.parse_args()
    args.tool = os.path.abspath(args.tool)  # the dump cases run from their own directory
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
            # The tool reports what the plugin does.
            if re.search(r"^// validate-std$", cpp.read_text(), re.M):
                continue
            total += 1
            mine = tool_check(args, cpp, cpp.with_suffix(".rfacts"))
            if mine != problems_only(got):
                want, have = problems_only(got).splitlines(), mine.splitlines()
                print(f"FAIL check/{cpp.name}: reloco-facts check differs from the plugin:"
                      + "".join(f"\n       missing {l}" for l in want if l not in have)
                      + "".join(f"\n       unexpected {l}" for l in have if l not in want))
                failures += 1
                continue
            print(f"ok   check/{cpp.name}")
    for cpp in sorted((HERE / "dump").glob("*.cpp")):
        total += 1
        draft = cpp.with_suffix(".rfacts")
        got = dump(args, cpp)
        if args.update:
            draft.write_text(got)
        elif not draft.exists() or draft.read_text() != got:
            want = draft.read_text().splitlines() if draft.exists() else []
            have = got.splitlines()
            print(f"FAIL dump/{cpp.name}:"
                  + "".join(f"\n       missing {l}" for l in want if l not in have)
                  + "".join(f"\n       unexpected {l}" for l in have if l not in want))
            failures += 1
            continue
        # A draft parses, and fits the library it was drafted from.
        code, _, err = run(args.tool, draft)
        problems = tool_check(args, cpp, draft) if code == 0 else err
        if problems:
            print(f"FAIL dump/{cpp.name}: the draft does not hold:\n       " + problems.strip().replace("\n", "\n       "))
            failures += 1
            continue
        # Every suggested signature, taken as written, fits too.
        lines = draft.read_text().splitlines()
        applied = []
        for i, line in enumerate(lines):
            nxt = lines[i + 1].strip() if i + 1 < len(lines) else ""
            if nxt.startswith("// suggest: ") and " fn " in nxt:
                applied.append(line[: len(line) - len(line.lstrip())] + nxt.removeprefix("// suggest: "))
            else:
                applied.append(line)
        taken = Path(args.tool).parent / f"facts-dump-{cpp.stem}.suggested.rfacts"
        taken.write_text("\n".join(applied) + "\n")
        problems = tool_check(args, cpp, taken)
        if problems:
            print(f"FAIL dump/{cpp.name}: a suggestion does not fit:\n       " + problems.strip().replace("\n", "\n       "))
            failures += 1
            continue
        print(f"ok   dump/{cpp.name}")
    # update/NAME.rfacts, reviewed against an older library: NAME.expected is it updated. The update fits, and a
    # second one changes nothing.
    for cpp in sorted((HERE / "update").glob("*.cpp")):
        total += 1
        facts, expected = cpp.with_suffix(".rfacts"), cpp.with_suffix(".expected")
        build = Path(args.tool).parent
        once, twice = build / f"facts-update-{cpp.stem}.1.rfacts", build / f"facts-update-{cpp.stem}.2.rfacts"
        code, err = update(args, cpp, facts, once)
        if code != 0:
            print(f"FAIL update/{cpp.name}: {err.strip()}")
            failures += 1
            continue
        got = once.read_text()
        if args.update:
            expected.write_text(got)
        elif not expected.exists() or expected.read_text() != got:
            want = expected.read_text().splitlines() if expected.exists() else []
            have = got.splitlines()
            print(f"FAIL update/{cpp.name}:"
                  + "".join(f"\n       missing {l}" for l in want if l not in have)
                  + "".join(f"\n       unexpected {l}" for l in have if l not in want))
            failures += 1
            continue
        problems = tool_check(args, cpp, once)
        if problems:
            print(f"FAIL update/{cpp.name}: the updated file does not fit:\n       "
                  + problems.strip().replace("\n", "\n       "))
            failures += 1
            continue
        code, err = update(args, cpp, once, twice)
        if code != 0 or twice.read_text() != got:
            print(f"FAIL update/{cpp.name}: a second update changes the file again ({err.strip()})")
            failures += 1
            continue
        print(f"ok   update/{cpp.name}")
    # project/NAME/src/main.cpp: checked with no --config, so clang-tidy reads project/NAME/.clang-tidy, whose
    # reloco.FactFiles is relative to it. project/NAME/expected is what reloco-facts reports.
    if args.clang_tidy and args.plugin:
        for main_cpp in sorted((HERE / "project").glob("*/src/main.cpp")):
            total += 1
            root = main_cpp.parent.parent
            proc = subprocess.run([args.clang_tidy, f"--load={args.plugin}", "--quiet", str(main_cpp), "--",
                                   "-std=c++20"], capture_output=True, text=True, timeout=600)
            got = "".join(sorted(f"{os.path.relpath(m.group('file'), root)}:{m.group('line')}:{m.group('col')}: "
                                 f"{m.group('msg')}\n" for m in map(DIAG.match, proc.stdout.splitlines()) if m))
            expected = root / "expected"
            if args.update:
                expected.write_text(got)
            elif not expected.exists() or expected.read_text() != got or not got:
                print(f"FAIL project/{root.name}: got {got!r}")
                failures += 1
                continue
            print(f"ok   project/{root.name}")
    print(f"\n{total - failures} of {total} facts cases hold")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
