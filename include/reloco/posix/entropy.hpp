// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file entropy.hpp
 * @brief Random bytes from the operating system, fit for keys. Empty unless `RELOCO_HAS_POSIX_OS`.
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../span.hpp"
#include <cstddef>
#include <type_traits>
#if __has_include(<sys/random.h>)
#include <sys/random.h>
#endif

namespace reloco::posix {

/** @brief Fills @p out from the system's generator, waiting early in boot until it is seeded (`getentropy`). */
[[nodiscard]] inline result<void> fill_random(span<std::byte> out) noexcept {
  constexpr std::size_t most = 256; // what one getentropy call gives
  RELOCO_FAULT_FAIL(fault::random_fill, error::io_error);
  while (!out.empty()) {
    const span<std::byte> part = out.first(out.size() < most ? out.size() : most);
    RELOCO_UNSAFE("getentropy writes part.size() bytes to part") {
      if (::getentropy(part.data(), part.size()) != 0) {
        return reloco::unexpected(from_errno(errno));
      }
    }
    out = out.subspan(part.size());
  }
  return {};
}

/** @brief A random `T`, every value equally likely. */
template <typename T> [[nodiscard]] result<T> random_value() noexcept {
  static_assert(std::is_integral_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool>,
                "random_value: every bit pattern must be a value, so T is an integer other than bool");
  T value{};
  if (const result<void> r = fill_random(span<T>(&value, 1).as_writable_bytes()); !r) {
    return reloco::unexpected(r.error());
  }
  return value;
}

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
