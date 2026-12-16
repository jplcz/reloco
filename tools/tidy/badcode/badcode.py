#!/usr/bin/env python3

# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause

"""Generates memory-unsafe C++ that compilers accept, and checks that reloco-tidy reports it.

Every case combines a kernel (kernels.py: a memory error plus a fixed twin) with contexts that keep its meaning but
change its shape: how the subject object is reached (directly, through a reference, a pointer, a helper returning a
reference, a member of a local struct) and what the code sits in (a block, a loop, a branch, an immediately invoked
lambda, a function template, a macro). Three judges look at the bad variant and its fixed twin:

  compilers   clang and GCC with their lifetime warnings: a case they already warn about is marked, not a gap
  sanitizers  ASan/UBSan must catch the bad variant (for runtime kernels) and stay silent on the twin; otherwise
              the case itself is wrong and is reported as invalid
  reloco-tidy the memory-safety checks must report the bad variant and stay silent on the twin

A case the sanitizers confirm, the compilers miss and reloco-tidy misses is a gap. A diagnostic on the twin is a false
positive. Results go to <out>/report.md and <out>/results.jsonl, with each case's sources under <out>/cases/.

  badcode.py --plugin build/tools/tidy/libreloco-tidy.so --out /tmp/badcode            # every kernel x context
  badcode.py ... --random 200 --seed 7 --depth 3                                       # plus stacked contexts
  badcode.py ... --kernels vector_ref_then_push,span_then_resize --aliases ref,ptr
"""

import argparse
import concurrent.futures
import itertools
import json
import os
import random
import re
import shutil
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from kernels import KERNELS  # noqa: E402

MEMORY_CHECKS = [
    "reloco-borrow-check",
    "reloco-double-owner",
    "reloco-aliased-arguments",
    "reloco-escaping-local",
    "reloco-lending-iterator",
    "reloco-lifetime-annotations",
    "reloco-lifetime-names",
    "reloco-use-after-move",
    "reloco-iterator-invalidation",
    "reloco-self-reset-callable",
    "reloco-member-order",
    "reloco-static-string",
]

ALIASES = ["direct", "ref", "ptr", "helper", "member"]
SHAPES = ["plain", "block", "loop", "branch", "lambda", "template", "macro"]

STD = "-std=c++20"
CLANG_WARN = ["-Wall", "-Wextra", "-Wdangling", "-Wdangling-gsl", "-Wreturn-stack-address", "-Wdangling-field"]
GCC_WARN = ["-Wall", "-Wextra", "-Wdangling-reference", "-Wdangling-pointer=2", "-Wuse-after-free=3",
            "-Wreturn-local-addr"]
DIAG = re.compile(r"^(?P<file>[^:\n]+):(?P<line>\d+):\d+: (?:warning|error): (?P<msg>.*?)(?: \[(?P<flag>[^\]]+)\])?$")


# ---- generation ------------------------------------------------------------------------------------------------------

def subject_lines(kernel, alias):
    """Declarations for the subject and the expression that names it."""
    t, args = kernel.subject
    ctor = f"({args})" if args else ""
    if alias == "member":
        decl = f"subject_holder h{{{t}({args})}};" if args else "subject_holder h;"
        return [f"struct subject_holder {{ {t} obj; }};", decl], "h.obj"
    decl = [f"{t} subject{ctor};"]
    if alias == "direct":
        return decl, "subject"
    if alias == "ref":
        return decl + [f"{t} &subject_ref = subject;"], "subject_ref"
    if alias == "ptr":
        return decl + [f"{t} *subject_ptr = &subject;"], "(*subject_ptr)"
    if alias == "helper":
        return decl, "same(subject)"
    raise ValueError(alias)


def body_lines(kernel, variant, alias, shapes):
    lines = list(kernel.bad if variant == "bad" else kernel.good)
    decl, expr = subject_lines(kernel, alias) if kernel.subject else ([], "")
    macro = "macro" in shapes
    out = list(decl)
    for line in lines:
        line = line.replace("{X}", expr)
        if line.lstrip().startswith("@@"):
            indent = line[: len(line) - len(line.lstrip())]
            stmt = line.lstrip()[2:].lstrip()
            line = indent + (f"BADCODE_STEP({stmt})" if macro else stmt)
        out.append(line)
    return out


def indent(lines, by="  "):
    return [by + line for line in lines]


def program(kernel, variant, alias, shapes):
    body = body_lines(kernel, variant, alias, shapes)
    template_fn = []
    # Innermost shape first: shapes[0] wraps the body directly.
    for shape in shapes:
        if shape in ("plain", "macro"):
            continue
        if shape == "block":
            body = ["{"] + indent(body) + ["}"]
        elif shape == "loop":
            body = ["for (int iter = 0; iter < n; ++iter) {"] + indent(body) + ["}"]
        elif shape == "branch":
            body = ["if (n > 0) {"] + indent(body) + ["}"]
        elif shape == "lambda":
            body = ["[&]() {"] + indent(body) + ["}();"]
        elif shape == "template":
            name = f"run_template_{len(template_fn)}"
            template_fn += [f"template <typename Tag> void {name}(Tag, [[maybe_unused]] int n) {{"] + indent(body) + ["}"]
            body = [f"{name}(0, n);"]
        else:
            raise ValueError(shape)
    headers = sorted(set(kernel.headers))
    includes = [f"#include <{h}>" for h in headers]
    prelude = kernel.prelude_bad if variant == "bad" else kernel.prelude_good
    return "\n".join(
        [f"// badcode: {kernel.name} ({variant}), alias={alias}, shapes={'+'.join(shapes)}",
         f"// {kernel.rule}"]
        + includes
        + ["",
           "namespace {",
           "volatile long g_sink = 0;",
           "void sink(long v) { g_sink = g_sink + v; }",
           "} // namespace",
           "",
           "#define BADCODE_STEP(...) __VA_ARGS__",
           "",
           "template <typename T> T &same(T &v) { return v; }",
           "",
           prelude]
        + template_fn
        + ["", "void run([[maybe_unused]] int n) {"] + indent(body) + ["}", "",
           "int main(int argc, char **) {", "  run(argc);", "  return 0;", "}", ""])


def case_list(args):
    kernels = [k for k in KERNELS if not args.kernels or k.name in args.kernels]
    aliases = args.aliases or ALIASES
    shapes = args.shapes or SHAPES
    cases = []
    for k in kernels:
        for alias in (aliases if k.subject else ["direct"]):
            for shape in shapes:
                cases.append((k, alias, (shape,)))
    rng = random.Random(args.seed)
    stackable = [s for s in shapes if s != "plain"]
    for _ in range(args.random):
        k = rng.choice(kernels)
        alias = rng.choice(aliases) if k.subject else "direct"
        depth = rng.randint(2, max(2, args.depth))
        cases.append((k, alias, tuple(rng.choice(stackable) for _ in range(depth))))
    seen, unique = set(), []
    for c in cases:
        key = (c[0].name, c[1], c[2])
        if key not in seen:
            seen.add(key)
            unique.append(c)
    return unique


# ---- judging ---------------------------------------------------------------------------------------------------------

def run(cmd, timeout=300, env=None):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, env=env)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return -999, "", "timeout"


def own_diags(text, src):
    """Diagnostics located in the case file itself (not in headers)."""
    out = []
    for line in text.splitlines():
        m = DIAG.match(line)
        if m and Path(m.group("file")).name == src.name:
            out.append(f"{m.group('line')}: {m.group('flag') or 'error'}: {m.group('msg')}")
    return out


def judge(src, args):
    inc = [f"-I{args.include}"]
    res = {}
    exe = src.with_suffix("")
    rc, _, err = run([args.clang, STD, "-g", "-O0", "-fno-omit-frame-pointer", "-fsanitize=address,undefined",
                      "-fno-sanitize-recover=all", *CLANG_WARN, *inc, str(src), "-o", str(exe)])
    res["builds"] = rc == 0
    res["clang"] = [d for d in own_diags(err, src) if "error" not in d.split(":")[1]]
    if rc != 0:
        res["build_error"] = err[-1500:]
        return res
    rc, _, err = run([args.gcc, STD, "-O2", "-c", *GCC_WARN, *inc, str(src), "-o", os.devnull])
    res["gcc"] = own_diags(err, src) if rc == 0 else [f"gcc failed: {err[-300:]}"]
    env = dict(os.environ, ASAN_OPTIONS="detect_stack_use_after_return=1:detect_leaks=0",
               UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=0")
    rc, _, err = run([str(exe)], timeout=20, env=env)
    found = re.search(r"(AddressSanitizer: [\w-]+|runtime error: [^\n]*|Assertion[^\n]*|timeout)", err)
    res["runtime"] = (found.group(1) if found else f"exit {rc}") if rc != 0 else "clean"
    config = "{CheckOptions: {" + ", ".join(f"{c}.ExemptPaths: 'none'" for c in MEMORY_CHECKS) + "}}"
    _, out, _ = run([args.clang_tidy, f"--load={args.plugin}", "--checks=-*," + ",".join(MEMORY_CHECKS),
                     f"--config={config}", "--quiet", str(src), "--", STD, *inc])
    res["tidy"] = own_diags(out, src)
    exe.unlink(missing_ok=True)
    return res


def only_in_bad(bad, good, key):
    """Diagnostics of the bad variant that its twin does not share (compared without line numbers)."""
    strip = lambda d: d.split(": ", 1)[1]  # noqa: E731
    shared = {strip(d) for d in good.get(key, [])}
    return [d for d in bad.get(key, []) if strip(d) not in shared]


def verdict(kernel, bad, good):
    if not bad.get("builds") or not good.get("builds"):
        return "invalid: does not build"
    if good["runtime"] != "clean":
        return "invalid: twin fails at run time"
    if kernel.runtime and bad["runtime"] == "clean":
        return "invalid: sanitizers do not see the bad variant"
    if only_in_bad(bad, good, "tidy"):
        return "caught"
    if only_in_bad(bad, good, "clang") or only_in_bad(bad, good, "gcc"):
        return "compiler-only"
    return "gap"


def evaluate(case, args):
    kernel, alias, shapes = case
    cid = f"{kernel.name}.{alias}.{'+'.join(shapes)}"
    d = Path(args.out) / "cases" / cid
    d.mkdir(parents=True, exist_ok=True)
    results = {}
    for variant in ("bad", "good"):
        src = d / f"{variant}.cpp"
        src.write_text(program(kernel, variant, alias, list(shapes)))
        results[variant] = judge(src, args)
    v = verdict(kernel, results["bad"], results["good"])
    return {"id": cid, "kernel": kernel.name, "alias": alias, "shapes": list(shapes), "verdict": v,
            "false_positive": bool(results["good"].get("tidy")), "expected": kernel.checks, **results}


# ---- report ----------------------------------------------------------------------------------------------------------

def report(rows, out):
    by_kernel = {}
    for r in rows:
        by_kernel.setdefault(r["kernel"], []).append(r)
    counts = {}
    for r in rows:
        counts[r["verdict"]] = counts.get(r["verdict"], 0) + 1
    fps = [r for r in rows if r["false_positive"]]
    lines = ["# badcode report", "",
             f"{len(rows)} cases: " + ", ".join(f"{n} {v}" for v, n in sorted(counts.items())) +
             f"; {len(fps)} with a false positive on the fixed twin.", "",
             "| kernel | caught | gap | compiler-only | invalid | twin flagged |", "|---|---|---|---|---|---|"]
    for k, rs in by_kernel.items():
        c = lambda pred: sum(1 for r in rs if pred(r))  # noqa: E731
        lines.append(f"| {k} | {c(lambda r: r['verdict'] == 'caught')} | {c(lambda r: r['verdict'] == 'gap')} | "
                     f"{c(lambda r: r['verdict'] == 'compiler-only')} | {c(lambda r: r['verdict'].startswith('invalid'))} | "
                     f"{c(lambda r: r['false_positive'])} |")
    lines += ["", "## Gaps", ""]
    for r in rows:
        if r["verdict"] == "gap":
            lines.append(f"- `{r['id']}`: runtime `{r['bad']['runtime']}`, expected {', '.join(r['expected'])}")
    lines += ["", "## Compiler-only", ""]
    for r in rows:
        if r["verdict"] == "compiler-only":
            lines.append(f"- `{r['id']}`: {(only_in_bad(r['bad'], r['good'], 'clang') + only_in_bad(r['bad'], r['good'], 'gcc'))[0]}")
    lines += ["", "## False positives on the fixed twin", ""]
    for r in fps:
        lines.append(f"- `{r['id']}`: {r['good']['tidy'][0]}")
    lines += ["", "## Invalid cases", ""]
    for r in rows:
        if r["verdict"].startswith("invalid"):
            lines.append(f"- `{r['id']}`: {r['verdict']} (bad runtime `{r['bad'].get('runtime')}`, "
                         f"twin runtime `{r['good'].get('runtime')}`)")
    (Path(out) / "report.md").write_text("\n".join(lines) + "\n")
    return counts, len(fps)


def main():
    here = Path(__file__).resolve().parent
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--plugin", required=True, help="libreloco-tidy.so")
    ap.add_argument("--clang-tidy", default=shutil.which("clang-tidy") or "clang-tidy")
    ap.add_argument("--clang", default=shutil.which("clang++") or "clang++")
    ap.add_argument("--gcc", default=shutil.which("g++") or "g++")
    ap.add_argument("--include", default=str(here.parent.parent.parent / "include"))
    ap.add_argument("--out", required=True)
    ap.add_argument("--kernels", type=lambda s: s.split(","), default=None)
    ap.add_argument("--aliases", type=lambda s: s.split(","), default=None)
    ap.add_argument("--shapes", type=lambda s: s.split(","), default=None)
    ap.add_argument("--random", type=int, default=0, help="extra cases with randomly stacked shapes")
    ap.add_argument("--depth", type=int, default=3, help="most shapes stacked in a random case")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    ap.add_argument("--list", action="store_true", help="print the case ids and exit")
    ap.add_argument("--check", action="store_true",
                    help="exit 1 when a case is a gap or invalid, or a fixed twin is flagged (for CTest)")
    args = ap.parse_args()

    cases = case_list(args)
    if args.list:
        for k, a, s in cases:
            print(f"{k.name}.{a}.{'+'.join(s)}")
        return 0
    Path(args.out).mkdir(parents=True, exist_ok=True)
    rows = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = [pool.submit(evaluate, c, args) for c in cases]
        for n, f in enumerate(concurrent.futures.as_completed(futures), 1):
            rows.append(f.result())
            if n % 25 == 0 or n == len(futures):
                print(f"{n}/{len(futures)}", file=sys.stderr)
    rows.sort(key=lambda r: r["id"])
    with open(Path(args.out) / "results.jsonl", "w") as f:
        for r in rows:
            f.write(json.dumps(r) + "\n")
    counts, fps = report(rows, args.out)
    print(", ".join(f"{n} {v}" for v, n in sorted(counts.items())) + f"; {fps} twins flagged")
    print(f"report: {Path(args.out) / 'report.md'}")
    if args.check:
        bad = [r for r in rows if r["verdict"] == "gap" or r["verdict"].startswith("invalid") or r["false_positive"]]
        for r in bad:
            what = "twin flagged: " + r["good"]["tidy"][0] if r["false_positive"] else r["verdict"]
            print(f"FAIL {r['id']}: {what}")
        return 1 if bad else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
