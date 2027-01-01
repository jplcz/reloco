// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unicode_graphemes.hpp
 * @brief What people see as one character (a grapheme cluster, Unicode's UAX #29), and how many columns text takes on a
 * terminal. For moving a cursor, deleting, counting, cutting off and lining up.
 *
 * @code
 * for (const string_view g : reloco::graphemes(text)) draw(g);             // a flag, a family, or an e with an accent
 * cursor = reloco::next_grapheme(text, cursor);                           // where the one that begins here ends
 * cursor = reloco::previous_grapheme(text, cursor);
 * auto label = reloco::first_columns(name, 12);                           // as much as fits into 12 columns
 * pad(12 - reloco::text_columns(label));
 * @endcode
 *
 * - Text is UTF-8; a byte that is not valid is a character of its own. Nothing is allocated.
 * - For text that comes in pieces, or not in UTF-8, `grapheme_breaker` takes code points one by one.
 * - Columns are those of East Asian Width: 2 for Chinese, Japanese and Korean characters and emoji, 0 for marks that go
 *   on top of others, and 1 for the rest. A character takes as many as its widest part. Terminals do not agree about
 *   some emoji.
 * - The tables, of 12 and 8 KB, are of Unicode 17.0, and only in programs that use them.
 */

#include "detail/unicode_grapheme_table.hpp"
#include "detail/unicode_table.hpp"
#include "lifetime.hpp"
#include "string_view.hpp"
#include "utf.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail {

/** @brief `Grapheme_Cluster_Break`, in the order of the table. */
enum class unicode_grapheme_class : std::uint8_t {
  other,
  carriage_return,
  line_feed,
  control,
  extend,
  joiner,
  regional,
  prepend,
  spacing_mark,
  hangul_l,
  hangul_v,
  hangul_t,
  hangul_lv,
  hangul_lvt,
};

/** @brief What the rules ask about a code point. */
struct grapheme_part {
  unicode_grapheme_class kind{unicode_grapheme_class::other};
  bool consonant{false}; ///< Of a script in which some join.
  bool linker{false};    ///< What joins two of these.
  bool between{false};   ///< May stand between these.
  bool picture{false};

  [[nodiscard]] static constexpr grapheme_part of(char32_t cp) noexcept {
    const unsigned v = unicode_value<unicode_grapheme_table>(cp);
    const unsigned extra = v >> 4U;
    return {static_cast<unicode_grapheme_class>(v & 15U), extra == 1, extra == 3, extra == 2 || extra == 3, extra == 4};
  }
  [[nodiscard]] constexpr bool is_control() const noexcept {
    return kind == unicode_grapheme_class::carriage_return || kind == unicode_grapheme_class::line_feed ||
           kind == unicode_grapheme_class::control;
  }
};

/** @brief Whether two neighbours are one character, as far as these two alone tell (GB3 to GB9b). */
[[nodiscard]] constexpr bool grapheme_joins(const grapheme_part &a, const grapheme_part &b) noexcept {
  using c = unicode_grapheme_class;
  if (a.is_control() || b.is_control()) {
    return a.kind == c::carriage_return && b.kind == c::line_feed;
  }
  if (b.kind == c::extend || b.kind == c::joiner || b.kind == c::spacing_mark || a.kind == c::prepend) {
    return true;
  }
  if (a.kind == c::hangul_l) {
    return b.kind == c::hangul_l || b.kind == c::hangul_v || b.kind == c::hangul_lv || b.kind == c::hangul_lvt;
  }
  if (a.kind == c::hangul_lv || a.kind == c::hangul_v) {
    return b.kind == c::hangul_v || b.kind == c::hangul_t;
  }
  return (a.kind == c::hangul_lvt || a.kind == c::hangul_t) && b.kind == c::hangul_t;
}
/** @brief Whether they may be one, depending on what comes before them (GB9c to GB13). */
[[nodiscard]] constexpr bool grapheme_may_join(const grapheme_part &a, const grapheme_part &b) noexcept {
  using c = unicode_grapheme_class;
  return grapheme_joins(a, b) || (a.between && b.consonant) || (a.kind == c::joiner && b.picture) ||
         (a.kind == c::regional && b.kind == c::regional);
}

/** @brief The code point that ends before @p end, which is not 0. */
[[nodiscard]] constexpr utf_decoded decode_utf8_before(string_view text, std::size_t end) noexcept {
  std::size_t back = 1;
  while (back < 4 && back < end && (static_cast<unsigned char>(text[end - back]) & 0xC0U) == 0x80U) {
    ++back;
  }
  const string_view before = text.substr(0, end);
  if (const utf_decoded d = reloco::decode_utf8(before, end - back); d.length == back) {
    return d;
  }
  return reloco::decode_utf8(before, end - 1U); // not valid, so it stands alone
}

} // namespace detail

/** @brief Finds where characters end, in code points that come one after the other. */
class grapheme_breaker {
public:
  constexpr grapheme_breaker() noexcept = default;

  /** @brief Whether a new character begins with @p cp, the next code point. True for the first one. */
  [[nodiscard]] constexpr bool next(char32_t cp) noexcept {
    using c = detail::unicode_grapheme_class;
    const auto now = detail::grapheme_part::of(cp);
    const bool joins = !first_ && (detail::grapheme_joins(last_, now) || (now.consonant && linked_) ||
                                   (now.picture && last_.kind == c::joiner && picture_) ||
                                   (now.kind == c::regional && last_.kind == c::regional && odd_));
    // A consonant, and after it only what may stand between two, with a linker among it.
    linked_ = after_consonant_ && now.between && (linked_ || now.linker);
    after_consonant_ = now.consonant || (after_consonant_ && now.between);
    // A picture, and after it only marks, and then a joiner.
    picture_ = now.picture || (picture_ && last_.kind != c::joiner && (now.kind == c::extend || now.kind == c::joiner));
    odd_ = now.kind == c::regional && !(joins && odd_);
    last_ = now;
    first_ = false;
    return !joins;
  }

private:
  detail::grapheme_part last_{};
  bool first_{true};
  bool after_consonant_{false};
  bool linked_{false};
  bool picture_{false};
  bool odd_{false}; // the last one is a regional indicator that has none before it to join with
};

/** @brief Where the character ends that begins at @p from; the end of the text if there is none. */
[[nodiscard]] constexpr std::size_t next_grapheme(string_view text, std::size_t from) noexcept {
  grapheme_breaker breaker;
  std::size_t at = from;
  while (at < text.size()) {
    const utf_decoded d = decode_utf8(text, at);
    if (breaker.next(d.code_point) && at != from) {
      return at;
    }
    at += d.length;
  }
  return text.size();
}

/** @brief Where the character begins that ends at @p end, a place between two or the end of the text; 0 if there is
 * none. */
[[nodiscard]] constexpr std::size_t previous_grapheme(string_view text, std::size_t end) noexcept {
  std::size_t from = end < text.size() ? end : text.size();
  const std::size_t stop = from;
  if (stop == 0) {
    return 0;
  }
  // Back to where one begins whatever comes before; from there on, forwards.
  utf_decoded now = detail::decode_utf8_before(text, from);
  from -= now.length;
  while (from != 0) {
    const utf_decoded before = detail::decode_utf8_before(text, from);
    if (!detail::grapheme_may_join(detail::grapheme_part::of(before.code_point),
                                   detail::grapheme_part::of(now.code_point))) {
      break;
    }
    from -= before.length;
    now = before;
  }
  for (const string_view part = text.substr(0, stop);;) {
    const std::size_t next = next_grapheme(part, from);
    if (next >= stop) {
      return from;
    }
    from = next;
  }
}

/** @brief The characters of a text, for a loop. */
class RELOCO_POINTER graphemes {
public:
  class RELOCO_POINTER iterator {
  public:
    using value_type = string_view;
    using difference_type = std::ptrdiff_t;

    constexpr iterator(string_view text RELOCO_LIFETIMEBOUND, std::size_t from) noexcept
        : text_(text), from_(from), end_(next_grapheme(text, from)) {}
    [[nodiscard]] constexpr string_view operator*() const noexcept { return text_.substr(from_, end_ - from_); }
    /** @brief Where it begins in the text. */
    [[nodiscard]] constexpr std::size_t position() const noexcept { return from_; }
    constexpr iterator &operator++() noexcept {
      from_ = end_;
      end_ = next_grapheme(text_, from_);
      return *this;
    }
    [[nodiscard]] constexpr bool operator==(const iterator &o) const noexcept { return from_ == o.from_; }
    [[nodiscard]] constexpr bool operator!=(const iterator &o) const noexcept { return from_ != o.from_; }

  private:
    string_view text_;
    std::size_t from_;
    std::size_t end_;
  };

  constexpr explicit graphemes(string_view text RELOCO_LIFETIMEBOUND) noexcept : text_(text) {}
  [[nodiscard]] constexpr iterator begin() const noexcept { return {text_, 0}; }
  [[nodiscard]] constexpr iterator end() const noexcept { return {text_, text_.size()}; }

private:
  string_view text_;
};

/** @brief How many characters there are. */
[[nodiscard]] constexpr std::size_t grapheme_count(string_view text) noexcept {
  grapheme_breaker breaker;
  std::size_t n = 0;
  for (std::size_t at = 0; at < text.size();) {
    const utf_decoded d = decode_utf8(text, at);
    n += breaker.next(d.code_point) ? 1U : 0U;
    at += d.length;
  }
  return n;
}

/** @brief The columns of a code point that stands alone: 0, 1 or 2. */
[[nodiscard]] constexpr unsigned code_point_columns(char32_t cp) noexcept {
  return detail::unicode_value<detail::unicode_width_table>(cp);
}

/** @brief The columns of one character, @p grapheme. */
[[nodiscard]] constexpr unsigned grapheme_columns(string_view grapheme) noexcept {
  unsigned most = 0;
  bool picture = false;
  bool regional = false;
  for (std::size_t at = 0; at < grapheme.size();) {
    const utf_decoded d = decode_utf8(grapheme, at);
    const auto part = detail::grapheme_part::of(d.code_point);
    unsigned n = code_point_columns(d.code_point);
    if (part.kind == detail::unicode_grapheme_class::regional) { // two of them are a flag
      n = regional ? 2U : 1U;
      regional = true;
    } else if (d.code_point == 0xFE0F && picture) { // to be shown as an emoji
      n = 2;
    }
    picture = part.picture;
    most = n > most ? n : most;
    at += d.length;
  }
  return most;
}

/** @brief The columns of a text without line breaks. */
[[nodiscard]] constexpr std::size_t text_columns(string_view text) noexcept {
  std::size_t n = 0;
  for (const string_view g : graphemes(text)) {
    n += grapheme_columns(g);
  }
  return n;
}

/** @brief The characters at the beginning of @p text that take @p columns at most. */
[[nodiscard]] constexpr string_view first_columns(string_view text RELOCO_LIFETIMEBOUND, std::size_t columns) noexcept {
  std::size_t left = columns;
  std::size_t at = 0;
  for (const string_view g : graphemes(text)) {
    const unsigned n = grapheme_columns(g);
    if (n > left) {
      break;
    }
    left -= n;
    at += g.size();
  }
  return text.substr(0, at);
}

} // namespace reloco
