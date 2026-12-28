// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kdf_parameters.hpp
 * @brief What the engines of `password.hpp` have in common. */

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

inline constexpr std::size_t kdf_max_input = 1024;

/** @brief Of scrypt: 128 * n * r bytes of memory, p times. All are checked: they are not 0, and the size fits. */
struct scrypt_parameters {
  std::uint64_t n{0}; ///< A power of two.
  std::uint32_t r{0};
  std::uint32_t p{0};
};

} // namespace reloco::detail
