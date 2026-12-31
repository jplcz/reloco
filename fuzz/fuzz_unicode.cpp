// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The unicode_*.hpp headers, with text that is made of code points from the parts of Unicode that have rules, and of
// bytes that are none: nothing is lost, and what they promise holds.

#include "fuzz_common.hpp"

#include <reloco/unicode_bidi.hpp>
#include <reloco/unicode_graphemes.hpp>
#include <reloco/unicode_lines.hpp>
#include <reloco/unicode_normalize.hpp>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>

namespace {

using reloco::string_view;

/** @brief Two bytes of input for each: one of 256 in a block, or a byte as it is. */
std::string text_of(const std::uint8_t *data, std::size_t size) {
  constexpr char32_t blocks[] = {0x0,    0x300,  0x500,  0x600,  0x900,   0x1100,  0x1160,  0x11A0,
                                 0x1B00, 0x1E00, 0x2000, 0x2300, 0x3000,  0x3040,  0xAC00,  0xD700,
                                 0xFB00, 0xFE00, 0xFF00, 0x1100, 0x1D100, 0x1F100, 0x1F300, 0xE0000};
  std::string s;
  for (std::size_t i = 0; i + 1 < size; i += 2) {
    const std::size_t block = data[i] % 32U;
    if (block >= std::size(blocks)) {
      s += static_cast<char>(data[i + 1]);
      continue;
    }
    const auto units = reloco::encode_utf8(blocks[block] + data[i + 1]);
    s.append(units.view().data(), units.view().size());
  }
  return s;
}

void check_graphemes(string_view text) {
  std::size_t at = 0;
  while (at < text.size()) {
    const std::size_t next = reloco::next_grapheme(text, at);
    RELOCO_FUZZ_CHECK(next > at && next <= text.size() && reloco::previous_grapheme(text, next) == at);
    at = next;
  }
}

void check_lines(string_view text, std::size_t columns) {
  std::size_t at = 0;
  reloco::line_breaker b(text);
  while (const auto next = b.next()) {
    RELOCO_FUZZ_CHECK(next->position > at && next->position <= text.size());
    at = next->position;
  }
  RELOCO_FUZZ_CHECK(at == text.size());
  std::size_t end = 0;
  const reloco::wrapped_lines lines(text, columns);
  for (auto i = lines.begin(); i != lines.end(); ++i) {
    const string_view line = *i;
    RELOCO_FUZZ_CHECK(i.position() >= end);
    RELOCO_FUZZ_CHECK(reloco::text_columns(line) <= columns || reloco::grapheme_count(line) == 1);
    for (; end < i.position(); ++end) {
      RELOCO_FUZZ_CHECK(text[end] == ' ' || (text[end] >= '\t' && text[end] <= '\r')); // all that is left out
    }
    end = i.position() + line.size();
  }
}

void check_forms(string_view text) {
  using form = reloco::unicode_form;
  const auto c = reloco::try_normalize(text, form::nfc);
  const auto d = reloco::try_normalize(text, form::nfd);
  RELOCO_FUZZ_CHECK(c.has_value() == d.has_value());
  if (!c) {
    return;
  }
  for (const form f : {form::nfc, form::nfd, form::nfkc, form::nfkd}) {
    const auto a = reloco::try_normalize(text, f);
    RELOCO_FUZZ_CHECK(a && reloco::unicode_quick_check(a->view(), f) != reloco::unicode_check::no);
    const auto quick = reloco::unicode_quick_check(text, f);
    RELOCO_FUZZ_CHECK(quick == reloco::unicode_check::maybe ||
                      (quick == reloco::unicode_check::yes) == (a->view() == text));
    for (const string_view other : {a->view(), c->view(), d->view()}) { // all of them mean the same
      const auto again = reloco::try_normalize(other, f);
      RELOCO_FUZZ_CHECK(again && again->view() == a->view());
    }
  }
}

void check_order(string_view text, std::uint8_t how) {
  const auto p = reloco::bidi_paragraph::try_create(text, static_cast<reloco::bidi_direction>(how % 3U));
  RELOCO_FUZZ_CHECK(p && p->size() <= text.size() && (p->size() != 0 || text.empty()));
  RELOCO_FUZZ_CHECK(p->levels().size() == p->size());
  const auto runs = p->try_line(0, p->size());
  RELOCO_FUZZ_CHECK(runs);
  std::string seen(p->size(), '\0');
  for (const reloco::bidi_run &r : *runs) {
    RELOCO_FUZZ_CHECK(r.size != 0 && r.position <= p->size() && r.size <= p->size() - r.position && r.level <= 127);
    for (std::size_t i = 0; i < r.size; ++i) {
      RELOCO_FUZZ_CHECK(seen[r.position + i]++ == 0);
    }
  }
  RELOCO_FUZZ_CHECK(seen.find('\0') == std::string::npos); // each byte is shown once
  reloco::string out;
  RELOCO_FUZZ_CHECK(p->try_visual_line(out, 0, p->size()));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size < 1) {
    return 0;
  }
  const std::string s = text_of(data + 1, size - 1);
  const string_view text(s.data(), s.size());
  check_graphemes(text);
  check_lines(text, data[0] % 20U);
  check_forms(text);
  check_order(text, data[0]);
  return 0;
}
