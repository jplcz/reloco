// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// semver.hpp.
//
// Input: a version, a line break, another one, a line break, a requirement.
// Checked: what was parsed is the text again; one of <, == and > holds, and the other way round for the other; a
// requirement of `=` and all three numbers matches what is equal, and `>=a, <=a` the same.

#include "fuzz_common.hpp"

#include <reloco/semver.hpp>

#include <string>

namespace {

using reloco::semantic_version;
using reloco::string_view;

void add(std::string &to, string_view more) {
  for (const char c : more) {
    to += c;
  }
}
std::string text(const semantic_version &v) {
  std::string out = std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
  if (!v.pre.empty()) {
    out += '-';
    add(out, v.pre);
  }
  if (!v.build.empty()) {
    out += '+';
    add(out, v.build);
  }
  return out;
}
bool matches(const std::string &requirement, const semantic_version &v) {
  const auto r = reloco::version_requirement::parse(string_view(requirement));
  RELOCO_FUZZ_CHECK(r.has_value());
  return r->matches(v);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  string_view rest = in.text();
  const auto line = [&rest]() {
    const std::size_t end = rest.find('\n');
    const string_view out = rest.substr(0, end);
    rest = end == string_view::npos ? string_view() : rest.substr(end + 1);
    return out;
  };
  const string_view first = line();
  const auto a = semantic_version::parse(first);
  const auto b = semantic_version::parse(line());
  const auto r = reloco::version_requirement::parse(rest);
  if (!a) {
    return 0;
  }
  const std::string again = text(*a);
  RELOCO_FUZZ_CHECK(string_view(again) == first);
  const std::string exact = "=" + again;
  const std::string both = ">=" + again + ", <=" + again;
  RELOCO_FUZZ_CHECK(*a == *a && matches(exact, *a) && matches(both, *a));
  if (r) {
    (void)r->matches(*a);
  }
  if (b) {
    RELOCO_FUZZ_CHECK((*a < *b) + (*a == *b) + (*a > *b) == 1);
    RELOCO_FUZZ_CHECK((*a < *b) == (*b > *a) && (*a == *b) == (*b == *a));
    RELOCO_FUZZ_CHECK(matches(exact, *b) == (*a == *b) && matches(both, *b) == (*a == *b));
  }
  return 0;
}
