// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file command_line.hpp
 * @brief `command_line`, the program's arguments as string views (Rust's `std::env::args`), with lookups for
 * flags, their values and the words that are neither. */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string_view.hpp"
#include <cstddef>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <type_traits>

namespace reloco {

/**
 * @brief The command line `main` was given, read as string views (Rust's `std::env::args`).
 *
 * `main`'s `argv` is C interop, so making one is unsafe: the caller promises the two are `main`'s own. Everything
 * else is safe: the words are views of strings that last as long as the program, so they outlive the object, and
 * every lookup is bounds-checked. Nothing is copied or allocated. As `args_os`, a word is the bytes the system gave:
 * no encoding is checked.
 *
 * A flag is a word starting with `-`. `value_of("--rows")` finds `--rows 12` and `--rows=12`; `positional(n)` is
 * the n-th word that is neither a flag nor the word after one of the flags it is told take a value. A lone `--`
 * ends the flags: the words after it are positional only.
 *
 * @code
 * int main(int argc, char **argv) {
 *   reloco::command_line args;
 *   RELOCO_UNSAFE("main's own argc and argv") { args = reloco::command_line(argc, argv); }
 *   const int rows = args.integer_of<int>("--rows").value_or(24);
 *   const reloco::optional<reloco::string_view> device = args.positional(0, {"--rows"});
 * }
 * @endcode
 */
class command_line {
public:
  /** @brief No words, not even the program's name. */
  command_line() noexcept = default;

  /** @brief Views @p argc words of @p argv. */
  RELOCO_UNSAFE("argc and argv must be main's own: argv[0..argc) are NUL-terminated strings that stay unchanged "
                "for the rest of the program")
  command_line(int argc, char **argv) noexcept : argv_(argv), argc_(argc > 0 && argv != nullptr ? argc : 0) {}

  /** @brief The words, the program's name included. */
  [[nodiscard]] std::size_t size() const noexcept { return static_cast<std::size_t>(argc_); }
  [[nodiscard]] bool empty() const noexcept { return argc_ == 0; }

  /** @brief Word @p i (0: the program's name); asserts that it is there. */
  [[nodiscard]] string_view operator[](std::size_t i) const noexcept {
    RELOCO_ASSERT(i < size(), "command_line: no such word");
    return word(i);
  }
  /** @brief Word @p i, if there is one. */
  [[nodiscard]] optional<string_view> at(std::size_t i) const noexcept {
    if (i >= size()) {
      return nullopt;
    }
    return word(i);
  }
  /**
   * @brief Iterates the words, the program's name first, as Rust's `Args` does (from either end); each is a
   * `string_view` made as it is read.
   */
  class RELOCO_POINTER iterator {
  public:
    using value_type = string_view;
    using difference_type = std::ptrdiff_t;
    using reference = string_view;
    using iterator_category = std::bidirectional_iterator_tag;

    iterator() noexcept = default;
    [[nodiscard]] string_view operator*() const noexcept { return (*line_)[i_]; }
    iterator &operator++() noexcept {
      ++i_;
      return *this;
    }
    iterator operator++(int) noexcept {
      iterator old = *this;
      ++i_;
      return old;
    }
    iterator &operator--() noexcept {
      --i_;
      return *this;
    }
    iterator operator--(int) noexcept {
      iterator old = *this;
      --i_;
      return old;
    }
    friend bool operator==(const iterator &a, const iterator &b) noexcept { return a.i_ == b.i_; }
    friend bool operator!=(const iterator &a, const iterator &b) noexcept { return a.i_ != b.i_; }

  private:
    friend class command_line;
    iterator(const command_line &line RELOCO_LIFETIMEBOUND, std::size_t i) noexcept : line_(line), i_(i) {}
    optional<const command_line &> line_{};
    std::size_t i_ = 0;
  };
  [[nodiscard]] iterator begin() const noexcept RELOCO_LIFETIMEBOUND { return iterator(*this, 0); }
  [[nodiscard]] iterator end() const noexcept RELOCO_LIFETIMEBOUND { return iterator(*this, size()); }

  /** @brief The program's name, as the system gave it; empty if it gave none. */
  [[nodiscard]] string_view program() const noexcept { return empty() ? string_view() : word(0); }

  /** @brief Whether @p flag is among the arguments (before a lone `--`). */
  [[nodiscard]] bool has(string_view flag) const noexcept {
    for (std::size_t i = 1; i < size(); ++i) {
      const string_view w = word(i);
      if (w == "--") {
        return false;
      }
      if (w == flag) {
        return true;
      }
    }
    return false;
  }

  /** @brief The value given to @p flag: the word after it, or what follows `=` in `flag=value`. The first one wins. */
  [[nodiscard]] optional<string_view> value_of(string_view flag) const noexcept {
    for (std::size_t i = 1; i < size(); ++i) {
      const string_view w = word(i);
      if (w == "--") {
        return nullopt;
      }
      if (w == flag) {
        return i + 1 < size() ? optional<string_view>(word(i + 1)) : nullopt;
      }
      if (w.size() > flag.size() && w.starts_with(flag) && w[flag.size()] == '=') {
        return w.substr(flag.size() + 1);
      }
    }
    return nullopt;
  }

  /**
   * @brief The value given to @p flag as a decimal integer (a leading `-` for a signed type): `not_found` when the
   * flag or its value is missing, `invalid_argument` when the value is not a number, `out_of_range` when it does
   * not fit @p T.
   */
  template <typename T> [[nodiscard]] expected<T, error> integer_of(string_view flag) const noexcept {
    const optional<string_view> v = value_of(flag);
    if (!v) {
      return unexpected(error::not_found);
    }
    return parse_integer<T>(*v);
  }

  /**
   * @brief The @p n-th positional word (from 0): one that is not a flag, nor the word after one of the flags in
   * @p valued. After a lone `--` every word is positional.
   */
  [[nodiscard]] optional<string_view> positional(std::size_t n,
                                                 std::initializer_list<string_view> valued = {}) const noexcept {
    bool flags = true;
    for (std::size_t i = 1; i < size(); ++i) {
      const string_view w = word(i);
      if (flags && w == "--") {
        flags = false;
        continue;
      }
      if (flags && w.size() > 1 && w[0] == '-') {
        for (const string_view v : valued) {
          if (w == v) {
            ++i; // its value is not positional
            break;
          }
        }
        continue;
      }
      if (n == 0) {
        return w;
      }
      --n;
    }
    return nullopt;
  }

  /** @brief @p text as a decimal integer of type @p T, as `integer_of` reads a value. */
  template <typename T> [[nodiscard]] static expected<T, error> parse_integer(string_view text) noexcept {
    static_assert(std::is_integral_v<T> && !std::is_same_v<T, bool>, "command_line: an integer type");
    using U = std::make_unsigned_t<T>;
    bool negative = false;
    if constexpr (std::is_signed_v<T>) {
      if (!text.empty() && text[0] == '-') {
        negative = true;
        text = text.substr(1);
      }
    }
    if (text.empty()) {
      return unexpected(error::invalid_argument);
    }
    // The magnitude allowed: T's maximum, or one more for a negative number.
    const U limit = static_cast<U>(static_cast<U>(std::numeric_limits<T>::max()) + (negative ? 1U : 0U));
    U n = 0;
    for (const char c : text) {
      if (c < '0' || c > '9') {
        return unexpected(error::invalid_argument);
      }
      const U digit = static_cast<U>(c - '0');
      if (n > static_cast<U>(static_cast<U>(limit - digit) / 10U)) {
        return unexpected(error::out_of_range);
      }
      n = static_cast<U>(static_cast<U>(n * 10U) + digit);
    }
    if (negative) {
      // -n in T without overflow: n may be T's minimum's magnitude.
      return n == 0 ? T{0} : static_cast<T>(-static_cast<T>(n - 1) - 1);
    }
    return static_cast<T>(n);
  }

private:
  [[nodiscard]] string_view word(std::size_t i) const noexcept {
    string_view out;
    RELOCO_UNSAFE("i < argc_ (checked by every caller), and argv[i] is a NUL-terminated string that outlives the "
                  "program's use of it (the constructor's promise)") {
      const char *const w = argv_[i];
      out = w != nullptr ? string_view(w, std::strlen(w)) : string_view();
    }
    return out;
  }

  char **argv_ = nullptr; // main's: the constructor's caller vouches for it
  int argc_ = 0;
};

} // namespace reloco
