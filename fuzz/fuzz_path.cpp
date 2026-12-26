// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// path.hpp on any bytes, compared with a model that splits at '/' into a list of names.
//
// Input: [size of the first path] first second. Checked: components from the front, from the back and from both ends;
// equality; `parent`, `file_name`, `file_stem` and `extension`; `strip_prefix`, `starts_with` and `ends_with`; `join`,
// `pop`, `with_file_name`, `with_extension`; and `try_normalize`, whose result is its own normal form.

#include "fuzz_common.hpp"

#include <reloco/path.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using reloco::path_component;
using reloco::path_components;
using reloco::path_view;
using reloco::string_view;
using names = std::vector<std::string>;

string_view view(const std::string &s) { return string_view(s.data(), s.size()); }
std::string copy(string_view s) { return std::string(s.begin(), s.end()); }

names model(const std::string &text) {
  names all;
  if (!text.empty() && text[0] == '/') {
    all.push_back("/");
  }
  for (std::size_t at = 0; at <= text.size();) {
    const std::size_t end = std::min(text.find('/', at), text.size());
    const std::string name = text.substr(at, end - at);
    if (!name.empty() && (name != "." || at == 0)) {
      all.push_back(name);
    }
    at = end + 1;
  }
  return all;
}

names forward(path_view p) {
  names all;
  for (const path_component c : p.components()) {
    all.push_back(copy(c.text));
  }
  return all;
}

bool plain(const std::string &name) { return name != "/" && name != "." && name != ".."; }

void check_one(const std::string &text) {
  const path_view p(view(text));
  const names all = model(text);
  RELOCO_FUZZ_CHECK(forward(p) == all);

  names back;
  path_components c = p.components();
  while (const auto n = c.next_back()) {
    back.push_back(copy(n->text));
  }
  std::reverse(back.begin(), back.end());
  RELOCO_FUZZ_CHECK(back == all);

  names front;
  back.clear();
  path_components both = p.components();
  for (bool first = true;; first = !first) {
    RELOCO_FUZZ_CHECK(forward(path_view(both.rest())) == names(all.begin() + static_cast<std::ptrdiff_t>(front.size()),
                                                               all.end() - static_cast<std::ptrdiff_t>(back.size())));
    const auto n = first ? both.next() : both.next_back();
    if (!n.has_value()) {
      break;
    }
    (first ? front : back).push_back(copy(n->text));
  }
  RELOCO_FUZZ_CHECK(front.size() + back.size() == all.size());

  RELOCO_FUZZ_CHECK(p.is_absolute() == (!all.empty() && all[0] == "/"));
  const auto up = p.parent();
  RELOCO_FUZZ_CHECK(up.has_value() == (!all.empty() && all.back() != "/"));
  if (up.has_value()) {
    RELOCO_FUZZ_CHECK(forward(*up) == names(all.begin(), all.end() - 1));
  }
  const auto name = p.file_name();
  RELOCO_FUZZ_CHECK(name.has_value() == (!all.empty() && plain(all.back())));
  if (name.has_value()) {
    RELOCO_FUZZ_CHECK(copy(*name) == all.back());
    const std::size_t dot = all.back().rfind('.');
    const bool has = dot != std::string::npos && dot != 0;
    RELOCO_FUZZ_CHECK(copy(*p.file_stem()) == (has ? all.back().substr(0, dot) : all.back()));
    RELOCO_FUZZ_CHECK(p.extension().has_value() == has);
    if (has) {
      RELOCO_FUZZ_CHECK(copy(*p.extension()) == all.back().substr(dot + 1));
    }
  }

  names normal;
  bool above = false;
  for (const std::string &n : all) {
    if (n == ".." && (normal.empty() || normal.back() == "/")) {
      above = true;
      break;
    }
    if (n == "..") {
      normal.pop_back();
    } else if (n != ".") {
      normal.push_back(n);
    }
  }
  const auto normalized = p.try_normalize();
  RELOCO_FUZZ_CHECK(normalized.has_value() == !above);
  if (normalized) {
    RELOCO_FUZZ_CHECK(forward(normalized->view()) == normal);
    const auto twice = normalized->view().try_normalize();
    RELOCO_FUZZ_CHECK_OK(twice);
    RELOCO_FUZZ_CHECK(twice->view().text() == normalized->view().text());
  } else {
    RELOCO_FUZZ_CHECK(normalized.error() == reloco::error::invalid_argument);
  }
}

void check_two(const std::string &a, const std::string &b) {
  const path_view p(view(a));
  const path_view q(view(b));
  const names x = model(a);
  const names y = model(b);
  RELOCO_FUZZ_CHECK((p == q) == (x == y));
  const bool prefix = y.size() <= x.size() && std::equal(y.begin(), y.end(), x.begin());
  RELOCO_FUZZ_CHECK(p.starts_with(q) == prefix);
  const auto rest = p.strip_prefix(q);
  RELOCO_FUZZ_CHECK(rest.has_value() == prefix);
  if (prefix) {
    RELOCO_FUZZ_CHECK(forward(*rest) == names(x.begin() + static_cast<std::ptrdiff_t>(y.size()), x.end()));
  }
  RELOCO_FUZZ_CHECK(p.ends_with(q) == (y.size() <= x.size() && std::equal(y.rbegin(), y.rend(), x.rbegin())));

  const auto joined = p.join(q);
  RELOCO_FUZZ_CHECK_OK(joined);
  names both = q.is_absolute() ? names() : x;
  for (const std::string &n : y) {
    if (n != "." || both.empty()) {
      both.push_back(n);
    }
  }
  RELOCO_FUZZ_CHECK(forward(joined->view()) == both);
  check_one(copy(joined->view().text()));

  const auto extended = p.with_extension(view(b));
  RELOCO_FUZZ_CHECK(extended.has_value() == (b.find('/') == std::string::npos));
  if (extended && p.file_name().has_value()) {
    names changed = x;
    changed.back() = copy(*p.file_stem()) + (b.empty() ? "" : "." + b);
    if (changed.back() == "." && changed.size() > 1) {
      changed.pop_back(); // "a/..x" without its extension is "a/.", which is "a"
    }
    RELOCO_FUZZ_CHECK(forward(extended->view()) == changed);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::size_t first = in.take_byte();
  const std::string all = copy(in.text());
  const std::string a = all.substr(0, first);
  const std::string b = first < all.size() ? all.substr(first) : std::string();
  check_one(a);
  check_one(b);
  check_two(a, b);
  return 0;
}
