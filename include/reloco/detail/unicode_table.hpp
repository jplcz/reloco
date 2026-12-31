// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unicode_table.hpp
 * @brief Looking up what the generated tables of `unicode_*_table.hpp` say about a code point.
 */

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/** @brief The value of @p Table for @p cp, in three steps: the part of the middle table, the block, and the value. */
template <typename Table> [[nodiscard]] constexpr std::uint8_t unicode_value(char32_t cp) noexcept {
  if (cp >= Table::end) {
    return Table::rest;
  }
  const auto p = static_cast<std::size_t>(cp);
  constexpr std::size_t in_block = (std::size_t{1} << Table::low_bits) - 1U;
  constexpr std::size_t in_part = (std::size_t{1} << Table::middle_bits) - 1U;
  const std::size_t part = Table::top[p >> (Table::low_bits + Table::middle_bits)];
  const std::size_t block = Table::middle[(part << Table::middle_bits) + (p >> Table::low_bits & in_part)];
  return Table::values[(block << Table::low_bits) + (p & in_block)];
}

} // namespace reloco::detail
