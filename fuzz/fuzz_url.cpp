// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// url.hpp and civil_time.hpp on untrusted text.
//
// Input: [mode] text.
//   mode % 4 == 0: parse the text as a URL. Checked: the parts lie in it, in order, and put together again they are it.
//   mode % 4 == 1: two lines, a base URL and a reference. Checked: what resolves is a URL, and once without dots it
//   resolves to itself. mode % 4 == 2: percent escapes. Checked: decoding what was encoded gives the text back. mode %
//   4 == 3: dates. Checked: what parses is written as a text that parses to the same time.

#include "fuzz_common.hpp"

#include <reloco/civil_time.hpp>
#include <reloco/url.hpp>

#include <string>

namespace {

using reloco::error;
using reloco::string_view;

std::string str(string_view s) { return {s.begin(), s.end()}; }

void check_url(string_view text) {
  const auto u = reloco::url_view::parse(text);
  if (!u) {
    RELOCO_FUZZ_CHECK(u.error() == error::invalid_argument);
    return;
  }
  std::string whole = str(u->scheme()) + "://";
  if (const auto user = u->user_info()) {
    whole += str(*user) + "@";
  }
  whole += str(u->host_and_port()) + str(u->path());
  if (const auto query = u->query()) {
    whole += "?" + str(*query);
  }
  if (const auto fragment = u->fragment()) {
    whole += "#" + str(*fragment);
  }
  RELOCO_FUZZ_CHECK(whole == str(text));
  std::size_t pairs = 0;
  for (const auto &p : u->query_pairs()) {
    pairs += p.name.size() + p.value.size();
  }
  RELOCO_FUZZ_CHECK(pairs <= text.size());
}

void check_resolve(string_view text) {
  const std::size_t line = text.find('\n');
  if (line == string_view::npos) {
    return;
  }
  const auto base = reloco::url_view::parse(text.substr(0, line));
  if (!base) {
    return;
  }
  const auto to = reloco::resolve_url(*base, text.substr(line + 1));
  if (!to) {
    RELOCO_FUZZ_CHECK(to.error() == error::invalid_argument);
    return;
  }
  const auto again = reloco::url_view::parse(to->view());
  RELOCO_FUZZ_CHECK_OK(again);
  // The base's path is kept as it is for `#x` and `?x` (RFC 3986, 5.2.2), and loses its dots when resolved again.
  const auto plain = reloco::resolve_url(*base, to->view());
  RELOCO_FUZZ_CHECK_OK(plain);
  const auto same = reloco::resolve_url(*base, plain->view());
  RELOCO_FUZZ_CHECK_OK(same);
  RELOCO_FUZZ_CHECK(same->view() == plain->view());
}

void check_percent(string_view text) {
  const auto encoded = reloco::percent_encode(text);
  RELOCO_FUZZ_CHECK_OK(encoded);
  const auto decoded = reloco::percent_decode(encoded->view());
  RELOCO_FUZZ_CHECK_OK(decoded);
  RELOCO_FUZZ_CHECK(decoded->view() == text);
  if (const auto d = reloco::percent_decode(text)) {
    RELOCO_FUZZ_CHECK(d->size() <= text.size());
  }
}

void check_date(string_view text) {
  if (const auto t = reloco::civil_time::parse_rfc3339(text)) {
    const auto written = t->to_rfc3339();
    const auto back = reloco::civil_time::parse_rfc3339(written.view());
    RELOCO_FUZZ_CHECK(back && *back == *t);
    const auto parts = reloco::civil_time::from_parts(t->year(), t->month(), t->day(), t->hour(), t->minute(),
                                                      t->second(), t->nanosecond());
    RELOCO_FUZZ_CHECK(parts && *parts == *t);
  }
  if (const auto t = reloco::civil_time::parse_http_date(text)) {
    const auto written = t->to_http_date();
    const auto back = reloco::civil_time::parse_http_date(written.view());
    RELOCO_FUZZ_CHECK(back && *back == *t);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  switch (in.take_byte() % 4) {
  case 0:
    check_url(in.text());
    break;
  case 1:
    check_resolve(in.text());
    break;
  case 2:
    check_percent(in.text());
    break;
  default:
    check_date(in.text());
  }
  return 0;
}
