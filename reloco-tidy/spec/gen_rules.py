#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause
"""Generates the reloco-tidy rule reference from the spec.

Every rule file in spec/core and spec/library states its rule in its header comment and shows it in `// case:`
blocks (see run_spec.py). This script turns them into one Markdown document: per rule, its statement, the Rust
rule it follows, what it prevents, where its facts come from, the checks that report it, and a bad and a good case.

usage: gen_rules.py [--results [DIR=]RUN_SPEC_OUTPUT ...] [-o docs/reloco-tidy-rules.md]
"""
import argparse
import sys
import re
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
MEMORY_CHECKS = ["reloco-borrow", "reloco-send-sync", "reloco-static-string", "reloco-uninit", "reloco-unsafe"]
CASE = re.compile(r"^\s*//\s*case:\s*(?P<kind>bad|good)\s+(?P<name>\w+)")
RULE = re.compile(r"^Rule (?P<id>[A-Z]\d+): ?(?P<text>.*)")
FIELD = re.compile(r"^(?P<key>[A-Z][a-z]+):\s+(?P<text>.*)")
RESULT = re.compile(r"^(?P<ok>ok|FAIL)\s+(?P<file>\w+)\s+(?P<kind>bad|good)\s+(?P<name>\w+):")
MAX_EXAMPLE = 30

GROUPS = {
    "core": {
        "A": "Borrows that escape",
        "B": "Borrow checking",
        "C": "Unsafe operations",
        "D": "Declarations and hints",
        "P": "Surprises",
        "S": "Standard library",
        "T": "Threads and atomic context",
        "X": "Exemptions",
    },
    "library": {
        "A": "Borrowing types",
        "B": "Borrow checking",
        "C": "Memory and type safety",
        "D": "Threads and shared data",
        "E": "Pinning, async and allocators",
        "X": "Exemptions",
    },
}


class Rule:
    def __init__(self, path: Path):
        self.path = path
        self.file = path.stem
        self.id, _, rest = self.file.partition("_")
        self.title = rest.replace("_", " ").capitalize()
        self.paragraphs: list[str] = []
        self.fields: list[tuple[str, str]] = []
        self.checks = MEMORY_CHECKS
        self.cases: list[dict] = []
        self.anchor = f"{path.parent.name}-{self.file}".lower().replace("_", "-")
        self.parse(path.read_text().splitlines())

    def parse(self, lines: list[str]) -> None:
        header: list[str] = []
        started = False
        for line in lines:
            if line.startswith("// checks:"):
                self.checks = [c.strip() for c in line.split(":", 1)[1].split(",") if c.strip()]
                continue
            if line.startswith("#include") or CASE.match(line):
                break
            if not line.startswith("//"):
                if started:
                    header.append("")
                continue
            text = line[2:]
            text = text[1:] if text.startswith(" ") else text
            if not started:
                if not RULE.match(text):
                    continue
                started = True
            header.append(text)
        self.header(header)
        case = None
        for no, line in enumerate(lines, 1):
            m = CASE.match(line)
            if m:
                case = {"kind": m.group("kind"), "name": m.group("name"), "lines": [], "notes": []}
                self.cases.append(case)
                continue
            if case is None:
                continue
            case["lines"].append(line)
        for c in self.cases:
            body = c["lines"]
            # A case runs to the next case line: drop the trailing blank lines and comments that open the next one.
            while body and (not body[-1].strip() or body[-1].lstrip().startswith("//")):
                body.pop()
            # Leading comment lines describe the case.
            while body and body[0].lstrip().startswith("//"):
                c["notes"].append(body.pop(0).strip()[2:].strip())
            c["code"] = "\n".join(body)

    def header(self, lines: list[str]) -> None:
        field = None
        para: list[str] = []

        def flush():
            if para:
                self.paragraphs.append("\n".join(para))
                para.clear()

        for text in lines:
            m = RULE.match(text)
            if m:
                t = m.group("text")
                para.append(t[:1].upper() + t[1:])
                continue
            f = FIELD.match(text)
            if f and f.group("key") in ("Rust", "Prevents", "Derived", "Declared", "Stated", "Exempt", "Also"):
                flush()
                field = [f.group("key"), f.group("text")]
                self.fields.append(field)
                continue
            if field is not None and text.startswith(" ") and text.strip():
                field[1] += " " + text.strip()
                continue
            field = None
            if not text.strip():
                flush()
            else:
                para.append(text)
        flush()

    def summary(self) -> str:
        first = self.paragraphs[0] if self.paragraphs else ""
        first = " ".join(first.split())
        end = first.find(". ")
        first = first[: end + 1] if end >= 0 else first
        return first[:1].upper() + first[1:]

    def example(self, kind: str):
        # The spec lists a rule's main case first: show the first one short enough to read at a glance.
        return next((c for c in self.cases if c["kind"] == kind and c["code"].count("\n") < MAX_EXAMPLE), None)


def markdown_paragraph(text: str) -> str:
    # Keep bullet lists ( * item ) as Markdown lists; join wrapped lines elsewhere.
    out, item = [], None
    for line in text.split("\n"):
        stripped = line.strip()
        if stripped.startswith("* "):
            if item is not None:
                out.append("- " + item)
            item = stripped[2:]
        elif item is not None and line.startswith(" "):
            item += " " + stripped
        else:
            if item is not None:
                out.append("- " + item)
                item = None
            if out and out[-1] and not out[-1].startswith("- "):
                out[-1] += " " + stripped
            else:
                out.append(stripped)
    if item is not None:
        out.append("- " + item)
    return "\n".join(out)


def results(paths: list[str]) -> dict:
    """Cases held per (spec directory, rule file). Core and library rules share file names, so each run_spec.py
    output is attributed to one directory: named as DIR=PATH, or else the one directory holding every file it ran."""
    held = defaultdict(lambda: [0, 0])
    for arg in paths:
        where, _, p = arg.rpartition("=")
        lines = [m for m in map(RESULT.match, Path(p).read_text().splitlines()) if m]
        if not where:
            files = {m.group("file") for m in lines}
            dirs = [d.name for d in sorted(HERE.iterdir())
                    if d.is_dir() and all((d / f"{f}.cpp").exists() for f in files)]
            if len(dirs) != 1:
                sys.exit(f"gen_rules.py: cannot tell which spec directory {p} ran ({', '.join(dirs) or 'none'}): "
                         "pass it as DIR=PATH")
            where = dirs[0]
        for m in lines:
            h = held[(where, m.group("file"))]
            h[1] += 1
            h[0] += m.group("ok") == "ok"
    return held


INTROS = {
    "Core rules": "What reloco-tidy v2 enforces. The cases use small types written for the spec (`spec/core/toy.hpp`), "
    "so the analyzer has to derive everything from their bodies.",
    "Library rules": "Rules written against reloco's own headers (`spec/library`), carried over from reloco-tidy v1. "
    "Porting them to v2 is in progress: the Holding column shows how many of each rule's cases v2 meets today, "
    "and a rule is enforced only once all of them hold.",
}


def render(sets: list[tuple[str, list[Rule]]], held: dict) -> str:
    out = [
        "# reloco-tidy rules",
        "",
        "<!-- Generated by reloco-tidy/spec/gen_rules.py from the rule files in reloco-tidy/spec. Do not edit: change",
        "     the spec and regenerate. -->",
        "",
        "reloco-tidy enforces Rust's memory-safety rules on C++. Each rule below is specified by a file in",
        "`reloco-tidy/spec`: its header states the rule, and its `bad` and `good` cases are compiled, checked and (where",
        "marked `run`) executed under a sanitizer by `reloco-tidy/spec/run_spec.py`. A bad case must be reported on",
        "the lines it marks `// expect:`; a good case must produce no report.",
        "",
        "The analyzer derives what code does from its bodies. Annotations (lifetimebound, gsl::Owner, RELOCO_FREES,",
        "...) are hints it checks against what it derived, never facts it trusts. The one exemption is unsafe code,",
        "`RELOCO_UNSAFE(\"reason\")` on a block or a function: it permits the unsafe operations and switches no",
        "other check off.",
        "",
        "| Check | Reports |",
        "|---|---|",
        "| `reloco-borrow` | borrows used after their owner is mutated, moved or destroyed; use after move |",
        "| `reloco-unsafe` | unsafe operations outside unsafe code (raw pointers, C arrays, aliasing casts, union "
        "reads, mutable globals, unchecked std operations); unsafe marks without a reason |",
        "| `reloco-uninit` | locals used before they are initialized on every path |",
        "| `reloco-static-string` | static strings (RELOCO_STATIC_STR) given storage that is not static |",
        "| `reloco-annotation` | lifetime hints that are missing or say something the code does not do |",
        "| `reloco-atomic-context` | calls that may sleep in atomic context, and atomic-only calls outside it |",
        "| `reloco-index` | indexes whose own check is wrong (signed and never compared with 0, a limit past the end), "
        "products widened to 64 bits after they may have wrapped, and sizes that nothing shows to fit |",
        "| `reloco-surprise` | code that compiles and does something else than it says: moves that copy, guards without "
        "a name, conversions nobody asked for |",
        "| `reloco-send-sync` | values moved to another thread that are not Send, and values shared between threads "
        "that are not Sync |",
        "",
    ]
    for label, rules in sets:
        if not rules:
            continue
        out += [f"## {label}", "", INTROS.get(label, ""), ""]
        status = bool(held)
        out.append("| Rule | Summary | Checks | Cases |" + (" Holding |" if status else ""))
        out.append("|---|---|---|---|" + ("---|" if status else ""))
        for r in rules:
            bad = sum(c["kind"] == "bad" for c in r.cases)
            good = len(r.cases) - bad
            row = (f"| [{r.id}](#{r.anchor}) | {r.summary()} | "
                   f"{', '.join(c.removeprefix('reloco-') for c in r.checks)} | {bad} bad, {good} good |")
            if status:
                h = held.get((r.path.parent.name, r.file))
                row += f" {h[0]} of {h[1]} |" if h else " not run |"
            out.append(row)
        out.append("")
    for label, rules in sets:
        key = "library" if "library" in label.lower() else "core"
        group = None
        for r in rules:
            g = GROUPS[key].get(r.id[0], "Other")
            if g != group:
                group = g
                out += [f"## {label}: {g}", ""]
            out += [f'<a id="{r.anchor}"></a>', "", f"### {r.id}: {r.title}", ""]
            for p in r.paragraphs:
                out += [markdown_paragraph(p), ""]
            for key_, text in r.fields:
                out.append(f"- **{key_}:** {' '.join(text.split())}")
            out.append(f"- **Checks:** {', '.join('`' + c + '`' for c in r.checks)}")
            out.append(f"- **Spec:** `reloco-tidy/spec/{r.path.parent.name}/{r.path.name}`")
            out.append("")
            for kind, heading in (("bad", "Reported"), ("good", "Accepted")):
                ex = r.example(kind)
                if not ex:
                    continue
                out.append(f"{heading} (`{ex['name']}`):" + (" " + " ".join(ex["notes"]) if ex["notes"] else ""))
                out += ["", "```cpp", ex["code"], "```", ""]
            names = defaultdict(list)
            for c in r.cases:
                names[c["kind"]].append(f"`{c['name']}`")
            out.append("All cases: " + "; ".join(f"{k}: {', '.join(v)}" for k, v in sorted(names.items())) + ".")
            out.append("")
    return "\n".join(out).rstrip() + "\n"


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--results", nargs="*", default=[], help="run_spec.py output, to show how many cases hold; DIR=PATH names the spec directory it ran")
    ap.add_argument("-o", "--output", default=str(HERE.parent.parent / "docs" / "reloco-tidy-rules.md"))
    args = ap.parse_args()
    sets = [
        ("Core rules", [Rule(p) for p in sorted((HERE / "core").glob("[A-Z]*.cpp"), key=order)]),
        ("Library rules", [Rule(p) for p in sorted((HERE / "library").glob("[A-Z]*.cpp"), key=order)]),
    ]
    Path(args.output).write_text(render(sets, results(args.results)))
    print(f"wrote {args.output}: {sum(len(r) for _, r in sets)} rules")


def order(p: Path):
    m = re.match(r"([A-Z])(\d+)", p.stem)
    return (m.group(1), int(m.group(2))) if m else (p.stem, 0)


if __name__ == "__main__":
    main()
