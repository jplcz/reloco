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
            cost = len(top) * width_of(top) + len(blocks) * width_of(blocks) + len(bottom)
            if best is None or cost < best[0]:
                best = (cost, low, high, top, blocks, bottom, len(middle) << low)
    cost, low, high, top, blocks, bottom, size = best
    # Padding in the middle repeats its last block, so points up to the end of the top may be looked up.
    print(f"{name}: {cost} bytes")

    def rows(what, numbers):
        kind = "std::uint8_t" if width_of(numbers) == 1 else "std::uint16_t"
        listed = ", ".join(str(n) for n in numbers)
        return f"  static constexpr array<{kind}, {len(numbers)}> {what}{{{listed}}};\n"

    return (
        f"\n/** @brief {brief} {cost} bytes. */\nstruct {name} {{\n"
        f"  static constexpr unsigned low_bits = {low};\n  static constexpr unsigned middle_bits = {high};\n"
        f"  static constexpr char32_t end = {size:#x};\n  static constexpr std::uint8_t rest = {rest};\n"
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


# ---- what the tests check -------------------------------------------------------------------------------------------


def write_test(data, name, brief, body):
    path = ROOT / "tests" / name
    text = NOTICE.format(version=data.version) + f"\n/** @file {name}\n * @brief {brief}\n */\n\n" + body
    path.write_text(text, encoding="utf-8")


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


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("--data", type=pathlib.Path, default=pathlib.Path("/usr/share/unicode"))
    data = Data(parser.parse_args().data)
    graphemes(data)
    grapheme_tests(data)
    lines(data)
    line_tests(data)


if __name__ == "__main__":
    main()
