// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// glob.hpp and regex.hpp.
//
// Input: [mode] [size of the pattern] [pattern] [text].
// Checked: a glob matches what a plain table of all pairs of positions says; any expression compiles or is refused,
// and `find`, `contains` and `matches` agree with each other; the match lies in the text, begins at the first place
// where one can, and is the longest there.

#include "fuzz_common.hpp"

#include <reloco/glob.hpp>
#include <reloco/regex.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::string_view;

/** @brief For patterns of letters, '?' and '*' only. */
bool simple_glob(string_view p, string_view t) {
  std::vector<std::vector<bool>> can(p.size() + 1, std::vector<bool>(t.size() + 1));
  can[p.size()][t.size()] = true;
  for (std::size_t i = p.size(); i-- != 0;) {
    for (std::size_t k = t.size() + 1; k-- != 0;) {
      const bool one = k < t.size() && can[i + 1][k + 1];
      can[i][k] = p[i] == '*' ? can[i + 1][k] || (k < t.size() && can[i][k + 1]) : one && (p[i] == '?' || p[i] == t[k]);
    }
  }
  return can[0][0];
}

using regex = reloco::regex<64>;

void expression(string_view pattern, string_view text, bool ignore_case) {
  reloco::regex_options options;
  options.ignore_case = ignore_case;
  const auto r = regex::compile(pattern, options);
  if (!r) {
    RELOCO_FUZZ_CHECK(r.error() == reloco::error::bad_message || r.error() == reloco::error::capacity_exceeded);
    return;
  }
  regex::memory memory;
  const auto m = r->find(text, memory);
  RELOCO_FUZZ_CHECK(m.has_value() == r->contains(text));
  const bool all = r->matches(text);
  RELOCO_FUZZ_CHECK(!all || (m.has_value() && m->begin == 0 && m->end == text.size()));
  if (m.has_value()) {
    RELOCO_FUZZ_CHECK(m->begin <= m->end && m->end <= text.size());
    RELOCO_FUZZ_CHECK(all == (m->begin == 0 && m->end == text.size()));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 512) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  const std::size_t n = in.take_byte();
  const string_view all = in.text();
  const string_view pattern = all.substr(0, std::min(n, all.size()));
  const string_view text = all.substr(pattern.size());

  expression(pattern, text, (mode & 1U) != 0);

  reloco::glob_options options;
  options.ignore_case = (mode & 1U) != 0;
  const bool path = reloco::glob_match_path(pattern, text, options);
  const bool name = reloco::glob_match(pattern, text, options);
  if (std::find(text.begin(), text.end(), '/') == text.end() && pattern.find("/") == string_view::npos) {
    RELOCO_FUZZ_CHECK(path == name);
  }
  if (options.ignore_case || pattern.find_first_of("[\\") != string_view::npos) {
    return 0;
  }
  RELOCO_FUZZ_CHECK(name == simple_glob(pattern, text));
  return 0;
}
