// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unicode_lines.hpp
 * @brief Where lines of text may end (Unicode's UAX #14), and text cut into lines that fit.
 *
 * @code
 * for (const string_view line : reloco::wrapped_lines(text, 72)) print(line);        // 72 columns at most
 *
 * reloco::line_breaker breaks(text);                                   // to measure the text in another way
 * while (const auto b = breaks.next()) place(text, b->position, b->mandatory);
 * @endcode
 *
 * - A line may end after a space or a hyphen, between Chinese or Japanese characters and so on, but not before a comma,
 *   inside a number, or after an opening bracket. Thai, Lao, Khmer and Burmese do not mark the ends of words, which
 * would need a dictionary: such a text is not cut.
 * - `line_breaker` gives each place where a line may end, and whether it must, as after `\n`. The last one is the end
 * of the text.
 * - `wrapped_lines` gives lines without the spaces and line breaks at their ends. What is too long for a line is cut
 *   between two characters (`unicode_graphemes.hpp`).
 * - UTF-8, a byte that is not valid is taken for a letter. Nothing is allocated. The table has 16 KB, of Unicode 17.0.
 */

#include "detail/unicode_line_table.hpp"
#include "detail/unicode_table.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string_view.hpp"
#include "unicode_graphemes.hpp"
#include "utf.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A place where a line may end. */
struct line_break {
  std::size_t position{0}; ///< The next line begins here.
  bool mandatory{false};
};

namespace detail {

/** @brief `Line_Break`, in the order of the table. Some that the rules tell apart have a class of their own. */
enum class line_class : std::uint8_t {
  letter,
  must,
  carriage_return,
  line_feed,
  next_line,
  space,
  zero_space,
  word_joiner,
  glue,
  mark,
  joiner,
  closing,
  closing_round,
  exclamation,
  slash,
  infix,
  opening,
  quote,
  quote_opening,
  quote_closing,
  no_start,
  dash,
  object,
  hyphen_minus,
  hyphen,
  after,
  before,
  hebrew,
  ellipsis,
  number,
  postfix,
  prefix,
  ideograph,
  picture_to_come,
  emoji_base,
  emoji_modifier,
  jamo_l,
  jamo_v,
  jamo_t,
  hangul_lv,
  hangul_lvt,
  regional,
  aksara_before,
  aksara,
  aksara_start,
  virama_final,
  virama,
  circle,         // U+25CC, a letter that can stand for an aksara
  letter_to_come, // a place for a pictograph that has none yet
  none,           // before the first, and after the last
};

/** @brief A code point with the marks that belong to it (LB9). */
struct line_part {
  line_class kind{line_class::none};
  bool east{false};
  bool joined{false}; ///< It ends with a zero width joiner.
  std::size_t end{0};

  template <typename... Kinds> [[nodiscard]] constexpr bool is(Kinds... kinds) const noexcept {
    return ((kind == kinds) || ...);
  }
  [[nodiscard]] constexpr bool is_break() const noexcept {
    using c = line_class;
    return is(c::must, c::carriage_return, c::line_feed, c::next_line);
  }
  [[nodiscard]] constexpr bool is_quote() const noexcept {
    return is(line_class::quote, line_class::quote_opening, line_class::quote_closing);
  }
  [[nodiscard]] constexpr bool is_letter() const noexcept {
    return is(line_class::letter, line_class::hebrew, line_class::circle, line_class::letter_to_come);
  }
  [[nodiscard]] constexpr bool is_aksara() const noexcept {
    return is(line_class::aksara, line_class::aksara_start, line_class::circle);
  }
  [[nodiscard]] constexpr bool is_hangul() const noexcept {
    using c = line_class;
    return is(c::jamo_l, c::jamo_v, c::jamo_t, c::hangul_lv, c::hangul_lvt);
  }
};

} // namespace detail

/** @brief Finds the places where lines may end, one after the other. */
class RELOCO_POINTER line_breaker {
  using c = detail::line_class;
  using part = detail::line_part;

public:
  constexpr explicit line_breaker(string_view text RELOCO_LIFETIMEBOUND) noexcept : text_(text), next_(read(0)) {}

  /** @brief The next place; the end of the text is the last one, unless there is no text. */
  [[nodiscard]] constexpr optional<line_break> next() noexcept {
    while (next_.kind != c::none) {
      take(next_);
      next_ = read(last_.end);
      if (next_.kind == c::none) {
        return line_break{last_.end, last_.is_break()};
      }
      if (last_.is_break() && !(last_.kind == c::carriage_return && next_.kind == c::line_feed)) { // LB4, LB5
        return line_break{last_.end, true};
      }
      if (!last_.is_break() && may_break()) {
        return line_break{last_.end, false};
      }
    }
    return nullopt;
  }

private:
  /** @brief A number, as far as LB25 goes. */
  enum class number_state : std::uint8_t { none, digits, closed };

  /** @brief The part that begins at @p at. */
  [[nodiscard]] constexpr part read(std::size_t at) const noexcept {
    part p;
    p.end = at;
    if (at >= text_.size()) {
      return p;
    }
    utf_decoded d = decode_utf8(text_, at);
    unsigned v = detail::unicode_value<detail::unicode_line_table>(d.code_point);
    p.kind = static_cast<c>(v & 63U);
    p.east = (v & 64U) != 0;
    p.end += d.length;
    p.joined = p.kind == c::joiner;
    if (p.is(c::mark, c::joiner)) { // nothing before it that it belongs to (LB10)
      p.kind = c::letter;
    }
    if (p.is_break() || p.is(c::space, c::zero_space)) {
      return p;
    }
    while (p.end < text_.size()) {
      d = decode_utf8(text_, p.end);
      v = detail::unicode_value<detail::unicode_line_table>(d.code_point) & 63U;
      if (static_cast<c>(v) != c::mark && static_cast<c>(v) != c::joiner) {
        break;
      }
      p.joined = static_cast<c>(v) == c::joiner;
      p.end += d.length;
    }
    return p;
  }

  /** @brief Goes on to @p p, and notes what later rules ask about what came before. */
  constexpr void take(part p) noexcept {
    before_ = last_;
    last_ = p;
    if (p.kind != c::space) {
      solid_ = p;
      // LB15a: such a quotation mark opens something.
      opens_ = p.kind == c::quote_opening &&
               (starts_line(before_) || before_.is_quote() || before_.is(c::opening, c::glue, c::space, c::zero_space));
    }
    odd_ = p.kind == c::regional && !odd_;
    if (p.kind == c::number) {
      number_ = number_state::digits;
    } else if (number_ == number_state::digits && p.is(c::closing, c::closing_round)) {
      number_ = number_state::closed;
    } else if (number_ != number_state::digits || !p.is(c::slash, c::infix)) {
      number_ = number_state::none;
    }
  }
  [[nodiscard]] static constexpr bool starts_line(const part &p) noexcept { return p.kind == c::none || p.is_break(); }

  /** @brief Whether a line may end between `last_` and `next_`: LB6 to LB31, of which the first that fits decides. */
  [[nodiscard]] constexpr bool may_break() const noexcept {
    const part &a = last_;
    const part &b = next_;
    if (b.is_break() || b.is(c::space, c::zero_space)) { // LB6, LB7
      return false;
    }
    if (solid_.kind == c::zero_space) { // LB8
      return true;
    }
    if (a.joined || b.kind == c::word_joiner || a.is(c::word_joiner, c::glue)) { // LB8a, LB11, LB12
      return false;
    }
    if (b.kind == c::glue && !a.is(c::space, c::after, c::hyphen_minus, c::hyphen)) { // LB12a
      return false;
    }
    if (b.is(c::closing, c::closing_round, c::exclamation, c::slash)) { // LB13
      return false;
    }
    if (solid_.kind == c::opening || opens_) { // LB14, LB15a
      return false;
    }
    if (b.kind == c::quote_closing || b.kind == c::infix) {
      const part after = read(b.end);
      if (b.kind == c::infix) { // LB15c, LB15d
        return a.kind == c::space && after.kind == c::number;
      }
      if (starts_line(after) || after.is_quote() ||
          after.is(c::space, c::glue, c::word_joiner, c::closing, c::closing_round, c::exclamation, c::infix, c::slash,
                   c::zero_space)) { // LB15b
        return false;
      }
    }
    if ((solid_.is(c::closing, c::closing_round) && b.kind == c::no_start) || // LB16
        (solid_.kind == c::dash && b.kind == c::dash)) {                      // LB17
      return false;
    }
    return a.kind == c::space || (!joins_quote(a, b) && may_break_words(a, b)); // LB18
  }
  /** @brief LB19 and LB19a. */
  [[nodiscard]] constexpr bool joins_quote(const part &a, const part &b) const noexcept {
    if (b.is_quote() && (b.kind != c::quote_opening || !a.east || !read(b.end).east)) {
      return true;
    }
    return a.is_quote() && (a.kind != c::quote_closing || !b.east || !before_.east);
  }
  /** @brief LB20 to LB31: neither is a space or a quotation mark that decides. */
  [[nodiscard]] constexpr bool may_break_words(const part &a, const part &b) const noexcept {
    if (a.kind == c::object || b.kind == c::object) { // LB20
      return true;
    }
    const bool a_hyphen = a.is(c::hyphen_minus, c::hyphen);
    if (a_hyphen && b.is_letter() &&
        (starts_line(before_) || before_.is(c::space, c::zero_space, c::object, c::glue))) { // LB20a
      return false;
    }
    if (b.is(c::after, c::hyphen_minus, c::hyphen, c::no_start) || a.kind == c::before) { // LB21
      return false;
    }
    if ((a_hyphen && before_.kind == c::hebrew && b.kind != c::hebrew) || // LB21a
        (a.kind == c::slash && b.kind == c::hebrew) ||                    // LB21b
        b.kind == c::ellipsis) {                                          // LB22
      return false;
    }
    if (joins_number(a, b) || joins_syllable(a, b)) {
      return false;
    }
    if ((a.is_letter() || a.kind == c::infix) && b.is_letter()) { // LB28, LB29
      return false;
    }
    const bool a_word = a.is_letter() || a.kind == c::number;
    const bool b_word = b.is_letter() || b.kind == c::number;
    if ((a_word && b.kind == c::opening && !b.east) || (a.kind == c::closing_round && !a.east && b_word)) { // LB30
      return false;
    }
    return !(a.kind == c::regional && b.kind == c::regional && odd_) &&                                  // LB30a
           !(a.is(c::emoji_base, c::picture_to_come, c::letter_to_come) && b.kind == c::emoji_modifier); // LB30b
  }
  /** @brief LB23 to LB25. */
  [[nodiscard]] constexpr bool joins_number(const part &a, const part &b) const noexcept {
    const bool a_sign = a.is(c::prefix, c::postfix);
    const bool b_sign = b.is(c::prefix, c::postfix);
    const auto drawn = [](const part &p) noexcept {
      return p.is(c::ideograph, c::picture_to_come, c::emoji_base, c::emoji_modifier);
    };
    if ((a.is_letter() && (b.kind == c::number || b_sign)) || (b.is_letter() && (a.kind == c::number || a_sign)) ||
        (a.kind == c::prefix && drawn(b)) || (drawn(a) && b.kind == c::postfix)) {
      return true;
    }
    if (b_sign) {
      return number_ != number_state::none;
    }
    if (b.kind == c::number) {
      return a_sign || a.is(c::hyphen_minus, c::infix) || number_ == number_state::digits;
    }
    if (a_sign && b.kind == c::opening) {
      part after = read(b.end);
      if (after.kind == c::infix) {
        after = read(after.end);
      }
      return after.kind == c::number;
    }
    return false;
  }
  /** @brief LB26 to LB28a. */
  [[nodiscard]] constexpr bool joins_syllable(const part &a, const part &b) const noexcept {
    if ((a.kind == c::jamo_l && b.is(c::jamo_l, c::jamo_v, c::hangul_lv, c::hangul_lvt)) ||
        (a.is(c::jamo_v, c::hangul_lv) && b.is(c::jamo_v, c::jamo_t)) ||
        (a.is(c::jamo_t, c::hangul_lvt) && b.kind == c::jamo_t) || (a.is_hangul() && b.kind == c::postfix) ||
        (a.kind == c::prefix && b.is_hangul())) {
      return true;
    }
    if ((a.kind == c::aksara_before && b.is_aksara()) || (a.is_aksara() && b.is(c::virama_final, c::virama)) ||
        (a.kind == c::virama && before_.is_aksara() && b.is(c::aksara, c::circle))) {
      return true;
    }
    return a.is_aksara() && b.is_aksara() && read(b.end).kind == c::virama_final;
  }

  string_view text_;
  part next_;
  part last_{};
  part before_{};     // before the last one
  part solid_{};      // the last one that is not a space
  bool opens_{false}; // which is a quotation mark that opens something
  bool odd_{false};   // the last one is a regional indicator that has none before it to join with
  number_state number_{number_state::none};
};

/** @brief The lines of a text that take @p columns at most, for a loop; see the file comment. */
class RELOCO_POINTER wrapped_lines {
public:
  class RELOCO_POINTER iterator {
  public:
    using value_type = string_view;
    using difference_type = std::ptrdiff_t;

    constexpr iterator(string_view text RELOCO_LIFETIMEBOUND, std::size_t columns) noexcept
        : text_(text), columns_(columns), breaks_(text) {
      look_ahead();
      find();
    }
    [[nodiscard]] constexpr string_view operator*() const noexcept { return text_.substr(from_, end_ - from_); }
    /** @brief Where the line begins in the text. */
    [[nodiscard]] constexpr std::size_t position() const noexcept { return from_; }
    constexpr iterator &operator++() noexcept {
      from_ = after_;
      find();
      return *this;
    }
    /** @brief Whether there is another line; for the comparison with the end. */
    [[nodiscard]] constexpr bool done() const noexcept { return done_; }

  private:
    [[nodiscard]] constexpr string_view without_end(std::size_t from, std::size_t to) const noexcept {
      while (to > from && (text_[to - 1U] == ' ' || text_[to - 1U] == '\t' || text_[to - 1U] == '\n' ||
                           text_[to - 1U] == '\r' || text_[to - 1U] == '\v' || text_[to - 1U] == '\f')) {
        --to;
      }
      return text_.substr(from, to - from);
    }
    /** @brief Goes on to the next place. One within a character, as between a space and a mark on it, is moved to the
     * beginning of the character. */
    constexpr void look_ahead() noexcept {
      const std::size_t before = ahead_ ? ahead_->position : 0U;
      do {
        ahead_ = breaks_.next();
        std::size_t begin = whole_;
        while (ahead_ && whole_ < ahead_->position) {
          begin = whole_;
          whole_ = next_grapheme(text_, whole_);
        }
        if (ahead_ && whole_ != ahead_->position) {
          ahead_->position = begin;
        }
      } while (ahead_ && ahead_->position <= before);
    }
    /** @brief Finds the end of the line that begins at `from_`. */
    constexpr void find() noexcept {
      done_ = from_ >= text_.size();
      end_ = after_ = from_;
      std::size_t used = 0; // columns up to after_
      while (!done_ && ahead_) {
        const string_view piece = without_end(after_, ahead_->position);
        // No more is measured than a line can have, as a piece may be the whole text.
        const string_view some = first_columns(piece, used < columns_ ? columns_ - used : 0U);
        // Spaces may go beyond the end of a line, but then nothing comes after them, be it as narrow as a mark.
        if (some.size() != piece.size() || (!piece.empty() && used > columns_)) {
          if (after_ != from_) {
            return;
          }
          // It does not fit into any line: what fits of it, but at least one character.
          const std::size_t size = some.empty() ? next_grapheme(piece, 0) : some.size();
          if (size < piece.size()) {
            end_ = after_ = from_ + size;
            return;
          }
        }
        used += text_columns(text_.substr(after_, ahead_->position - after_));
        end_ = piece.empty() ? end_ : after_ + piece.size(); // only spaces: the line ends before all of them
        after_ = ahead_->position;
        const bool must = ahead_->mandatory;
        look_ahead();
        if (must) {
          return;
        }
      }
    }

    string_view text_;
    std::size_t columns_;
    line_breaker breaks_;
    optional<line_break> ahead_; // the first place that is not in a line yet
    std::size_t whole_{0};       // where a character ends, at the place that was found or behind it
    std::size_t from_{0};
    std::size_t end_{0};   // without spaces
    std::size_t after_{0}; // where the next line begins
    bool done_{false};
  };
  /** @brief The end of the lines. */
  struct sentinel {
    [[nodiscard]] friend constexpr bool operator!=(const iterator &i, const sentinel &) noexcept { return !i.done(); }
    [[nodiscard]] friend constexpr bool operator==(const iterator &i, const sentinel &) noexcept { return i.done(); }
  };

  constexpr wrapped_lines(string_view text RELOCO_LIFETIMEBOUND, std::size_t columns) noexcept
      : text_(text), columns_(columns) {}
  [[nodiscard]] constexpr iterator begin() const noexcept { return {text_, columns_}; }
  [[nodiscard]] constexpr sentinel end() const noexcept { return {}; }

private:
  string_view text_;
  std::size_t columns_;
};

} // namespace reloco
