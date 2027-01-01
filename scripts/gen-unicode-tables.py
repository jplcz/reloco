#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Jarosław Pelczar
#
# SPDX-License-Identifier: BSD-2-Clause
"""Makes include/reloco/detail/unicode_*_table.hpp from the files of the Unicode Character Database.

    scripts/gen-unicode-tables.py [--data /usr/share/unicode]

The directory is that of Debian's package unicode-data, or an unpacked UCD.zip (with emoji/ next to the other files).
Each table has the different blocks of code points that there are, which block is where, and the same once more for
that list, so a look-up takes three steps. All code points from the end of a table on have the value of the rest.
"""

import argparse
import bz2
import pathlib
import re
import subprocess

ROOT = pathlib.Path(__file__).resolve().parent.parent
LAST = 0x110000

NOTICE = """\
// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
// SPDX-FileCopyrightText: 1991-2025 Unicode, Inc.
//
// SPDX-License-Identifier: BSD-2-Clause AND Unicode-3.0

// Made by scripts/gen-unicode-tables.py from the data files of Unicode {version}; do not edit. For the data:
//
// UNICODE LICENSE V3, COPYRIGHT AND PERMISSION NOTICE, Copyright (c) 1991-2025 Unicode, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of data files and any associated
// documentation (the "Data Files") or software and any associated documentation (the "Software") to deal in the Data
// Files or Software without restriction, including without limitation the rights to use, copy, modify, merge, publish,
// distribute, and/or sell copies of the Data Files or Software, and to permit persons to whom the Data Files or
// Software are furnished to do so, provided that either (a) this copyright and permission notice appear with all copies
// of the Data Files or Software, or (b) this copyright and permission notice appear in associated Documentation.
//
// THE DATA FILES AND SOFTWARE ARE PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT
// LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF THIRD PARTY
// RIGHTS. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY
// SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS,
// WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE
// OR PERFORMANCE OF THE DATA FILES OR SOFTWARE.
//
// Except as contained in this notice, the name of a copyright holder shall not be used in advertising or otherwise to
// promote the sale, use or other dealings in these Data Files or Software without prior written authorization of the
// copyright holder.

#pragma once
"""


class Data:
    """The files, and what they say about each code point."""

    def __init__(self, path):
        self.path = path
        first = (path / "LineBreak.txt").read_text(encoding="utf-8").split("\n", 1)[0]
        self.version = re.search(r"-(\d+\.\d+)\.\d+", first).group(1)

    def rows(self, name):
        """The fields of each line, without comments; the first one as a range."""
        for line in (self.path / name).read_text(encoding="utf-8").splitlines():
            line = line.split("#", 1)[0].strip()
            if line:
                fields = [f.strip() for f in line.split(";")]
                ends = fields[0].split("..")
                yield range(int(ends[0], 16), int(ends[-1], 16) + 1), fields[1:]

    def spread(self, name, default, value=lambda f: f[0]):
        """A value for every code point; `value` gives None for lines about something else."""
        out = [default] * LAST
        for points, fields in self.rows(name):
            v = value(fields)
            if v is not None:
                for p in points:
                    out[p] = v
        return out

    def categories(self):
        return self.spread("extracted/DerivedGeneralCategory.txt", "Cn")


def split(values, bits):
    """Blocks of 2^bits values: which one each is, and the contents of those that differ."""
    size = 1 << bits
    blocks, contents, known = [], [], {}
    for at in range(0, len(values), size):
        block = tuple(values[at : at + size])
        block += (block[-1],) * (size - len(block))
        if block not in known:
            known[block] = len(known)
            contents.extend(block)
        blocks.append(known[block])
    return blocks, contents


def width_of(numbers):
    return 1 if max(numbers) < 256 else 2


def type_of(numbers):
    return "std::uint8_t" if width_of(numbers) == 1 else "std::uint16_t"


def rows(what, numbers):
    listed = ", ".join(str(n) for n in numbers)
    return f"  static constexpr array<{type_of(numbers)}, {len(numbers)}> {what}{{{listed}}};\n"


def table(name, values, brief):
    """A table in three steps, of the size that takes the least memory."""
    rest = max(set(values), key=values.count)
    end = LAST
    while values[end - 1] == rest:
        end -= 1
    best = None
    for low in range(3, 8):
        middle, bottom = split(values[:end] + [rest] * (-end % (1 << low)), low)
        for high in range(2, 8):
            top, blocks = split(middle, high)
            cost = len(top) * width_of(top) + len(blocks) * width_of(blocks) + len(bottom) * width_of(bottom)
            if best is None or cost < best[0]:
                best = (cost, low, high, top, blocks, bottom, len(middle) << low)
    cost, low, high, top, blocks, bottom, size = best
    # Padding in the middle repeats its last block, so points up to the end of the top may be looked up.
    print(f"{name}: {cost} bytes")

    return (
        f"\n/** @brief {brief} {cost} bytes. */\nstruct {name} {{\n"
        f"  static constexpr unsigned low_bits = {low};\n  static constexpr unsigned middle_bits = {high};\n"
        f"  static constexpr char32_t end = {size:#x};\n"
        f"  static constexpr {type_of(values)} rest = {rest};\n"
        + rows("top", top) + rows("middle", blocks) + rows("values", bottom) + "};\n"
    )


def write(data, name, brief, body):
    path = ROOT / "include/reloco/detail" / name
    path.write_text(
        NOTICE.format(version=data.version)
        + f"""
/** @file {name}
 * @brief {brief}
 */

#include "../array.hpp"
#include "unicode_table.hpp"

#include <cstdint>

namespace reloco::detail {{
"""
        + body
        + "\n} // namespace reloco::detail\n",
        encoding="utf-8",
    )
    subprocess.run(["clang-format-24", "-i", str(path)], check=True)


# ---- grapheme clusters and widths ------------------------------------------------------------------------------------

GRAPHEME = ["Other", "CR", "LF", "Control", "Extend", "ZWJ", "Regional_Indicator", "Prepend", "SpacingMark", "L", "V",
            "T", "LV", "LVT"]  # as unicode_grapheme_class


def graphemes(data):
    kinds = data.spread("auxiliary/GraphemeBreakProperty.txt", "Other")
    conjuncts = data.spread("DerivedCoreProperties.txt", "None", lambda f: f[1] if f[0] == "InCB" else None)
    pictures = data.spread("emoji/emoji-data.txt", False, lambda f: True if f[0] == "Extended_Pictographic" else None)
    conjunct = {"None": 0, "Consonant": 1, "Extend": 2, "Linker": 3}
    values = []
    for p in range(LAST):
        assert not (pictures[p] and conjuncts[p] != "None")
        extra = 4 if pictures[p] else conjunct[conjuncts[p]]
        values.append(GRAPHEME.index(kinds[p]) | extra << 4)

    category = data.categories()
    east = data.spread("EastAsianWidth.txt", "N")
    width = []
    for p in range(LAST):
        zero = category[p] in ("Mn", "Me", "Cc", "Zl", "Zp") or (category[p] == "Cf" and p != 0xAD)
        zero = zero or kinds[p] in ("V", "T")
        wide = east[p] in "WF" or 0x20000 <= p < 0x3FFFE
        width.append(0 if zero else 2 if wide else 1)
    write(data, "unicode_grapheme_table.hpp", "How code points join into characters, and how wide they are.",
          table("unicode_grapheme_table", values,
                "A class of `Grapheme_Cluster_Break` in the low 4 bits; above, 1 to 3 for `InCB` (consonant, extend, "
                "linker), and 4 for `Extended_Pictographic`.")
          + table("unicode_width_table", width, "How many columns a code point takes on a terminal: 0 to 2."))


# ---- line breaks -----------------------------------------------------------------------------------------------------

LINE = ["AL", "BK", "CR", "LF", "NL", "SP", "ZW", "WJ", "GL", "CM", "ZWJ", "CL", "CP", "EX", "SY", "IS", "OP", "QU",
        "QU_Pi", "QU_Pf", "NS", "B2", "CB", "HY", "HH", "BA", "BB", "HL", "IN", "NU", "PO", "PR", "ID", "ID_picture",
        "EB", "EM", "JL", "JV", "JT", "H2", "H3", "RI", "AP", "AK", "AS", "VF", "VI", "AL_circle", "AL_picture"]  # as line_class


def lines(data):
    classes = data.spread("LineBreak.txt", "XX")
    category = data.categories()
    east = data.spread("EastAsianWidth.txt", "N")
    pictures = data.spread("emoji/emoji-data.txt", False, lambda f: True if f[0] == "Extended_Pictographic" else None)
    values = []
    for p in range(LAST):
        c = classes[p]
        if c in ("AI", "SG", "XX"):  # LB1
            c = "AL"
        elif c == "SA":
            c = "CM" if category[p] in ("Mn", "Mc") else "AL"
        elif c == "CJ":
            c = "NS"
        elif c == "QU" and category[p] in ("Pi", "Pf"):
            c = "QU_" + category[p]
        if p == 0x25CC:
            c = "AL_circle"
        if pictures[p] and category[p] == "Cn":
            c = {"ID": "ID_picture", "AL": "AL_picture"}[c]
        values.append(LINE.index(c) | (64 if east[p] in "FWH" else 0))
    write(data, "unicode_line_table.hpp", "Where lines may end.",
          table("unicode_line_table", values,
                "The class of `Line_Break` after LB1 in the low 6 bits, in the order of `line_class`; 64 is added for "
                "East Asian ones."))


# ---- normalization ---------------------------------------------------------------------------------------------------

HANGUL = range(0xAC00, 0xD7A4)  # made of others by a rule, so not in the tables


def decompositions(data):
    """For each code point that has one: all of it, canonical and for compatibility."""
    raw = {}
    for points, fields in data.rows("UnicodeData.txt"):
        if fields[4]:
            words = fields[4].split()
            raw[points[0]] = (words[0].startswith("<"), [int(w, 16) for w in words if not w.startswith("<")])

    def full(p, compatible):
        if p not in raw or (raw[p][0] and not compatible):
            return [p]
        return [q for part in raw[p][1] for q in full(part, compatible)]

    canonical = {p: full(p, False) for p, (other, _) in raw.items() if not other}
    compatible = {p: full(p, True) for p in raw if full(p, True) != canonical.get(p, [p])}
    pairs = {p: tuple(m) for p, (other, m) in raw.items() if not other and len(m) == 2}
    return canonical, compatible, pairs


def normal_forms(data):
    order = data.spread("extracted/DerivedCombiningClass.txt", 0, lambda f: int(f[0]))
    check = data.spread("DerivedNormalizationProps.txt", 0,
                        lambda f: {"N": 2, "M": 1}[f[1]] if f[0] == "NFC_QC" else None)
    excluded = data.spread("DerivedNormalizationProps.txt", False,
                           lambda f: True if f[0] == "Full_Composition_Exclusion" else None)
    classes = sorted(set(order))
    assert len(classes) <= 64 and classes[0] == 0
    marks = [classes.index(order[p]) | check[p] << 6 for p in range(LAST)]

    canonical, compatible, pairs = decompositions(data)
    texts, places = [0], {}

    def place(points):
        key = tuple(points)
        if key not in places:
            units = "".join(chr(p) for p in points).encode("utf-16-le")
            places[key] = len(texts)
            texts.append(len(units) // 2)
            texts.extend(int.from_bytes(units[i : i + 2], "little") for i in range(0, len(units), 2))
        return places[key]

    # A mapping has to begin with all marks of the same order, for what `marks` says to be true of it.
    first = [place(canonical[p]) if p in canonical else 0 for p in range(LAST)]
    second = [place(compatible[p]) if p in compatible else 0 for p in range(LAST)]
    joined = sorted((pair, p) for p, pair in pairs.items() if not excluded[p])
    listed = ", ".join(f"unicode_pair{{{a:#x}, {b:#x}, {p:#x}}}" for (a, b), p in joined)
    print(f"unicode_texts: {2 * len(texts)} bytes, unicode_pairs: {12 * len(joined)} bytes")
    write(data, "unicode_normal_table.hpp", "What code points are made of, and what they become together.",
          table("unicode_mark_table", marks,
                "In the low 6 bits, which of `orders` is the `Canonical_Combining_Class`; above, 1 if it may join with "
                "what comes before it, and 2 if NFC does not have it.")
          + table("unicode_canonical_table", first, "Where in `unicode_texts` the canonical decomposition is; 0: none.")
          + table("unicode_compatible_table", second,
                  "Where that for compatibility is, if it is another one; 0: none.")
          + "\n/** @brief Decompositions in UTF-16, each after its size. */\nstruct unicode_texts {\n"
          + rows("values", texts) + rows("orders", classes + [0] * (64 - len(classes)))
          + "};\n\n/** @brief Two code points that become one. */\nstruct unicode_pair {\n  char32_t first;\n"
          + "  char32_t second;\n  char32_t both;\n};\n/** @brief All of them, in order. */\n"
          + f"struct unicode_pairs {{\n  static constexpr array<unicode_pair, {len(joined)}> values{{{listed}}};\n}};\n")


# ---- right to left ---------------------------------------------------------------------------------------------------

BIDI = ["L", "R", "AL", "EN", "ES", "ET", "AN", "CS", "NSM", "BN", "B", "S", "WS", "ON", "LRE", "LRO", "RLE", "RLO",
        "PDF", "LRI", "RLI", "FSI", "PDI"]  # as bidi_class
BIDI_LONG = {"Left_To_Right": "L", "Right_To_Left": "R", "Arabic_Letter": "AL", "European_Terminator": "ET"}


def bidi(data):
    name = "extracted/DerivedBidiClass.txt"
    classes = ["L"] * LAST
    for line in (data.path / name).read_text(encoding="utf-8").splitlines():
        if line.startswith("# @missing:"):  # code points that are not assigned yet; a later line wins
            points, value = line.split(":", 1)[1].split(";")
            first, last = (int(x, 16) for x in points.strip().split(".."))
            classes[first : last + 1] = [BIDI_LONG[value.strip()]] * (last + 1 - first)
    for points, fields in data.rows(name):
        for p in points:
            classes[p] = fields[0]
    values = [BIDI.index(c) for c in classes]

    same = {p[0]: int(f[4], 16) for p, f in data.rows("UnicodeData.txt") if re.fullmatch("[0-9A-F]+", f[4])}
    brackets = []
    for points, (other, kind) in data.rows("BidiBrackets.txt"):
        p = points[0]
        values[p] |= {"o": 32, "c": 64}[kind]
        opening = p if kind == "o" else int(other, 16)
        brackets.append((p, same.get(opening, opening)))
    mirrored = [(points[0], int(f[0], 16)) for points, f in data.rows("BidiMirroring.txt")]

    def pairs(what, listed):
        listed.sort()
        body = ", ".join(f"unicode_twin{{{a:#x}, {b:#x}}}" for a, b in listed)
        assert max(max(x) for x in listed) < 0x10000
        return f"  static constexpr array<unicode_twin, {len(listed)}> {what}{{{body}}};\n"

    write(data, "unicode_bidi_table.hpp", "Which way code points are written.",
          table("unicode_bidi_table", values,
                "`Bidi_Class` in the low 5 bits, in the order of `bidi_class`; 32 is added for opening brackets, and 64 "
                "for closing ones.")
          + "\n/** @brief A code point, and one that goes with it. */\nstruct unicode_twin {\n  std::uint16_t first;\n"
          + "  std::uint16_t second;\n};\n/** @brief In order: brackets with what their opening one is, and those that "
          + "look like another one from the other side. */\nstruct unicode_twins {\n"
          + pairs("brackets", brackets) + pairs("mirrored", mirrored) + "};\n")


# ---- what the tests check -------------------------------------------------------------------------------------------


def write_test(data, name, brief, body):
    path = ROOT / "tests" / name
    text = NOTICE.format(version=data.version) + f"\n/** @file {name}\n * @brief {brief}\n */\n\n" + body
    path.write_text(text, encoding="utf-8")
    subprocess.run(["clang-format-24", "-i", str(path)], check=True)


def break_cases(data, name):
    """The lines of a test of breaks: code points, and where text may be parted, as (points, [bool before each])."""
    for line in (data.path / "auxiliary" / name).read_text(encoding="utf-8").splitlines():
        words = line.split("#", 1)[0].split()
        if words:
            yield [int(w, 16) for w in words[1::2]], [w == "\u00f7" for w in words[0::2]]


def packed(cases):
    """Cases as text: code points, with / or space before each, and one line for each case."""
    lines = []
    for points, breaks in cases:
        marks = "".join(("/" if b else " ") + f"{p:X}" for p, b in zip(points, breaks))
        lines.append(f'    "{marks}{"/" if breaks[-1] else " "}\\n"')
    return "\n".join(lines)


def grapheme_tests(data):
    write_test(data, "unicode_grapheme_cases.hpp", "The cases of GraphemeBreakTest.txt: / is where a character begins.",
               "#include <reloco/string_view.hpp>\n\ninline constexpr reloco::string_view grapheme_cases =\n" + packed(break_cases(data, "GraphemeBreakTest.txt"))
               + ";\n")


def line_tests(data):
    """The whole test has 19000 cases and 3 MB: here those of the longest kind, and some of all others."""
    cases = list(break_cases(data, "LineBreakTest.txt"))
    long = [c for c in cases if len(c[0]) > 4]
    short = [c for c in cases if len(c[0]) <= 4]
    write_test(data, "unicode_line_cases.hpp", "Cases of LineBreakTest.txt: / is where a line may end.",
               "#include <reloco/string_view.hpp>\n\ninline constexpr reloco::string_view line_cases =\n"
               + packed(long + short[::23]) + ";\n")


def normal_tests(data):
    """The whole test has 20000 lines: here the first and the last parts, and some of the long lists."""
    chosen, part, n = [], 0, 0
    with bz2.open(data.path / "NormalizationTest.txt.bz2", "rt", encoding="utf-8") as lines_of_test:
        for line in lines_of_test:
            line = line.split("#", 1)[0].strip()
            if line.startswith("@"):
                part = int(line[5:])
            elif line:
                n += 1
                if part in (0, 4, 5) or n % 101 == 0:
                    chosen.append(";".join(line.split(";")[:5]))
    assert sum(len(c) + 1 for c in chosen) < 65000  # as much as compilers take in one string
    write_test(data, "unicode_normal_cases.hpp", "Lines of NormalizationTest.txt: a text, its NFC, NFD, NFKC and NFKD.",
               "#include <reloco/string_view.hpp>\n\ninline constexpr reloco::string_view normal_cases =\n"
               + "\n".join(f'    "{c}\\n"' for c in chosen) + ";\n")


def bidi_tests(data):
    """The whole test has 94000 cases: here those from the beginning, which are about something, and some of the others,
    which are all there is of a kind."""
    lines_of_test = [x for x in (data.path / "BidiCharacterTest.txt").read_text(encoding="utf-8").splitlines()
                     if x and not x.startswith("#")]
    chosen = [c for i, c in enumerate(lines_of_test) if (i < 130 or i % 331 == 0) and len(c) < 700]
    assert sum(len(c) + 1 for c in chosen) < 65000
    write_test(data, "unicode_bidi_cases.hpp",
               "Lines of BidiCharacterTest.txt: text; direction; level of the paragraph; levels; order.",
               "#include <reloco/string_view.hpp>\n\ninline constexpr reloco::string_view bidi_cases =\n"
               + "\n".join(f'    "{c}\\n"' for c in chosen) + ";\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--data", type=pathlib.Path, default=pathlib.Path("/usr/share/unicode"))
    data = Data(parser.parse_args().data)
    graphemes(data)
    grapheme_tests(data)
    lines(data)
    line_tests(data)
    normal_forms(data)
    normal_tests(data)
    bidi(data)
    bidi_tests(data)


if __name__ == "__main__":
    main()
