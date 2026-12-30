#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause
"""Runs the golden rule set: spec/core (synthetic code, no reloco headers) by default, or the files given.

Every rule file is a specification: a header comment states the rule, and `// case: bad|good NAME [run]` lines
open cases that last until the next case line. Inside a case, `// expect: check[|other-check]` marks a line that
must be reported by one of the named checks; `@name` after the checks puts the line in a group, and the
expectation holds if any line of the group is reported (a borrow that outlives its owner may be reported where it
is created or where it is used). A good case must produce no diagnostic from the checks the file runs:
the memory-safety checks, or those a `// checks: a,b` line names.

A case marked `run` defines `void bad_NAME()` or `void good_NAME()`. The file is compiled with ASan and UBSan and
every such function runs in its own process: a bad case must end in a sanitizer report (the rule guards against a
real memory error), a good case must run clean (the rule does not forbid safe code).

The result is a matrix of cases, written as Markdown with --report.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

# The memory-safety checks run on every rule file, and any diagnostic of theirs on an unmarked line of a case counts
# against it. A file that specifies another check names it in a `// checks: a,b` line, which replaces the default.
MEMORY_CHECKS = "reloco-borrow,reloco-send-sync,reloco-static-string,reloco-uninit,reloco-unsafe"
CHECKS_LINE = re.compile(r"^// checks: (?P<checks>[\w,-]+)\s*$", re.M)
# Options of the checks, in an `// options: check.Option=value,..` line.
OPTIONS_LINE = re.compile(r"^// options: (?P<options>[\w.,=-]+)\s*$", re.M)
# `// facts: NAME.rfacts`: the facts files (relative to the spec, `;`-separated) that describe the code it uses but
# reloco-tidy does not check (a stand-in third-party header).
FACTS_LINE = re.compile(r"^// facts: (?P<files>\S+)\s*$", re.M)


def checks_of(path):
    m = CHECKS_LINE.search(path.read_text())
    return m.group("checks") if m else MEMORY_CHECKS
CASE = re.compile(r"^\s*//\s*case:\s*(?P<kind>bad|good)\s+(?P<name>\w+)(?:\s+run(?:\s+(?P<mode>asan|msan|tsan))?(?P<run>))?\s*$")
EXPECT = re.compile(r"//\s*expect:\s*(?P<names>[\w\-|, ]+?)\s*(?:@(?P<group>\w+))?\s*$")
DIAG = re.compile(r"^(?P<file>[^:\n]+):(?P<line>\d+):\d+: (?:warning|error): (?P<msg>.*) \[(?P<check>reloco-[\w-]+)(?:,[^\]]*)?\]$")
# libstdc++ checks some preconditions in unoptimised builds (null unique_ptr, index past size()): the assertion is
# the library saying the operation is undefined. (Turning the checks off with _GLIBCXX_NO_ASSERTIONS also hides
# some use-after-free reads from ASan, so the spec keeps them.)
PRECONDITION = re.compile(r"Assertion '.*' failed")
SANITIZER = re.compile(r"ERROR: AddressSanitizer|runtime error:|WARNING: MemorySanitizer|WARNING: ThreadSanitizer")
MODES = {
    "asan": ["-fsanitize=address,undefined"],
    "msan": ["-fsanitize=memory", "-fsanitize-memory-track-origins"],
    "tsan": ["-fsanitize=thread"],
}


@dataclass
class Case:
    kind: str
    name: str
    run: bool
    first: int
    mode: str = "asan"
    last: int = 0
    expected: list = field(default_factory=list)  # (line, {checks})
    static: str = ""
    runtime: str = ""
    notes: list = field(default_factory=list)


def parse(path):
    cases = []
    for no, text in enumerate(path.read_text().splitlines(), 1):
        m = CASE.match(text)
        if m:
            if cases:
                cases[-1].last = no - 1
            cases.append(Case(m.group("kind"), m.group("name"), m.group("run") is not None, no,
                              mode=m.group("mode") or "asan"))
            continue
        e = EXPECT.search(text)
        if e:
            if not cases:
                sys.exit(f"{path}:{no}: expect outside a case")
            for alt in e.group("names").split(","):
                checks = frozenset(c.strip() for c in alt.split("|") if c.strip())
                if checks:
                    cases[-1].expected.append((no, checks, e.group("group")))
    if cases:
        cases[-1].last = 10**9
    return cases


STANDARD = re.compile(r"^//\s*std:\s*(?P<std>c\+\+\d+)\b", re.M)


def exceptions_of(path: Path) -> str:
    """Off, as in reloco, but for a file with a `// exceptions` line."""
    return "-fexceptions" if re.search(r"^// exceptions\s*$", path.read_text(), re.M) else "-fno-exceptions"


def standard_of(path):
    """The language standard a spec file asks for (`// std: c++23`), C++20 by default."""
    m = STANDARD.search(path.read_text())
    return "-std=" + (m.group("std") if m else "c++20")


REQUIRES = re.compile(r"^//\s*requires:\s*(?P<macro>__cpp_\w+)(?:\s*>=\s*(?P<value>\d+)L?)?", re.M)


def missing_feature(path, args, tmp):
    """The first library feature a spec file requires (`// requires: __cpp_lib_optional >= 202506L`) that the standard
    library it is compiled against lacks, or None. Such a file is skipped: it states behaviour of a library this
    toolchain does not have."""
    for m in REQUIRES.finditer(path.read_text()):
        probe = Path(tmp) / "feature_probe.cpp"
        macro, value = m.group("macro"), m.group("value") or "1"
        probe.write_text(f"#include <version>\n#if !defined({macro}) || {macro} < {value}L\n#error missing\n#endif\n")
        r = subprocess.run([args.clang, standard_of(path), "-fsyntax-only", str(probe)], capture_output=True,
                           text=True, timeout=120)
        if r.returncode != 0:
            return m.group(0).split(":", 1)[1].strip()
    return None


def include_flags(path, args):
    flags = [f"-I{Path(__file__).resolve().parent}", f"-I{path.parent}"]
    if args.include:
        flags.append(f"-I{args.include}")
    return flags


def owner(cases, line):
    for c in cases:
        if c.first <= line <= c.last:
            return c
    return None


def facts_config(path):
    text = path.read_text()
    options = {}
    if m := FACTS_LINE.search(text):
        options["reloco.FactFiles"] = ";".join(
            str((path.parent / f).resolve()) for f in m.group("files").split(";"))
    if m := OPTIONS_LINE.search(text):
        options.update(o.split("=", 1) for o in m.group("options").split(","))
    if not options:
        return ["--config={}"]  # not the repository's .clang-tidy, which makes every report an error
    return ["--config={CheckOptions: {%s}}" % ", ".join(f"{k}: '{v}'" for k, v in options.items())]


def static_check(path, cases, args):
    cmd = [args.clang_tidy, f"--load={args.plugin}", f"--checks=-*,{checks_of(path)}", "--quiet", *facts_config(path),
           str(path), "--", standard_of(path), exceptions_of(path), *include_flags(path, args)]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
    prelude = []
    found = {}
    for line in proc.stdout.splitlines():
        m = DIAG.match(line)
        if not m or Path(m.group("file")).resolve() != path.resolve():
            continue
        no, check = int(m.group("line")), m.group("check")
        found.setdefault(no, []).append((check, m.group("msg")))
    compile_error = proc.returncode not in (0, 1) or " error: " in proc.stdout
    for no, diags in sorted(found.items()):
        if owner(cases, no) is None:
            prelude += [f"{no}: {msg} [{check}]" for check, msg in diags]
    for c in cases:
        groups = {}
        for no, alts, group in c.expected:
            groups.setdefault((group or f"line{no}", alts), []).append(no)
        missing = [(lines[0], alts) for (_, alts), lines in groups.items()
                   if not any(check in alts for no in lines for check, _ in found.get(no, []))]
        # A marked line may carry only the checks it names: a report from another check there is unexpected too.
        allowed = {}
        for no, alts, _ in c.expected:
            allowed.setdefault(no, set()).update(alts)
        unexpected = [(no, check, msg) for no, diags in found.items() if c.first <= no <= c.last
                      for check, msg in diags if check not in allowed.get(no, ())]
        if c.kind == "good":
            c.static = "quiet" if not unexpected else "FALSE POSITIVE"
        elif not c.expected:
            c.static = "no expectation"
        else:
            c.static = "caught" if not missing and not unexpected else ("MISSED" if missing else "extra")
        for no, alts in missing:
            elsewhere = sorted(n for n, diags in found.items() if c.first <= n <= c.last and n != no
                               for check, _ in diags if check in alts)
            c.notes.append(f"missing {no}: {'|'.join(sorted(alts))}"
                           + (f" (reported on line {', '.join(map(str, elsewhere))})" if elsewhere else ""))
        c.notes += [f"unexpected {no}: {msg} [{check}]" for no, check, msg in unexpected]
    if compile_error:
        prelude.append("clang-tidy: " + (proc.stderr.strip().splitlines() or ["failed"])[-1])
        prelude += [l for l in proc.stdout.splitlines() if " error: " in l][:5]
    return prelude


def runtime_check(path, cases, args, tmp):
    problems = []
    for mode, flags in MODES.items():
        runnable = [c for c in cases if c.run and c.mode == mode]
        if not runnable:
            continue
        main = Path(tmp) / f"{path.stem}_{mode}.cpp"
        table = "\n".join(f'  if (std::strcmp(argv[1], "{c.kind}_{c.name}") == 0) {{ {c.kind}_{c.name}(); return 0; }}'
                          for c in runnable)
        main.write_text(f'#include "{path}"\n#include <cstring>\nint main(int argc, char **argv) {{\n'
                        f'  if (argc < 2) return 2;\n{table}\n  return 3;\n}}\n')
        exe = Path(tmp) / f"{path.stem}_{mode}"
        cmd = [args.clang, standard_of(path), exceptions_of(path), "-g", "-O0", "-fno-omit-frame-pointer", "-pthread", *flags,
               "-w", *include_flags(path, args), str(main), "-o", str(exe)]
        proc = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
        if proc.returncode != 0:
            for c in runnable:
                c.runtime = f"BUILD FAILED ({mode})"
            problems += [l for l in proc.stderr.splitlines() if "error" in l][:8]
            continue
        env = dict(os.environ, ASAN_OPTIONS="detect_stack_use_after_return=1:detect_leaks=0",
                   UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1", TSAN_OPTIONS="halt_on_error=1",
                   MSAN_OPTIONS="halt_on_error=1")
        for c in runnable:
            try:
                r = subprocess.run([str(exe), f"{c.kind}_{c.name}"], capture_output=True, text=True, timeout=60,
                                   env=env)
                report = bool(SANITIZER.search(r.stderr))
                precondition = r.returncode != 0 and bool(PRECONDITION.search(r.stderr))
                code = r.returncode
            except subprocess.TimeoutExpired:
                report, precondition, code = False, False, -1
            if c.kind == "bad":
                c.runtime = (f"memory error ({mode})" if report else
                             "memory error (library precondition)" if precondition else f"NO ERROR ({mode})")
            else:
                c.runtime = f"clean ({mode})" if code == 0 and not report else f"FAILS ({mode})"
    return problems


def ok(c):
    static_ok = c.static in ("caught", "quiet")
    runtime_ok = not c.run or c.runtime.startswith(("memory error", "clean"))
    return static_ok and runtime_ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--clang-tidy", required=True)
    ap.add_argument("--plugin", required=True)
    ap.add_argument("--clang", required=True)
    ap.add_argument("--include", default="", help="reloco's include directory (only spec/library needs it)")
    ap.add_argument("--report", help="write the case matrix as Markdown")
    ap.add_argument("rules", nargs="*")
    args = ap.parse_args()
    here = Path(__file__).resolve().parent
    files = [Path(f).resolve() for f in args.rules] or sorted((here / "core").glob("[A-Z]*.cpp"))
    lines = ["| rule | case | static | runtime | notes |", "|---|---|---|---|---|"]
    failed = 0
    total = 0
    skipped = 0
    with tempfile.TemporaryDirectory() as tmp:
        for path in files:
            cases = parse(path)
            if (feature := missing_feature(path, args, tmp)) is not None:
                skipped += len(cases)
                print(f"skip {path.stem}: the standard library lacks {feature} ({len(cases)} cases)")
                lines.append(f"| {path.stem} | (file) | | | skipped: the standard library lacks {feature} |")
                continue
            problems = static_check(path, cases, args) + runtime_check(path, cases, args, tmp)
            for p in problems:
                failed += 1
                print(f"{path.name}: {p}")
                lines.append(f"| {path.stem} | (file) | | | {p} |")
            for c in cases:
                total += 1
                good = ok(c)
                failed += not good
                mark = "ok  " if good else "FAIL"
                print(f"{mark} {path.stem} {c.kind} {c.name}: static {c.static}"
                      + (f", runtime {c.runtime}" if c.run else "") + "".join(f"\n       {n}" for n in c.notes))
                lines.append(f"| {path.stem} | {c.kind} `{c.name}` | {c.static} | {c.runtime if c.run else '-'} | "
                             + "<br>".join(n.replace("|", "\\|") for n in c.notes) + " |")
    print(f"\n{total - failed} of {total} cases hold" if failed <= total else f"\n{failed} failures")
    if skipped:
        print(f"{skipped} cases skipped (library features this toolchain lacks)")
    if args.report:
        Path(args.report).write_text("\n".join(lines) + "\n")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
