// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file semver.hpp
 * @brief Semantic versions (semver.org): parsing, which one is newer, and requirements such as `^1.4`, as in Rust's
 * `semver` and Cargo.
 *
 * @code
 * auto have = reloco::semantic_version::parse("1.4.2-rc.1+build5");         // result; borrows the text
 * auto want = reloco::version_requirement::parse(">=1.4, <2");
 * if (*have < *offered && want->matches(*offered)) update();
 * @endcode
 *
 * | Requirement         | Matches                                                                      |
 * |---------------------|------------------------------------------------------------------------------|
 * | `1.4.2` or `^1.4.2` | 1.4.2 and later, but not 2.0.0; `^0.4.2` not 0.5.0, and `^0.0.2` only 0.0.2  |
 * | `~1.4.2`, `~1.4`    | 1.4.2 (1.4.0) and later, but not 1.5.0                                       |
 * | `=1.4`, `1.4.*`     | any 1.4                                                                      |
 * | `>`, `>=`, `<`, `<=`| what they say; `>1.4` begins with 1.5.0                                      |
 * | `>=1.2, <1.8`       | what matches all of them                                                     |
 * | `*`                 | all                                                                          |
 *
 * - A version before a release, such as `2.0.0-rc.1`, only matches if the requirement names one of the same three
 *   numbers, as `>=2.0.0-beta` does. `*` does not match it.
 * - What follows a `+` does not count when versions are compared, not even for `==`.
 * - Nothing is allocated: both borrow the text that they were parsed from.
 */

#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "ordering.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail::semver {

[[nodiscard]] constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
[[nodiscard]] constexpr bool is_identifier(char c) noexcept {
  return is_digit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
}
[[nodiscard]] constexpr bool is_number(string_view s) noexcept {
  for (const char c : s) {
    if (!is_digit(c)) {
      return false;
    }
  }
  return !s.empty();
}
/** @brief What is before the first @p c in @p rest, which then has what is after it, or nothing. */
[[nodiscard]] constexpr string_view cut(string_view &rest RELOCO_LIFETIMEBOUND, char c) noexcept {
  const std::size_t at = rest.find(c);
  const string_view head = rest.substr(0, at);
  rest = at == string_view::npos ? string_view() : rest.substr(at + 1);
  return head;
}

/** @brief Takes a number without zeros in front of it. */
[[nodiscard]] inline result<std::uint64_t> take_number(string_view &rest) noexcept {
  std::uint64_t value = 0;
  std::size_t n = 0;
  for (; n < rest.size() && is_digit(rest[n]); ++n) {
    const auto digit = static_cast<std::uint64_t>(rest[n] - '0');
    if (value > (~std::uint64_t{0} - digit) / 10U) {
      return reloco::unexpected(error::out_of_range);
    }
    value = value * 10U + digit;
  }
  if (n == 0 || (n > 1 && rest[0] == '0')) {
    return reloco::unexpected(error::invalid_argument);
  }
  rest = rest.substr(n);
  return value;
}
/** @brief Takes identifiers with points between them; numbers have no zeros in front if @p strict. */
[[nodiscard]] inline result<string_view> take_identifiers(string_view &rest RELOCO_LIFETIMEBOUND,
                                                          bool strict) noexcept {
  std::size_t end = 0;
  std::size_t begin = 0;
  for (;; ++end) {
    if (end < rest.size() && is_identifier(rest[end])) {
      continue;
    }
    const string_view one = rest.substr(begin, end - begin);
    if (one.empty() || (strict && one.size() > 1 && one[0] == '0' && is_number(one))) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (end == rest.size() || rest[end] != '.') {
      break;
    }
    begin = end + 1;
  }
  const string_view all = rest.substr(0, end);
  rest = rest.substr(end);
  return all;
}

/** @brief Numbers come before names, and nothing at all, which is the release, after everything. */
[[nodiscard]] constexpr ordering compare_pre(string_view a, string_view b) noexcept {
  if (a.empty() || b.empty()) {
    return a.empty() ? (b.empty() ? ordering::equal : ordering::greater) : ordering::less;
  }
  while (!a.empty() && !b.empty()) {
    const string_view x = cut(a, '.');
    const string_view y = cut(b, '.');
    const bool x_number = is_number(x);
    if (x_number != is_number(y)) {
      return x_number ? ordering::less : ordering::greater;
    }
    if (x_number && x.size() != y.size()) { // there are no zeros in front
      return x.size() < y.size() ? ordering::less : ordering::greater;
    }
    if (const ordering o = reloco::compare(x, y); o != ordering::equal) {
      return o;
    }
  }
  return a.empty() ? (b.empty() ? ordering::equal : ordering::less) : ordering::greater;
}

} // namespace detail::semver

/** @brief Three numbers, and maybe what comes before the release and which build it is. */
struct RELOCO_POINTER semantic_version {
  std::uint64_t major{0};
  std::uint64_t minor{0};
  std::uint64_t patch{0};
  string_view pre{};   ///< Such as "rc.1"; empty for a release.
  string_view build{}; ///< Such as "20261229"; does not count when versions are compared.

  /** @brief `invalid_argument` for anything but a whole version, also with a "v" in front; `out_of_range` for numbers
   * of more than 64 bits. */
  [[nodiscard]] static result<semantic_version> parse(string_view text RELOCO_LIFETIMEBOUND) noexcept {
    semantic_version v;
    string_view rest = text;
    for (int i = 0; i < 3; ++i) {
      if (i != 0) {
        if (!rest.starts_with('.')) {
          return reloco::unexpected(error::invalid_argument);
        }
        rest = rest.substr(1);
      }
      const auto n = detail::semver::take_number(rest);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      (i == 0 ? v.major : i == 1 ? v.minor : v.patch) = *n;
    }
    for (const char mark : {'-', '+'}) {
      if (!rest.starts_with(mark)) {
        continue;
      }
      rest = rest.substr(1);
      const auto s = detail::semver::take_identifiers(rest, mark == '-');
      if (!s) {
        return reloco::unexpected(s.error());
      }
      (mark == '-' ? v.pre : v.build) = *s;
    }
    if (!rest.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return v;
  }

  /** @brief Which one is older, by the rules of semver.org. */
  [[nodiscard]] friend constexpr ordering compare(const semantic_version &a, const semantic_version &b) noexcept {
    if (const ordering o = reloco::compare(a.major, b.major); o != ordering::equal) {
      return o;
    }
    if (const ordering o = reloco::compare(a.minor, b.minor); o != ordering::equal) {
      return o;
    }
    if (const ordering o = reloco::compare(a.patch, b.patch); o != ordering::equal) {
      return o;
    }
    return detail::semver::compare_pre(a.pre, b.pre);
  }
  [[nodiscard]] friend constexpr bool operator==(const semantic_version &a, const semantic_version &b) noexcept {
    return is_eq(compare(a, b));
  }
  [[nodiscard]] friend constexpr bool operator!=(const semantic_version &a, const semantic_version &b) noexcept {
    return !is_eq(compare(a, b));
  }
  [[nodiscard]] friend constexpr bool operator<(const semantic_version &a, const semantic_version &b) noexcept {
    return is_lt(compare(a, b));
  }
  [[nodiscard]] friend constexpr bool operator>(const semantic_version &a, const semantic_version &b) noexcept {
    return is_gt(compare(a, b));
  }
  [[nodiscard]] friend constexpr bool operator<=(const semantic_version &a, const semantic_version &b) noexcept {
    return is_le(compare(a, b));
  }
  [[nodiscard]] friend constexpr bool operator>=(const semantic_version &a, const semantic_version &b) noexcept {
    return is_ge(compare(a, b));
  }
};

namespace detail::semver {

enum class op : std::uint8_t { exact, greater, greater_or_equal, less, less_or_equal, tilde, caret };

/** @brief One part of a requirement: up to three numbers, of which the first is there. */
struct RELOCO_POINTER comparator {
  op kind{op::caret};
  int numbers{0}; ///< How many there are.
  semantic_version version{};

  [[nodiscard]] static result<comparator> parse(string_view text RELOCO_LIFETIMEBOUND) noexcept {
    comparator c;
    string_view rest = text;
    const bool plain = !c.take_op(rest);
    rest = rest.trim_ascii_start();
    bool wild = false;
    for (int i = 0; i < 3; ++i) {
      if (i != 0) {
        if (!rest.starts_with('.')) {
          break;
        }
        rest = rest.substr(1);
      }
      if (i != 0 && (rest.starts_with('*') || rest.starts_with('x') || rest.starts_with('X'))) {
        rest = rest.substr(1);
        wild = true;
        continue;
      }
      if (wild) {
        return reloco::unexpected(error::invalid_argument);
      }
      const auto n = take_number(rest);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      (i == 0 ? c.version.major : i == 1 ? c.version.minor : c.version.patch) = *n;
      c.numbers = i + 1;
    }
    if (wild && plain) {
      c.kind = op::exact;
    }
    for (const char mark : {'-', '+'}) {
      if (c.numbers == 3 && rest.starts_with(mark)) {
        rest = rest.substr(1);
        const auto s = take_identifiers(rest, mark == '-');
        if (!s) {
          return reloco::unexpected(s.error());
        }
        (mark == '-' ? c.version.pre : c.version.build) = *s;
      }
    }
    if (!rest.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return c;
  }

  [[nodiscard]] constexpr bool matches(const semantic_version &v) const noexcept {
    switch (kind) {
    case op::exact:
      return is_eq(place(v));
    case op::greater:
      return is_gt(place(v));
    case op::greater_or_equal:
      return is_ge(place(v));
    case op::less:
      return is_lt(place(v));
    case op::less_or_equal:
      return is_le(place(v));
    case op::tilde:
      return is_ge(place(v)) && v.major == version.major && (numbers < 2 || v.minor == version.minor);
    case op::caret:
      break;
    }
    if (is_lt(place(v)) || v.major != version.major) {
      return false;
    }
    if (version.major != 0 || numbers < 2) {
      return true;
    }
    return v.minor == version.minor && (version.minor != 0 || numbers < 3 || v.patch == version.patch);
  }
  /** @brief Whether this one asks for versions before the same release as @p v. */
  [[nodiscard]] constexpr bool names_pre_of(const semantic_version &v) const noexcept {
    return !version.pre.empty() && v.major == version.major && v.minor == version.minor && v.patch == version.patch;
  }

private:
  /** @brief Where @p v is, seen from the numbers that are there. */
  [[nodiscard]] constexpr ordering place(const semantic_version &v) const noexcept {
    ordering o = reloco::compare(v.major, version.major);
    if (is_eq(o) && numbers > 1) {
      o = reloco::compare(v.minor, version.minor);
    }
    if (is_eq(o) && numbers > 2) {
      o = reloco::compare(v.patch, version.patch);
      o = is_eq(o) ? compare_pre(v.pre, version.pre) : o;
    }
    return o;
  }
  [[nodiscard]] constexpr bool take_op(string_view &rest) noexcept {
    struct RELOCO_POINTER name {
      string_view text;
      op kind;
    };
    for (const name &n : {name{">=", op::greater_or_equal}, name{"<=", op::less_or_equal}, name{">", op::greater},
                          name{"<", op::less}, name{"=", op::exact}, name{"~", op::tilde}, name{"^", op::caret}}) {
      if (rest.starts_with(n.text)) {
        rest = rest.substr(n.text.size());
        kind = n.kind;
        return true;
      }
    }
    return false;
  }
};

} // namespace detail::semver

/** @brief Which versions will do; see the file comment. */
class RELOCO_POINTER version_requirement {
public:
  /** @brief All versions, but for those before a release. */
  constexpr version_requirement() noexcept = default;

  /** @brief `invalid_argument`, or `out_of_range` for numbers of more than 64 bits. */
  [[nodiscard]] static result<version_requirement> parse(string_view text RELOCO_LIFETIMEBOUND) noexcept {
    const string_view all = text.trim_ascii();
    version_requirement r;
    if (all == "*") {
      return r;
    }
    r.text_ = all;
    string_view rest = all;
    bool more = true;
    while (more) {
      more = rest.find(',') != string_view::npos;
      const auto c = detail::semver::comparator::parse(detail::semver::cut(rest, ',').trim_ascii());
      if (!c) {
        return reloco::unexpected(c.error());
      }
    }
    return r;
  }

  [[nodiscard]] bool matches(const semantic_version &v) const noexcept {
    bool named = v.pre.empty();
    for (string_view rest = text_; !rest.empty();) {
      const auto c = detail::semver::comparator::parse(detail::semver::cut(rest, ',').trim_ascii());
      if (!c || !c->matches(v)) { // parse() has seen to it that there is one
        return false;
      }
      named = named || c->names_pre_of(v);
    }
    return named;
  }

private:
  string_view text_{};
};

} // namespace reloco
