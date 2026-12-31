// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unicode_normalize.hpp
 * @brief One way to write what can be written in several: Unicode's normalization forms (UAX #15).
 *
 * @code
 * auto name = reloco::try_normalize(typed, reloco::unicode_form::nfc, alloc);  // result<string>
 * if (*name == stored) ...                                             // an e with an accent, or an e and an accent
 * @endcode
 *
 * | Form | Characters with marks | Other ways to write the same |
 * |---|---|---|
 * | `nfc` | in one piece, where there is one | as they are |
 * | `nfd` | taken apart | as they are |
 * | `nfkc` | in one piece | made plain: `ﬁ` becomes `fi`, `²` becomes `2` |
 * | `nfkd` | taken apart | made plain |
 *
 * - `nfc` is the usual one for text that is stored or sent. The two with a k lose something, so they are for comparing
 *   and searching.
 * - Two texts are the same to people if their `nfc` is the same, byte for byte.
 * - Text in ASCII, or that is normalized as it is, is found to be so and copied as a whole. `unicode_quick_check` tells
 *   without memory.
 * - UTF-8, and `invalid_argument` if it is not. The time goes with the length, whatever the text is. The tables take
 *   57 KB, of Unicode 17.0; joining two normalized texts may give one that is not.
 */

#include "array.hpp"
#include "default_allocator.hpp"
#include "detail/unicode_normal_table.hpp"
#include "detail/unicode_table.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "sorting.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "utf.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class unicode_form : std::uint8_t { nfc, nfd, nfkc, nfkd };

/** @brief What a look at each code point tells about a text. */
enum class unicode_check : std::uint8_t {
  yes,   ///< It has this form.
  no,    ///< It has not, or it is not valid.
  maybe, ///< It has to be normalized to see. Rare: only for some marks, and only with `nfc` and `nfkc`.
};

namespace detail {

[[nodiscard]] constexpr bool unicode_composes(unicode_form f) noexcept {
  return f == unicode_form::nfc || f == unicode_form::nfkc;
}
[[nodiscard]] constexpr bool unicode_is_compatible(unicode_form f) noexcept {
  return f == unicode_form::nfkc || f == unicode_form::nfkd;
}

// Hangul syllables are made of two or three others by a rule.
inline constexpr char32_t hangul_first = 0xAC00;
inline constexpr char32_t hangul_l = 0x1100;
inline constexpr char32_t hangul_v = 0x1161;
inline constexpr char32_t hangul_t = 0x11A7; // one before the first
inline constexpr char32_t hangul_ls = 19;
inline constexpr char32_t hangul_vs = 21;
inline constexpr char32_t hangul_ts = 28;
[[nodiscard]] constexpr bool is_hangul_syllable(char32_t cp) noexcept {
  return cp >= hangul_first && cp < hangul_first + hangul_ls * hangul_vs * hangul_ts;
}

/** @brief The order of a mark among those on the same letter; 0 for what is not such a mark. */
[[nodiscard]] constexpr std::uint8_t unicode_order(char32_t cp) noexcept {
  return cp < 0x300 ? std::uint8_t{0} : unicode_texts::orders[unicode_value<unicode_mark_table>(cp) & 63U];
}

/** @brief Where the decomposition of @p cp is, other than of Hangul; 0 if it has none. */
[[nodiscard]] constexpr std::size_t unicode_text_of(char32_t cp, bool compatible) noexcept {
  if (compatible) {
    if (const std::size_t at = unicode_value<unicode_compatible_table>(cp); at != 0) {
      return at;
    }
  }
  return unicode_value<unicode_canonical_table>(cp);
}

/** @brief What @p a and @p b become together, if they do. */
[[nodiscard]] constexpr optional<char32_t> unicode_joined(char32_t a, char32_t b) noexcept {
  if (a >= hangul_l && a < hangul_l + hangul_ls && b >= hangul_v && b < hangul_v + hangul_vs) {
    return hangul_first + ((a - hangul_l) * hangul_vs + (b - hangul_v)) * hangul_ts;
  }
  if (is_hangul_syllable(a) && (a - hangul_first) % hangul_ts == 0 && b > hangul_t && b < hangul_t + hangul_ts) {
    return a + (b - hangul_t);
  }
  const auto &all = unicode_pairs::values;
  std::size_t from = 0;
  std::size_t to = all.size();
  while (from < to) {
    const std::size_t middle = from + (to - from) / 2U;
    const unicode_pair &p = all[middle];
    if (p.first == a && p.second == b) {
      return p.both;
    }
    if (p.first < a || (p.first == a && p.second < b)) {
      from = middle + 1U;
    } else {
      to = middle;
    }
  }
  return nullopt;
}

/** @brief What one code point tells about a text of a form. */
struct unicode_look {
  std::uint8_t order{0};
  unicode_check check{unicode_check::yes};
};
[[nodiscard]] constexpr unicode_look unicode_look_at(char32_t cp, unicode_form form) noexcept {
  if (cp < 0xA0) {
    return {};
  }
  const unsigned v = unicode_value<unicode_mark_table>(cp);
  unicode_look l;
  l.order = unicode_texts::orders[v & 63U];
  const bool compatible = unicode_is_compatible(form);
  if (unicode_composes(form)) {
    l.check = v >> 6U == 0 ? unicode_check::yes : v >> 6U == 1 ? unicode_check::maybe : unicode_check::no;
    if (compatible && unicode_value<unicode_compatible_table>(cp) != 0) {
      l.check = unicode_check::no;
    }
  } else if (is_hangul_syllable(cp) || unicode_text_of(cp, compatible) != 0) {
    l.check = unicode_check::no;
  }
  return l;
}

/** @brief A code point of a part that is normalized: its order, where it was, and what it is, so that numbers sort as
 * the marks should. */
class unicode_mark {
public:
  unicode_mark(char32_t cp, std::size_t place) noexcept
      : v_(std::uint64_t{unicode_order(cp)} << 56U | (std::uint64_t{place} & 0x7'FFFF'FFFFU) << 21U | cp) {}
  [[nodiscard]] char32_t code_point() const noexcept { return static_cast<char32_t>(v_ & 0x1F'FFFFU); }
  [[nodiscard]] std::uint8_t order() const noexcept { return static_cast<std::uint8_t>(v_ >> 56U); }
  [[nodiscard]] friend bool operator<(unicode_mark a, unicode_mark b) noexcept { return a.v_ < b.v_; }

private:
  std::uint64_t v_;
};

/** @brief Normalizes the parts of a text that need it, one by one. */
class unicode_part {
public:
  unicode_part(unicode_form form, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : form_(form), marks_(alloc) {}

  /** @brief Adds a code point, taken apart. */
  [[nodiscard]] result<void> add(char32_t cp) noexcept {
    if (is_hangul_syllable(cp)) {
      const char32_t n = cp - hangul_first;
      RELOCO_RETURN_IF_ERROR(put(hangul_l + n / (hangul_vs * hangul_ts)));
      RELOCO_RETURN_IF_ERROR(put(hangul_v + n / hangul_ts % hangul_vs));
      return n % hangul_ts == 0 ? result<void>() : put(hangul_t + n % hangul_ts);
    }
    const std::size_t at = unicode_text_of(cp, unicode_is_compatible(form_));
    if (at == 0) {
      return put(cp);
    }
    const span<const std::uint16_t> units = unicode_texts::values.as_span().subspan(at + 1U, unicode_texts::values[at]);
    for (std::size_t i = 0; i < units.size();) {
      const utf_decoded d = decode_utf16(units, i);
      RELOCO_RETURN_IF_ERROR(put(d.code_point));
      i += d.length;
    }
    return {};
  }
  /** @brief Puts the marks in order and together with what they are on, and all of it at the end of @p out. */
  [[nodiscard]] result<void> finish(string &out) noexcept {
    const span<unicode_mark> all = span<unicode_mark>(marks_);
    for (std::size_t from = 0; from < all.size();) {
      std::size_t to = from + 1U;
      if (all[from].order() != 0) {
        while (to < all.size() && all[to].order() != 0) {
          ++to;
        }
        all.subspan(from, to - from).sort_unstable();
      }
      from = to;
    }
    std::size_t size = all.size();
    if (unicode_composes(form_)) {
      size = join(all);
    }
    for (const unicode_mark m : all.first(size)) {
      const utf8_encoded units = encode_utf8(m.code_point());
      RELOCO_RETURN_IF_ERROR(out.try_append(units.view()));
    }
    marks_.clear();
    return {};
  }

private:
  [[nodiscard]] result<void> put(char32_t cp) noexcept { return marks_.try_push_back(unicode_mark(cp, marks_.size())); }
  /** @brief Joins what goes together; how many are left. */
  [[nodiscard]] static std::size_t join(span<unicode_mark> all) noexcept {
    optional<std::size_t> starter{};
    std::uint8_t last = 0; // the order of the one before, of those that stay and come after the starter
    std::size_t size = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
      const unicode_mark m = all[i];
      // Nothing in between may have the same order, or be a starter.
      if (starter && (size == *starter + 1U || (last != 0 && last < m.order()))) {
        if (const auto both = unicode_joined(all[*starter].code_point(), m.code_point())) {
          all[*starter] = unicode_mark(*both, 0);
          continue;
        }
      }
      if (m.order() == 0) {
        starter = size;
      }
      last = m.order();
      all[size++] = m;
    }
    return size;
  }

  unicode_form form_;
  vector<unicode_mark> marks_;
};

} // namespace detail

/** @brief Whether @p text has the form, as far as can be told without taking it apart. */
[[nodiscard]] constexpr unicode_check unicode_quick_check(string_view text, unicode_form form) noexcept {
  unicode_check all = unicode_check::yes;
  std::uint8_t last = 0;
  for (std::size_t at = 0; at < text.size();) {
    const utf_decoded d = decode_utf8(text, at);
    const detail::unicode_look l = detail::unicode_look_at(d.code_point, form);
    if (!d.valid || l.check == unicode_check::no || (l.order != 0 && l.order < last)) {
      return unicode_check::no;
    }
    all = l.check == unicode_check::maybe ? unicode_check::maybe : all;
    last = l.order;
    at += d.length;
  }
  return all;
}

/** @brief Puts @p text in this form at the end of @p out. `invalid_argument` if it is not valid UTF-8, or the error of
 * the allocator; then @p out has a part of it. The end of @p out and the beginning of @p text are not joined. */
[[nodiscard]] inline result<void> try_append_normalized(string &out, string_view text, unicode_form form) noexcept {
  detail::unicode_part part(form, out.get_allocator());
  std::size_t copied = 0; // up to here all is in `out`
  std::size_t safe = 0;   // the last place where a part may begin: what comes before does not change what comes after
  std::uint8_t last = 0;
  for (std::size_t at = 0; at < text.size();) {
    utf_decoded d = decode_utf8(text, at);
    if (!d.valid) {
      return reloco::unexpected(error::invalid_argument);
    }
    detail::unicode_look l = detail::unicode_look_at(d.code_point, form);
    if (l.check == unicode_check::yes && (l.order == 0 || l.order >= last)) {
      safe = l.order == 0 ? at : safe;
      last = l.order;
      at += d.length;
      continue;
    }
    // From the last safe place on to the next one.
    RELOCO_RETURN_IF_ERROR(out.try_append(text.substr(copied, safe - copied)));
    for (at = safe; at < text.size(); at += d.length) {
      d = decode_utf8(text, at);
      if (!d.valid) {
        return reloco::unexpected(error::invalid_argument);
      }
      l = detail::unicode_look_at(d.code_point, form);
      if (at != safe && l.order == 0 && l.check == unicode_check::yes) {
        break;
      }
      RELOCO_RETURN_IF_ERROR(part.add(d.code_point));
    }
    RELOCO_RETURN_IF_ERROR(part.finish(out));
    copied = safe = at;
    last = 0;
  }
  return out.try_append(text.substr(copied));
}

/** @brief @p text in this form; see `try_append_normalized`. */
[[nodiscard]] inline result<string>
try_normalize(string_view text, unicode_form form,
              allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
  string out(alloc);
  RELOCO_RETURN_IF_ERROR(out.try_reserve(text.size()));
  RELOCO_RETURN_IF_ERROR(try_append_normalized(out, text, form));
  return out;
}

} // namespace reloco
