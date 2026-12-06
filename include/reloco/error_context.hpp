// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file error_context.hpp
 * @brief Rust `anyhow::Context`-style error notes, without heap allocation.
 *
 * Why it exists: `reloco::error` is only a code such as `out_of_range`. By the time it reaches the top of a call
 * stack, nobody knows *which* step failed ("reading the header"? "parsing the length"?). `error_chain<Depth>` carries
 * the original code plus a short list of notes that each layer adds on the way up, so a log line can say
 * `error 7: parsing length: reading header`.
 *
 * ```cpp
 * reloco::chained_result<Header> read_header(Stream &s) {
 *   return reloco::with_context(parse_header(s), "reading header");   // result<Header> -> chained_result<Header>
 * }
 * reloco::chained_result<Config> load(Stream &s) {
 *   return reloco::with_context(read_header(s), "loading config");    // appends a second note
 * }
 * ```
 *
 * Rules that keep it safe for kernels and embedded code:
 * - No heap use. The chain is a fixed array of `Depth` pointers (default 4).
 * - Notes must be string literals (static lifetime): the chain stores the pointer, not a copy.
 * - Error paths must not fail. When the chain is full the *oldest* note is dropped and `truncated()` becomes true.
 * - `error` converts implicitly into a chain (no notes), and a chain converts explicitly back with `code()`, so
 *   existing `result<T>` code keeps working.
 *
 * Printing: `write_to(sink)` emits `error <code>: <newest note>: ... : <oldest note>` (cause last, like `anyhow`).
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "fmt.hpp"

#include <cstddef>
#include <utility>

namespace reloco {

/** @brief An `error` code plus up to @p Depth static-string notes describing the path it travelled. */
template <std::size_t Depth = 4> class error_chain {
  static_assert(Depth > 0, "an error_chain needs room for at least one note");

public:
  // NOLINTNEXTLINE(reloco-explicit-conversion): an error is an error_chain with no notes; implicit on purpose.
  constexpr error_chain(error code) noexcept : code_(code) {}

  /** @brief The original (root cause) error code. */
  [[nodiscard]] constexpr error code() const noexcept { return code_; }

  /** @brief Explicit conversion back to the plain code, for APIs that only know `error`. */
  [[nodiscard]] constexpr explicit operator error() const noexcept { return code_; }

  /** @brief Number of notes currently stored (at most `Depth`). */
  [[nodiscard]] constexpr std::size_t size() const noexcept { return count_; }

  /** @brief True if older notes were dropped because the chain was full. */
  [[nodiscard]] constexpr bool truncated() const noexcept { return truncated_; }

  /** @brief The @p i-th note, newest first (`note(0)` is the outermost layer). */
  // NOLINTNEXTLINE(reloco-ref-qualified-member): returns a static string literal, not storage owned by the chain.
  [[nodiscard]] constexpr const char *RELOCO_STATIC_STR note(std::size_t i) const noexcept {
    RELOCO_ASSERT(i < count_, "error_chain note index out of range");
    return notes_[count_ - 1 - i];
  }

  /** @brief Adds a note (a string literal) as the newest one; drops the oldest if full. */
  constexpr error_chain &with_context(const char *RELOCO_STATIC_STR text) & noexcept {
    RELOCO_ASSERT(text != nullptr, "error_chain note must not be null");
    if (count_ == Depth) {
      for (std::size_t i = 1; i < Depth; ++i) {
        notes_[i - 1] = notes_[i];
      }
      --count_;
      truncated_ = true;
    }
    notes_[count_] = text;
    ++count_;
    return *this;
  }

  [[nodiscard]] constexpr error_chain &&with_context(const char *RELOCO_STATIC_STR text) && noexcept {
    with_context(text);
    return std::move(*this);
  }

  /** @brief Writes `error <code>: <newest note>: ...: <oldest note>` to @p out. */
  void write_to(const sink &out) const noexcept {
    out.write("error ");
    write_number(out, static_cast<unsigned>(code_));
    for (std::size_t i = 0; i < count_; ++i) {
      out.write(": ");
      out.write(string_view(note(i)));
    }
    if (truncated_) {
      out.write(": ...");
    }
  }

private:
  static void write_number(const sink &out, unsigned value) noexcept {
    array<char, 12> digits{};
    std::size_t n = 0;
    do {
      digits[n++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value != 0);
    while (n > 0) {
      out.put(digits[--n]);
    }
  }

  error code_;
  array<const char *, Depth> notes_{};
  std::size_t count_{0};
  bool truncated_{false};
};

/** @brief `expected<T, error_chain<D>>`: a result whose error remembers where it came from. */
template <typename T, std::size_t D = 4> using chained_result = expected<T, error_chain<D>>;

/** @brief Upgrades a plain `result<T>` to a `chained_result<T>`, adding @p note if it holds an error. */
template <std::size_t D = 4, typename T>
[[nodiscard]] chained_result<T, D> with_context(result<T> &&res, const char *RELOCO_STATIC_STR note) noexcept {
  if (res.has_value()) {
    if constexpr (std::is_void_v<T>) {
      return chained_result<T, D>();
    } else {
      return chained_result<T, D>(std::move(res.value()));
    }
  }
  return unexpected(error_chain<D>(res.error()).with_context(note));
}

/** @brief Appends @p note to an existing `chained_result`'s error; success passes through untouched. */
template <typename T, std::size_t D>
[[nodiscard]] chained_result<T, D> with_context(chained_result<T, D> &&res,
                                                const char *RELOCO_STATIC_STR note) noexcept {
  if (res.has_value()) {
    return std::move(res);
  }
  error_chain<D> chain(res.error());
  chain.with_context(note);
  return unexpected(std::move(chain));
}

} // namespace reloco
