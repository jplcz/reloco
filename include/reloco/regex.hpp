// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file regex.hpp
 * @brief Small regular expressions: compiled into an object of a fixed size, also by the compiler, and matched in a
 * time that is proportional to the text, whatever the expression is.
 *
 * @code
 * constexpr auto version = reloco::regex_of<32>("v?[0-9]+(\\.[0-9]+){2}");    // does not compile if it is wrong
 * if (version.matches(text)) ...                                              // all of the text
 * if (version.contains(line)) ...                                             // some of it
 *
 * auto filter = reloco::regex<64>::compile(from_the_user);                    // result: bad_message, capacity_exceeded
 * reloco::regex<64>::memory memory;                                           // to find out where; 20 bytes a state
 * if (auto m = filter->find(line, memory)) use(line.substr(m->begin, m->size()));
 * @endcode
 *
 * | Written | Means |
 * |---|---|
 * | `.` | any byte but a newline |
 * | `[a-z_]` `[^a-z]` | one of these bytes; one of the others |
 * | `\d` `\w` `\s` | a digit; a letter of ASCII, digit or `_`; white space. `\D` `\W` `\S`: all others |
 * | `\n` `\r` `\t` `\0` `\x7F` | that byte. A backslash and anything that is no letter or digit: just that |
 * | `^` `$` `\b` `\B` | the beginning and the end of the text; the edge of a word, and where there is none |
 * | `a\|b` `(ab)` `(?:ab)` | one or the other; a group. Groups are not reported |
 * | `*` `+` `?` `{2}` `{2,}` `{2,5}` | how often |
 *
 * - `find` gives the first match and the longest one there, as POSIX has it: so there are no lazy ones such as `*?`.
 * - There are no references to groups and no looking ahead: these are what makes other engines take forever.
 * - It works with bytes. Letters beyond ASCII are fine in the text and the expression, but not in brackets. With
 *   `utf8` in the options `.` and `[^a]` take a whole one, and such a letter in brackets is an error.
 * - `States` is about the length of the expression. What is repeated a number of times counts as often.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Where in the text. */
struct regex_match {
  std::size_t begin{0};
  std::size_t end{0};
  [[nodiscard]] constexpr std::size_t size() const noexcept { return end - begin; }
};
struct regex_options {
  bool ignore_case{false}; ///< Of the letters A to Z.
  bool utf8{false};        ///< `.`, `[^a]`, `\D`, `\W` and `\S` take a whole character of UTF-8.
};

namespace detail::rx {

enum class op : std::uint8_t { match, byte, any, set, rest, jump, split, begin, end, edge, no_edge };
// `rest` takes the bytes of a character behind its first one: it stays, and lets through as well.

[[nodiscard]] constexpr bool is_rest(unsigned c) noexcept { return c >= 0x80U && c <= 0xBFU; }

/** @brief A state. Places are given as distances, so that a part can be copied and moved. */
struct state {
  op what{op::match};
  std::uint8_t arg{0};
  std::int16_t to{0}; // for jump, and for split, which also goes on to the next one
};

/** @brief 256 bits. */
struct byte_set {
  array<std::uint32_t, 8> bits{};
  constexpr void add(unsigned b) noexcept { bits[b / 32U] |= std::uint32_t{1} << (b % 32U); }
  constexpr void remove(unsigned b) noexcept { bits[b / 32U] &= ~(std::uint32_t{1} << (b % 32U)); }
  [[nodiscard]] constexpr bool has(unsigned b) const noexcept { return (bits[b / 32U] >> (b % 32U) & 1U) != 0; }
  constexpr void add_range(unsigned low, unsigned high) noexcept {
    for (unsigned b = low; b <= high; ++b) {
      add(b);
    }
  }
  constexpr void invert() noexcept {
    for (std::uint32_t &b : bits) {
      b = ~b;
    }
  }
  constexpr void add_all(const byte_set &other) noexcept {
    for (std::size_t i = 0; i < bits.size(); ++i) {
      bits[i] |= other.bits[i];
    }
  }
};

[[nodiscard]] constexpr bool is_word(unsigned c) noexcept {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}
/** @brief Adds what @p letter stands for behind a backslash; whether it is one of these. */
[[nodiscard]] constexpr bool add_kind(byte_set &out, char letter) noexcept {
  byte_set s;
  switch (letter) {
  case 'd':
  case 'D':
    s.add_range('0', '9');
    break;
  case 'w':
  case 'W':
    s.add_range('0', '9');
    s.add_range('A', 'Z');
    s.add_range('a', 'z');
    s.add('_');
    break;
  case 's':
  case 'S':
    s.add_range('\t', '\r');
    s.add(' ');
    break;
  default:
    return false;
  }
  if (letter < 'a') {
    s.invert();
  }
  out.add_all(s);
  return true;
}

/** @brief Makes states of the text of an expression, without recursion: what is open is in a stack of a fixed size. */
class RELOCO_POINTER compiler {
public:
  static constexpr std::size_t max_depth = 8;
  static constexpr unsigned max_count = 255;

  constexpr compiler(string_view text RELOCO_LIFETIMEBOUND, span<state> states RELOCO_LIFETIMEBOUND,
                     span<byte_set> sets RELOCO_LIFETIMEBOUND, regex_options options) noexcept
      : text_(text), states_(states), sets_(sets), options_(options) {}

  constexpr void run() noexcept {
    while (at_ < text_.size() && good()) {
      const char c = text_[at_];
      ++at_;
      piece(c);
    }
    if (good() && depth_ != 0) {
      fail(error::bad_message);
    }
    if (good()) {
      close_alternatives();
      emit({op::match, 0, 0});
    }
  }
  [[nodiscard]] constexpr bool good() const noexcept { return !failed_; }
  [[nodiscard]] constexpr error why() const noexcept { return why_; }
  [[nodiscard]] constexpr std::size_t states() const noexcept { return size_; }

private:
  static constexpr std::size_t none = static_cast<std::size_t>(-1);
  static constexpr std::uint16_t no_jump = 0xFFFF;
  struct group {
    std::uint16_t begin{0};           // its first state
    std::uint16_t alternative{0};     // that of the current alternative
    std::uint16_t last_jump{no_jump}; // from the end of the one before; its `to` is the distance to the one before that
  };

  constexpr void fail(error e) noexcept {
    if (!failed_) {
      failed_ = true;
      why_ = e;
    }
  }
  constexpr void emit(state s) noexcept {
    if (size_ == states_.size()) {
      fail(error::capacity_exceeded);
      return;
    }
    states_[size_] = s;
    ++size_;
  }
  /** @brief Puts @p s before all from @p at on. */
  constexpr void insert(std::size_t at, state s) noexcept {
    emit({});
    if (good()) {
      for (std::size_t i = size_ - 1; i > at; --i) {
        states_[i] = states_[i - 1];
      }
      states_[at] = s;
    }
  }
  [[nodiscard]] static constexpr std::int16_t distance(std::size_t from, std::size_t to) noexcept {
    return static_cast<std::int16_t>(static_cast<std::ptrdiff_t>(to) - static_cast<std::ptrdiff_t>(from));
  }

  constexpr void piece(char c) noexcept {
    switch (c) {
    case '|':
      next_alternative();
      break;
    case '(':
      open_group();
      break;
    case ')':
      close_group();
      break;
    case '*':
      repeat(0, none);
      break;
    case '+':
      repeat(1, none);
      break;
    case '?':
      repeat(0, 1);
      break;
    case '{':
      counted();
      break;
    case '^':
      place(op::begin);
      break;
    case '$':
      place(op::end);
      break;
    case '.':
      any();
      break;
    case '[':
      brackets();
      break;
    case '\\':
      escape();
      break;
    default:
      literal(static_cast<unsigned char>(c));
      if (static_cast<unsigned char>(c) >= 0xC0U) { // what comes behind it repeats the whole character
        for (; at_ < text_.size() && is_rest(static_cast<unsigned char>(text_[at_])); ++at_) {
          emit({op::byte, static_cast<std::uint8_t>(static_cast<unsigned char>(text_[at_])), 0});
        }
      }
    }
  }
  constexpr void any() noexcept {
    if (!options_.utf8) {
      atom({op::any, 0, 0});
      return;
    }
    byte_set s;
    s.add('\n');
    s.invert();
    set(s);
  }

  constexpr void atom(state s) noexcept {
    atom_ = size_;
    can_repeat_ = true;
    emit(s);
  }
  constexpr void place(op what) noexcept {
    emit({what, 0, 0});
    can_repeat_ = false;
  }
  constexpr void literal(unsigned c) noexcept {
    const bool is_letter = (c | 0x20U) >= 'a' && (c | 0x20U) <= 'z';
    if (!options_.ignore_case || !is_letter) {
      atom({op::byte, static_cast<std::uint8_t>(c), 0});
      return;
    }
    byte_set s;
    s.add(c | 0x20U);
    s.add(c & ~0x20U);
    set(s);
  }
  constexpr void set(byte_set s) noexcept {
    const bool wide = options_.utf8 && s.has(0xFFU); // all but some: then also what is beyond ASCII
    if (wide) {
      for (unsigned b = 0x80U; is_rest(b); ++b) {
        s.remove(b);
      }
    }
    std::size_t i = 0;
    for (; i < sets_used_; ++i) {
      bool same = true;
      for (std::size_t k = 0; k < s.bits.size(); ++k) {
        same = same && sets_[i].bits[k] == s.bits[k];
      }
      if (same) {
        break;
      }
    }
    if (i == sets_.size()) {
      fail(error::capacity_exceeded);
      return;
    }
    if (i == sets_used_) {
      sets_[i] = s;
      ++sets_used_;
    }
    atom({op::set, static_cast<std::uint8_t>(i), 0});
    if (wide) {
      emit({op::rest, 0, 0});
    }
  }

  constexpr void next_alternative() noexcept {
    const group g = open_[depth_];
    insert(g.alternative, {op::split, 0, 0});
    const std::size_t jump = size_;
    emit({op::jump, 0, g.last_jump == no_jump ? std::int16_t{0} : distance(jump, g.last_jump)});
    if (good()) {
      states_[g.alternative].to = distance(g.alternative, size_);
      open_[depth_] = {g.begin, static_cast<std::uint16_t>(size_), static_cast<std::uint16_t>(jump)};
      can_repeat_ = false;
    }
  }
  /** @brief All alternatives of the current group go on behind it. */
  constexpr void close_alternatives() noexcept {
    for (std::size_t jump = open_[depth_].last_jump; jump != no_jump;) {
      const std::int16_t before = states_[jump].to;
      states_[jump].to = distance(jump, size_);
      jump = before == 0 ? no_jump : jump - static_cast<std::size_t>(-before);
    }
  }
  constexpr void open_group() noexcept {
    if (depth_ + 1 == open_.size()) {
      fail(error::capacity_exceeded);
      return;
    }
    if (at_ < text_.size() && text_[at_] == '?') {
      if (at_ + 1 == text_.size() || text_[at_ + 1] != ':') {
        fail(error::bad_message);
        return;
      }
      at_ += 2;
    }
    ++depth_;
    open_[depth_] = {static_cast<std::uint16_t>(size_), static_cast<std::uint16_t>(size_), no_jump};
    can_repeat_ = false;
  }
  constexpr void close_group() noexcept {
    if (depth_ == 0) {
      fail(error::bad_message);
      return;
    }
    close_alternatives();
    atom_ = open_[depth_].begin;
    can_repeat_ = true;
    --depth_;
  }

  /** @brief A number behind `{` or `,`; `none` if there is no digit. */
  [[nodiscard]] constexpr std::size_t number() noexcept {
    std::size_t n = none;
    while (at_ < text_.size() && text_[at_] >= '0' && text_[at_] <= '9') {
      n = (n == none ? 0 : n) * 10 + static_cast<std::size_t>(text_[at_] - '0');
      ++at_;
      if (n > max_count) {
        fail(error::capacity_exceeded);
        return none;
      }
    }
    return n;
  }
  constexpr void counted() noexcept {
    const std::size_t least = number();
    std::size_t most = least;
    if (at_ < text_.size() && text_[at_] == ',') {
      ++at_;
      most = number();
    }
    if (least == none || at_ == text_.size() || text_[at_] != '}' || most < least) {
      fail(error::bad_message);
      return;
    }
    ++at_;
    repeat(least, most);
  }
  constexpr void repeat(std::size_t least, std::size_t most) noexcept {
    if (!can_repeat_) {
      fail(error::bad_message);
      return;
    }
    can_repeat_ = false;
    const std::size_t begin = atom_;
    const std::size_t length = size_ - begin;
    if (most == 0) {
      size_ = begin;
      return;
    }
    // First all that must be there, of which the last is what may come again; then those that may be there.
    const std::size_t copies = most == none ? (least == 0 ? 1 : least) : most;
    for (std::size_t i = 1; i < copies && good(); ++i) {
      for (std::size_t k = 0; k < length && good(); ++k) {
        emit(states_[begin + k]);
      }
    }
    if (!good()) {
      return;
    }
    if (most == none) {
      const std::size_t last = begin + (copies - 1) * length;
      if (least == 0) {
        insert(last, {op::split, 0, static_cast<std::int16_t>(length + 2)});
        emit({op::jump, 0, static_cast<std::int16_t>(-static_cast<std::ptrdiff_t>(length + 1))});
      } else {
        emit({op::split, 0, distance(size_, last)});
      }
      return;
    }
    for (std::size_t i = least; i < most && good(); ++i) { // from the front; each has one more split before it
      const std::size_t split = begin + least * length + (i - least) * (length + 1);
      insert(split, {op::split, 0, 0});
    }
    for (std::size_t i = least; i < most && good(); ++i) {
      const std::size_t split = begin + least * length + (i - least) * (length + 1);
      states_[split].to = distance(split, size_);
    }
  }

  /** @brief What a backslash and @p c, which is behind us, are if they are a single byte. */
  [[nodiscard]] constexpr optional<unsigned> escaped(char c) noexcept {
    switch (c) {
    case 'n':
      return unsigned{'\n'};
    case 'r':
      return unsigned{'\r'};
    case 't':
      return unsigned{'\t'};
    case '0':
      return 0U;
    case 'x': {
      unsigned v = 0;
      for (int i = 0; i < 2; ++i) {
        const unsigned d = at_ < text_.size() ? digit(text_[at_]) : 16U;
        if (d == 16U) {
          return nullopt;
        }
        v = v * 16U + d;
        ++at_;
      }
      return v;
    }
    default:
      if (is_word(static_cast<unsigned char>(c)) && c != '_') {
        return nullopt; // so that it can become something one day
      }
      return unsigned{static_cast<unsigned char>(c)};
    }
  }
  [[nodiscard]] static constexpr unsigned digit(char c) noexcept {
    const auto u = static_cast<unsigned>(static_cast<unsigned char>(c));
    return u - '0' <= 9U ? u - '0' : (u | 0x20U) - 'a' <= 5U ? (u | 0x20U) - 'a' + 10U : 16U;
  }
  constexpr void escape() noexcept {
    if (at_ == text_.size()) {
      fail(error::bad_message);
      return;
    }
    const char c = text_[at_];
    ++at_;
    if (c == 'b' || c == 'B') {
      place(c == 'b' ? op::edge : op::no_edge);
      return;
    }
    byte_set s;
    if (add_kind(s, c)) {
      set(s);
    } else if (const auto b = escaped(c); b.has_value()) {
      literal(*b);
    } else {
      fail(error::bad_message);
    }
  }
  constexpr void brackets() noexcept {
    byte_set s;
    const bool others = at_ < text_.size() && text_[at_] == '^';
    at_ += others ? 1U : 0U;
    for (bool first = true; good(); first = false) {
      if (at_ == text_.size()) {
        fail(error::bad_message);
        return;
      }
      if (text_[at_] == ']' && !first) {
        ++at_;
        break;
      }
      one_of(s);
    }
    if (options_.ignore_case) {
      for (unsigned c = 'a'; c <= 'z'; ++c) {
        if (s.has(c) || s.has(c - 0x20U)) {
          s.add(c);
          s.add(c - 0x20U);
        }
      }
    }
    if (others) {
      s.invert();
    }
    if (good()) {
      set(s);
    }
  }
  /** @brief A byte, a range or a kind of bytes, within brackets. */
  constexpr void one_of(byte_set &s) noexcept {
    if (text_[at_] == '\\' && at_ + 1 < text_.size() && add_kind(s, text_[at_ + 1])) {
      at_ += 2;
      return;
    }
    const auto low = in_brackets();
    auto high = low;
    if (at_ + 1 < text_.size() && text_[at_] == '-' && text_[at_ + 1] != ']') {
      ++at_;
      high = in_brackets();
    }
    if (!low.has_value() || !high.has_value() || *low > *high) {
      fail(error::bad_message);
      return;
    }
    s.add_range(*low, *high);
  }
  [[nodiscard]] constexpr optional<unsigned> in_brackets() noexcept {
    const char c = text_[at_];
    ++at_;
    if (options_.utf8 && static_cast<unsigned char>(c) >= 0x80U) {
      return nullopt; // half a character
    }
    if (c != '\\') {
      return unsigned{static_cast<unsigned char>(c)};
    }
    if (at_ == text_.size()) {
      return nullopt;
    }
    ++at_;
    return escaped(text_[at_ - 1]);
  }

  string_view text_;
  span<state> states_;
  span<byte_set> sets_;
  std::size_t at_{0};
  std::size_t size_{0};
  std::size_t sets_used_{0};
  std::size_t atom_{0}; // where what can be repeated begins
  std::size_t depth_{0};
  array<group, max_depth> open_{};
  error why_{error::bad_message};
  bool can_repeat_{false};
  bool failed_{false};
  regex_options options_;
};

/** @brief Some of the states. */
template <std::size_t States> struct state_set {
  array<std::uint32_t, (States + 31) / 32> bits{};

  constexpr void clear() noexcept { bits = {}; }
  /** @brief Whether it was not there. */
  constexpr bool add(std::size_t i) noexcept {
    const std::uint32_t bit = std::uint32_t{1} << (i % 32U);
    const bool is_new = (bits[i / 32U] & bit) == 0;
    bits[i / 32U] |= bit;
    return is_new;
  }
  /** @brief Takes one out; `States` if there is none. */
  [[nodiscard]] constexpr std::size_t take() noexcept {
    for (std::size_t w = 0; w < bits.size(); ++w) {
      if (bits[w] != 0) {
        const std::uint32_t low = bits[w] & (~bits[w] + 1U);
        bits[w] ^= low;
        std::size_t i = 0;
        for (std::uint32_t b = low; b != 1; b >>= 1U) {
          ++i;
        }
        return w * 32 + i;
      }
    }
    return States;
  }
};

} // namespace detail::rx

/**
 * @brief A regular expression of at most @p States states, and @p Sets different kinds of bytes in brackets or behind
 * backslashes; see the file comment. It has 4 bytes for a state and 32 for a set.
 */
template <std::size_t States = 64, std::size_t Sets = 8> class regex {
  static_assert(States >= 2 && States <= 512 && Sets >= 1 && Sets <= 256, "regex: 2 to 512 states, 1 to 256 sets");

public:
  /** @brief What `find` needs. Nothing in it has to be kept. */
  class memory {
    friend class regex;
    struct list {
      array<std::uint16_t, States> states;
      array<std::size_t, States> begins; // of the match that each is in, which never get smaller
      std::size_t size;
    };
    list now_{};
    list next_{};
  };

  /** @brief `bad_message` if @p text is no expression, `capacity_exceeded` if it needs more states or sets, more than
   * 7 groups within each other, or more than 255 repetitions. */
  [[nodiscard]] static constexpr result<regex> compile(string_view text, regex_options options = {}) noexcept {
    result<regex> out(regex{});
    if (const auto r = out->build(text, options); r.has_value()) {
      out = reloco::unexpected(*r);
    }
    return out;
  }
  /** @brief The same for one that is known to be right: it asserts, and if the compiler does it, does not compile. */
  constexpr explicit regex(string_view text, regex_options options = {}) noexcept {
    const bool good = !build(text, options).has_value();
    RELOCO_ASSERT(good, "regex: wrong expression, or too long");
  }

  /** @brief Becomes another expression, without a copy on the stack. If @p text is none, it takes only the empty text
   * afterwards. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> assign(string_view text, regex_options options = {}) noexcept {
    if (const auto why = build(text, options); why.has_value()) {
      states_[0] = {};
      size_ = 1;
      return reloco::unexpected(*why);
    }
    return {};
  }

  /** @brief Whether all of @p text matches. */
  [[nodiscard]] constexpr bool matches(string_view text) const noexcept { return look(text, true); }
  /** @brief Whether any part of @p text matches. */
  [[nodiscard]] constexpr bool contains(string_view text) const noexcept { return look(text, false); }
  /** @brief The first match in @p text from @p from on, and the longest that begins there. */
  [[nodiscard]] constexpr optional<regex_match> find(string_view text, memory &m, std::size_t from = 0) const noexcept {
    optional<regex_match> found;
    m.now_.size = 0;
    for (std::size_t at = from; at <= text.size(); ++at) {
      // `now_` has those that are waiting for this byte. A new one is the last, as it begins last.
      set seen;
      m.next_.size = 0;
      for (std::size_t i = 0; i < m.now_.size; ++i) {
        spread(m.now_.states[i], m.now_.begins[i], text, at, seen, m.next_, found);
      }
      if (!found.has_value()) {
        spread(0, at, text, at, seen, m.next_, found);
      }
      if (at == text.size() || (m.next_.size == 0 && found.has_value())) {
        break;
      }
      step(m.next_, m.now_, static_cast<unsigned char>(text[at]), found);
    }
    return found;
  }

  /** @brief How many states it has. */
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

private:
  using set = detail::rx::state_set<States>;
  using op = detail::rx::op;

  constexpr regex() noexcept = default;

  [[nodiscard]] constexpr optional<error> build(string_view text, regex_options options) noexcept {
    detail::rx::compiler c(text, states_.as_span(), sets_.as_span(), options);
    c.run();
    if (!c.good()) {
      return c.why();
    }
    size_ = c.states();
    return nullopt;
  }

  [[nodiscard]] constexpr bool takes(const detail::rx::state &s, unsigned c) const noexcept {
    switch (s.what) {
    case op::byte:
      return s.arg == c;
    case op::any:
      return c != '\n';
    case op::set:
      return sets_[s.arg].has(c);
    case op::rest:
      return detail::rx::is_rest(c);
    default:
      return false;
    }
  }
  /** @brief Where it goes on when @p i has taken a byte. */
  [[nodiscard]] constexpr std::size_t behind(std::size_t i) const noexcept {
    return states_[i].what == op::rest ? i : i + 1U;
  }
  /** @brief Whether a state that takes no byte lets through at @p at. */
  [[nodiscard]] static constexpr bool holds(op what, string_view text, std::size_t at) noexcept {
    switch (what) {
    case op::begin:
      return at == 0;
    case op::end:
      return at == text.size();
    case op::edge:
    case op::no_edge: {
      const bool before = at != 0 && detail::rx::is_word(static_cast<unsigned char>(text[at - 1]));
      const bool behind = at != text.size() && detail::rx::is_word(static_cast<unsigned char>(text[at]));
      return (before != behind) == (what == op::edge);
    }
    default:
      return true;
    }
  }
  /** @brief Goes on from the states in @p open without taking a byte. Calls @p reached with each that takes one, and
   * with `match`. Each state is looked at once. */
  template <typename Reached>
  RELOCO_NOINLINE constexpr void follow(set &open, set &seen, string_view text, std::size_t at,
                                        Reached &&reached) const noexcept {
    for (std::size_t i = open.take(); i != States; i = open.take()) {
      const detail::rx::state &s = states_[i];
      switch (s.what) {
      case op::byte:
      case op::any:
      case op::set:
      case op::match:
        reached(i);
        break;
      case op::rest:
        reached(i);
        go(open, seen, i + 1);
        break;
      case op::split:
        go(open, seen, i + 1);
        go(open, seen, target(i, s));
        break;
      case op::jump:
        go(open, seen, target(i, s));
        break;
      default:
        if (holds(s.what, text, at)) {
          go(open, seen, i + 1);
        }
      }
    }
  }
  static constexpr void go(set &open, set &seen, std::size_t i) noexcept {
    if (seen.add(i)) {
      (void)open.add(i);
    }
  }
  [[nodiscard]] static constexpr std::size_t target(std::size_t i, const detail::rx::state &s) noexcept {
    return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(i) + s.to);
  }

  [[nodiscard]] constexpr bool look(string_view text, bool all) const noexcept {
    set waiting; // for the byte at `at`, before what takes none
    for (std::size_t at = 0;; ++at) {
      set seen = waiting;
      set open = waiting;
      if (at == 0 || !all) {
        go(open, seen, 0);
      }
      const bool at_end = at == text.size();
      const unsigned c = at_end ? 0U : static_cast<unsigned char>(text[at]);
      waiting.clear();
      bool done = false;
      bool any = false;
      follow(open, seen, text, at, [&](std::size_t i) noexcept {
        if (states_[i].what == op::match) {
          done = done || at_end || !all;
        } else if (!at_end && takes(states_[i], c)) {
          any = waiting.add(behind(i)) || any;
        }
      });
      if (done || at_end || (all && !any)) {
        return done;
      }
    }
  }

  static constexpr void append(typename memory::list &to, std::size_t i, std::size_t begin) noexcept {
    to.states[to.size] = static_cast<std::uint16_t>(i);
    to.begins[to.size] = begin;
    ++to.size;
  }
  constexpr void spread(std::size_t i, std::size_t begin, string_view text, std::size_t at, set &seen,
                        typename memory::list &to, optional<regex_match> &found) const noexcept {
    if (found.has_value() && begin > found->begin) {
      return;
    }
    set open;
    go(open, seen, i);
    follow(open, seen, text, at, [&](std::size_t k) noexcept {
      if (states_[k].what != op::match) {
        append(to, k, begin);
      } else if (!found.has_value() || begin <= found->begin) {
        found = regex_match{begin, at}; // the later, the longer
      }
    });
  }
  constexpr void step(const typename memory::list &from, typename memory::list &to, unsigned c,
                      const optional<regex_match> &found) const noexcept {
    to.size = 0;
    for (std::size_t i = 0; i < from.size; ++i) {
      if (takes(states_[from.states[i]], c) && (!found.has_value() || from.begins[i] <= found->begin)) {
        append(to, behind(from.states[i]), from.begins[i]);
      }
    }
  }

  array<detail::rx::state, States> states_{};
  array<detail::rx::byte_set, Sets> sets_{};
  std::size_t size_{0};
};

/** @brief `regex` for an expression in the program: with `constexpr`, a wrong one does not compile. */
template <std::size_t States = 64, std::size_t Sets = 8>
[[nodiscard]] constexpr regex<States, Sets> regex_of(string_view text, regex_options options = {}) noexcept {
  return regex<States, Sets>(text, options);
}

} // namespace reloco
