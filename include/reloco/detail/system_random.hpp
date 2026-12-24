// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file system_random.hpp
 * @brief `mix_system_random`: strengthens the default masking cookies with the system's random generator, where a
 * hosted build has one. Kept apart from posix/entropy.hpp so that the masking headers stay light.
 */

#include "../lifetime.hpp"
#include "compat.hpp"
#include <cstdint>

#if RELOCO_HAS_POSIX_OS
#include <cerrno>
#include <unistd.h>
#if __has_include(<sys/random.h>)
#include <sys/random.h>
#endif
#endif

namespace reloco::detail {

/**
 * @brief @p weak combined with 64 random bits from the system (`getentropy`): unpredictable even to someone who knows
 * @p weak. Returns @p weak unchanged where there is no such call (`RELOCO_HAS_POSIX_OS` is 0) or it fails, as in a
 * sandbox. Leaves `errno` alone, because cookies are made on first use, in the middle of unrelated code.
 */
[[nodiscard]] inline std::uint64_t mix_system_random(std::uint64_t weak) noexcept {
#if RELOCO_HAS_POSIX_OS
  const int saved = errno;
  std::uint64_t random = 0;
  RELOCO_UNSAFE("getentropy writes the sizeof(random) bytes of random") {
    if (::getentropy(&random, sizeof(random)) != 0) {
      random = 0;
    }
  }
  errno = saved;
  return weak ^ random;
#else
  return weak;
#endif
}

} // namespace reloco::detail
