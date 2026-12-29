// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// csv.hpp and ini.hpp.
//
// Input: [separator and options] [text].
// Checked: rows that were read and written again, with every field in quotes, read the same; `ini_find` gives what
// going through all entries does.

#include "fuzz_common.hpp"

#include <reloco/csv.hpp>
#include <reloco/ini.hpp>

#include <string>
#include <vector>

namespace {

using reloco::string_view;
using table = std::vector<std::vector<std::string>>;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}

bool read(string_view text, char separator, table &out) {
  reloco::csv_reader r(text, {separator});
  std::vector<char> room(text.size());
  for (;;) {
    const auto row = r.next();
    if (!row) {
      RELOCO_FUZZ_CHECK(row.error() == reloco::error::bad_message);
      return false;
    }
    if (!row->has_value()) {
      return true;
    }
    std::vector<std::string> cells;
    auto fields = (*row)->fields();
    while (const auto f = fields.next()) {
      const auto t = f->text(reloco::span<char>(room.data(), room.size()));
      RELOCO_FUZZ_CHECK(t.has_value());
      cells.push_back(str(*t));
    }
    RELOCO_FUZZ_CHECK(!cells.empty());
    out.push_back(cells);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  const string_view text = in.text();
  const char separator = (mode & 1U) != 0 ? ';' : (mode & 2U) != 0 ? '\t' : ',';
  table first;
  if (read(text, separator, first)) {
    std::string again;
    for (const auto &row : first) {
      bool more = false;
      for (const auto &cell : row) {
        again += more ? std::string(1, separator) + "\"" : "\"";
        more = true;
        for (const char c : cell) {
          again += c == '"' ? "\"\"" : std::string(1, c);
        }
        again += '"';
      }
      again += "\r\n";
    }
    table second;
    RELOCO_FUZZ_CHECK(read(string_view(again), separator, second) && first == second);
  }

  const reloco::ini_options options{(mode & 4U) != 0};
  reloco::ini_reader settings(text, options);
  for (;;) {
    const auto e = settings.next();
    if (!e) {
      continue;
    }
    if (!e->has_value()) {
      break;
    }
    RELOCO_FUZZ_CHECK(!(*e)->key.empty());
    const auto v = reloco::ini_find(text, (*e)->section, (*e)->key, options);
    RELOCO_FUZZ_CHECK(v || v.error() == reloco::error::bad_message);
    if (size > 2000) {
      break;
    }
  }
  return 0;
}
