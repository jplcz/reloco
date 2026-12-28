// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file glob.hpp
 * @brief Patterns for names, as in a shell: `*.txt`, `log-[0-9]?`; for paths, two stars are any number of directories.
 *
 * @code
 * reloco::glob_match("*.log", name);                       // bool
 * reloco::glob_match("sensors/+/temp*", topic);            // '+' is nothing special here
 * reloco::glob_match_path("include**.hpp", path);          // '*' stays within a part of the path, "**" does not
 * @endcode
 *
 * - `?` is any one byte, `*` any number of them, also none. `[a-z_]` is one of these bytes, and `[!a-z]` or `[^a-z]`
 *   one of the others; `]` comes first in it, if at all. A backslash takes the special meaning from what follows.
 * - A pattern that ends within brackets or after a backslash matches nothing.
 * - It works with bytes, so `?` is only a part of a letter such as `ä`.
 * - No memory is needed, and time is at most the product of both lengths; for paths, times that of the text.
 */

#include "string_view.hpp"

#include <cstddef>

namespace reloco {

struct glob_options {
  bool ignore_case{false}; ///< Of the letters A to Z.
};

namespace detail {

/** @brief One pattern and one text, with the places to go back to. */
class RELOCO_POINTER glob_matcher {
public:
  constexpr glob_matcher(string_view pattern RELOCO_LIFETIMEBOUND, string_view text RELOCO_LIFETIMEBOUND, bool path,
                         glob_options options) noexcept
      : pattern_(pattern), text_(text), path_(path), ignore_case_(options.ignore_case) {}

  [[nodiscard]] constexpr bool run() noexcept {
    for (;;) {
      if (p_ == pattern_.size() && t_ == text_.size()) {
        return true;
      }
      if (p_ < pattern_.size() && pattern_[p_] == '*') {
        stars();
        continue;
      }
      if (p_ < pattern_.size() && t_ < text_.size() && one()) {
        ++t_;
        continue;
      }
      if (!go_back()) {
        return false;
      }
    }
  }

private:
  static constexpr std::size_t none = static_cast<std::size_t>(-1);

  constexpr void stars() noexcept {
    std::size_t end = p_;
    while (end < pattern_.size() && pattern_[end] == '*') {
      ++end;
    }
    const bool all = !path_ || end - p_ > 1;
    // "**/" is also no directory at all.
    const bool optional_slash = path_ && all && (p_ == 0 || pattern_[p_ - 1] == '/') && end < pattern_.size() &&
                                pattern_[end] == '/' && (t_ == 0 || text_[t_ - 1] == '/');
    p_ = end;
    if (all) {
      any_p_ = p_;
      any_t_ = t_;
      star_p_ = none; // one before this need not be tried again: this one can take whatever that would have
      if (optional_slash) {
        slash_ = true;
        ++p_;
      } else {
        slash_ = false;
      }
    } else {
      star_p_ = p_;
      star_t_ = t_;
    }
  }
  /** @brief Lets the last star have one byte more. */
  [[nodiscard]] constexpr bool go_back() noexcept {
    if (star_p_ != none && star_t_ < text_.size() && !(path_ && text_[star_t_] == '/')) {
      ++star_t_;
      p_ = star_p_;
      t_ = star_t_;
      return true;
    }
    if (any_p_ == none) {
      return false;
    }
    star_p_ = none;
    if (slash_) { // it was tried without the slash
      slash_ = false;
    } else if (any_t_ < text_.size()) {
      ++any_t_;
    } else {
      return false;
    }
    p_ = any_p_;
    t_ = any_t_;
    return true;
  }
  /** @brief Whether the next byte is what the pattern has here, which is then behind us. */
  [[nodiscard]] constexpr bool one() noexcept {
    const char c = text_[t_];
    const char want = pattern_[p_];
    if (want == '?') {
      ++p_;
      return !(path_ && c == '/');
    }
    if (want == '[') {
      return !(path_ && c == '/') && bracket(c);
    }
    if (want == '\\') {
      if (p_ + 1 == pattern_.size()) {
        return false;
      }
      p_ += 2;
      return same(pattern_[p_ - 1], c);
    }
    ++p_;
    return same(want, c);
  }
  [[nodiscard]] constexpr bool bracket(char c) noexcept {
    std::size_t i = p_ + 1;
    const bool others = i < pattern_.size() && (pattern_[i] == '!' || pattern_[i] == '^');
    i += others ? 1U : 0U;
    bool found = false;
    for (bool first = true; i < pattern_.size() && (first || pattern_[i] != ']'); first = false) {
      i += pattern_[i] == '\\' && i + 1 < pattern_.size() ? 1U : 0U;
      const char low = pattern_[i];
      char high = low;
      ++i;
      if (i + 1 < pattern_.size() && pattern_[i] == '-' && pattern_[i + 1] != ']') {
        ++i;
        i += pattern_[i] == '\\' && i + 1 < pattern_.size() ? 1U : 0U;
        high = pattern_[i];
        ++i;
      }
      found = found || within(low, c, high) ||
              (ignore_case_ && (within(low, lower(c), high) || within(low, upper(c), high)));
    }
    if (i >= pattern_.size()) {
      return false;
    }
    p_ = i + 1;
    return found != others;
  }
  [[nodiscard]] static constexpr bool within(char low, char c, char high) noexcept {
    return static_cast<unsigned char>(low) <= static_cast<unsigned char>(c) &&
           static_cast<unsigned char>(c) <= static_cast<unsigned char>(high);
  }
  [[nodiscard]] static constexpr char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  }
  [[nodiscard]] static constexpr char upper(char c) noexcept {
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  }
  [[nodiscard]] constexpr bool same(char a, char b) const noexcept {
    return a == b || (ignore_case_ && lower(a) == lower(b));
  }

  string_view pattern_;
  string_view text_;
  std::size_t p_{0};
  std::size_t t_{0};
  std::size_t star_p_{none}; // behind the last star, and where its part of the text ends
  std::size_t star_t_{0};
  std::size_t any_p_{none}; // the same for the last one that is for whole paths
  std::size_t any_t_{0};
  bool slash_{false};
  bool path_;
  bool ignore_case_;
};

} // namespace detail

/** @brief Whether all of @p text is as @p pattern says; see the file comment. */
[[nodiscard]] constexpr bool glob_match(string_view pattern, string_view text, glob_options options = {}) noexcept {
  return detail::glob_matcher(pattern, text, false, options).run();
}
/** @brief The same for paths: only two stars match a `/`, and two stars with a slash behind them also no directory. */
[[nodiscard]] constexpr bool glob_match_path(string_view pattern, string_view path,
                                             glob_options options = {}) noexcept {
  return detail::glob_matcher(pattern, path, true, options).run();
}

} // namespace reloco
