// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_priority.hpp
 * @brief How urgent a request is, as the header `priority` says it (RFC 9218). `http3.hpp` keeps to it by itself.
 *
 * @code
 * http::priority p = http::read_priority("u=1, i").value_or({});      // urgency 1, and parts are of use
 * headers[n++] = {"priority", http::priority_text(p).view()};         // the text has to stay until that is sent
 * @endcode
 */

#include "array.hpp"
#include "detail/compat.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::http {

struct priority {
  std::uint8_t urgency{3}; ///< From 0, before all others, to 7.
  bool incremental{false}; ///< Parts of it are of use already: send it at the same time as others like it.
};

/** @brief The value of the header for a priority. */
class priority_text {
public:
  constexpr explicit priority_text(priority p) noexcept {
    text_[2] = static_cast<char>('0' + (p.urgency < 7U ? p.urgency : 7U));
    size_ = p.incremental ? 6 : 3;
  }
  [[nodiscard]] constexpr string_view view() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(text_.as_span()).substr(0, size_);
  }

private:
  array<char, 6> text_{{'u', '=', '3', ',', ' ', 'i'}};
  std::size_t size_{3};
};

namespace detail {

/** @brief Reads a dictionary of RFC 9651, as far as it is about priorities. */
class RELOCO_POINTER priority_reader {
public:
  constexpr explicit priority_reader(string_view text RELOCO_LIFETIMEBOUND) noexcept : text_(text) {}

  [[nodiscard]] constexpr bool read(priority &p) noexcept {
    skip(false);
    while (at_ < text_.size()) {
      const string_view name = key();
      if (name.empty()) {
        return false;
      }
      value v;
      v.boolean = true;
      v.number = 1;
      if (peek() == '=') {
        ++at_;
        v = peek() == '(' ? list() : item();
      }
      if (!v.good || !parameters()) {
        return false;
      }
      if (name == "u") { // what makes no sense is as if it was not there
        p.urgency = !v.boolean && v.whole && v.number <= 7U ? static_cast<std::uint8_t>(v.number) : priority().urgency;
      } else if (name == "i") {
        p.incremental = v.boolean && v.number == 1;
      }
      skip(true);
      if (at_ == text_.size()) {
        return true;
      }
      if (text_[at_] != ',') {
        return false;
      }
      ++at_;
      skip(true);
      if (at_ == text_.size()) {
        return false; // a comma at the end
      }
    }
    return true;
  }

private:
  struct value {
    bool good{true};
    bool boolean{false};
    bool whole{false};
    std::uint32_t number{0};
  };
  static constexpr value wrong() noexcept {
    value v;
    v.good = false;
    return v;
  }
  [[nodiscard]] constexpr char peek() const noexcept { return at_ < text_.size() ? text_[at_] : '\0'; }
  [[nodiscard]] static constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
  [[nodiscard]] static constexpr bool is_small(char c) noexcept { return c >= 'a' && c <= 'z'; }
  [[nodiscard]] static constexpr bool is_letter(char c) noexcept { return is_small(c) || (c >= 'A' && c <= 'Z'); }
  constexpr void skip(bool tabs) noexcept {
    while (peek() == ' ' || (tabs && peek() == '\t')) {
      ++at_;
    }
  }
  [[nodiscard]] constexpr string_view key() noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t begin = at_;
    if (is_small(peek()) || peek() == '*') {
      while (is_small(peek()) || is_digit(peek()) || peek() == '_' || peek() == '-' || peek() == '.' || peek() == '*') {
        ++at_;
      }
    }
    return text_.substr(begin, at_ - begin);
  }
  [[nodiscard]] constexpr value number() noexcept {
    value v;
    const bool negative = peek() == '-';
    at_ += negative ? 1U : 0U;
    std::size_t digits = 0;
    for (; is_digit(peek()) && digits < 16; ++digits) {
      v.number = v.number > 1000 ? v.number : v.number * 10U + static_cast<std::uint32_t>(peek() - '0');
      ++at_;
    }
    v.whole = !negative || v.number == 0;
    v.good = digits != 0 && digits < 16;
    if (peek() == '.') {
      ++at_;
      v.whole = false;
      v.good = v.good && is_digit(peek());
      while (is_digit(peek())) {
        ++at_;
      }
    }
    return v;
  }
  [[nodiscard]] constexpr value item() noexcept {
    const char c = peek();
    if (is_digit(c) || c == '-') {
      return number();
    }
    value v;
    if (c == '@') {
      ++at_;
      v = number();
      v.good = v.good && v.whole;
      v.whole = false;
      return v;
    }
    ++at_;
    if (c == '?') {
      v.boolean = true;
      v.number = peek() == '1' ? 1U : 0U;
      v.good = peek() == '0' || peek() == '1';
      ++at_;
      return v;
    }
    if (c == '"' || c == ':') {
      while (at_ < text_.size() && peek() != c) {
        at_ += c == '"' && peek() == '\\' ? 2U : 1U;
      }
      v.good = at_ < text_.size();
      ++at_;
      return v;
    }
    v.good = is_letter(c) || c == '*';
    while (is_letter(peek()) || is_digit(peek()) || is_mark(peek())) {
      ++at_;
    }
    return v;
  }
  [[nodiscard]] static constexpr bool is_mark(char c) noexcept {
    return c != '\0' && string_view("!#$%&'*+-.^_`|~:/").find(c) != string_view::npos;
  }
  [[nodiscard]] constexpr value list() noexcept {
    ++at_;
    for (;;) {
      skip(false);
      if (peek() == ')') {
        ++at_;
        return {};
      }
      if (at_ >= text_.size() || !item().good || !parameters() || (peek() != ' ' && peek() != ')')) {
        return wrong();
      }
    }
  }
  [[nodiscard]] constexpr bool parameters() noexcept {
    while (peek() == ';') {
      ++at_;
      skip(false);
      if (key().empty()) {
        return false;
      }
      if (peek() == '=') {
        ++at_;
        if (!item().good) {
          return false;
        }
      }
    }
    return at_ <= text_.size();
  }

  string_view text_;
  std::size_t at_{0};
};

} // namespace detail

/** @brief Reads the value of a header `priority`; what it does not say is as in @p otherwise. Nothing if it is not
 * well-formed: then it is to be ignored. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 optional<priority> read_priority(string_view text,
                                                                         priority otherwise = {}) noexcept {
  if (!detail::priority_reader(text).read(otherwise)) {
    return nullopt;
  }
  return otherwise;
}

} // namespace reloco::http
