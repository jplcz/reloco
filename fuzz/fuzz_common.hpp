// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// Shared helpers for the fuzz harnesses. Every harness defines LLVMFuzzerTestOneInput; it is linked either with
// libFuzzer (-fsanitize=fuzzer) or with standalone_main.cpp, which replays corpus files without fuzzing.

#include <reloco/error.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

/**
 * @brief Aborts with a message when an invariant does not hold. Unlike `assert`, it stays active in release builds,
 * and the abort is what libFuzzer records as a crash.
 */
#define RELOCO_FUZZ_CHECK(cond)                                                                                        \
  do {                                                                                                                 \
    if (!(cond)) {                                                                                                     \
      std::fprintf(stderr, "%s:%d: fuzz invariant failed: %s\n", __FILE__, __LINE__, #cond);                           \
      std::abort();                                                                                                    \
    }                                                                                                                  \
  } while (false)

/** @brief Like RELOCO_FUZZ_CHECK(r.has_value()) for a `result`, naming the error when it fails. */
#define RELOCO_FUZZ_CHECK_OK(expr)                                                                                     \
  do {                                                                                                                 \
    const auto &reloco_fuzz_r_ = (expr);                                                                               \
    if (!reloco_fuzz_r_) {                                                                                             \
      ::reloco_fuzz::failed_result(__FILE__, __LINE__, #expr, reloco_fuzz_r_.error());                                \
    }                                                                                                                  \
  } while (false)

namespace reloco_fuzz {

RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
[[noreturn]] inline void failed_result(const char *file, int line, const char *expr, reloco::error e) noexcept {
  std::fprintf(stderr, "%s:%d: fuzz invariant failed: %s gave %s\n", file, line, expr, reloco::error_name(e));
  std::abort();
}
RELOCO_END_UNSAFE_BUFFER_USAGE

// The harnesses talk to C-style fuzzer input and to reference libraries that take raw pointers.
RELOCO_BEGIN_UNSAFE_BUFFER_USAGE

/** @brief Consumes control bytes from the front of the input, leaving the rest as the payload. */
class input {
public:
  input(const std::uint8_t *data, std::size_t size) noexcept : data_(data), size_(size) {}

  /** @brief The next byte, or 0 once the input is exhausted. */
  std::uint8_t take_byte() noexcept {
    if (size_ == 0) {
      return 0;
    }
    --size_;
    return *data_++;
  }

  /** @brief The next two bytes as a little-endian value (missing bytes read as 0). */
  std::uint16_t take_u16() noexcept {
    const unsigned lo = take_byte();
    const unsigned hi = take_byte();
    return static_cast<std::uint16_t>(lo | (hi << 8U));
  }

  /** @brief The next eight bytes as a little-endian value (missing bytes read as 0). */
  std::uint64_t take_u64() noexcept {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 64; i += 8) {
      v |= std::uint64_t{take_byte()} << i;
    }
    return v;
  }

  [[nodiscard]] reloco::span<const std::byte> bytes() const noexcept {
    return {reinterpret_cast<const std::byte *>(data_), size_};
  }
  [[nodiscard]] reloco::string_view text() const noexcept {
    return {reinterpret_cast<const char *>(data_), size_};
  }
  [[nodiscard]] const std::uint8_t *data() const noexcept { return data_; }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  const std::uint8_t *data_;
  std::size_t size_;
};

/** @brief A heap buffer of exactly @p n bytes, so ASan catches any write past its end. */
inline std::vector<std::byte> buffer(std::size_t n) { return std::vector<std::byte>(n); }

inline reloco::span<std::byte> out_span(std::vector<std::byte> &b) noexcept { return {b.data(), b.size()}; }
inline reloco::span<const std::byte> in_span(const std::vector<std::byte> &b, std::size_t n) noexcept {
  return {b.data(), n};
}

/** @brief Whether the first @p n bytes of @p a and @p b are equal. */
inline bool same(const void *a, const void *b, std::size_t n) noexcept {
  return n == 0 || std::memcmp(a, b, n) == 0;
}

RELOCO_END_UNSAFE_BUFFER_USAGE

} // namespace reloco_fuzz
