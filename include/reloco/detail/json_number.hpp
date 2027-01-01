// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file detail/json_number.hpp
 * @brief The numbers of `json`, whatever their type is, compared by value and exactly. */

#include "../json.hpp"
#include "../optional.hpp"

#include <cstdint>

namespace reloco::detail {

/** @brief A number as it is, for exact comparisons: `bits * 2^exponent`. */
struct json_number {
  bool negative{false};
  std::uint64_t bits{0}; // odd, or 0
  int exponent{0};

  static constexpr json_number of(bool negative, std::uint64_t bits, int exponent) noexcept {
    if (bits == 0) {
      return {};
    }
    while (bits % 2U == 0) {
      bits /= 2U;
      ++exponent;
    }
    return {negative, bits, exponent};
  }
  /** @brief Of a value that is a number; nothing for NaN and infinities. */
  [[nodiscard]] static optional<json_number> of(const json &j) noexcept {
    if (const auto u = j.get<std::uint64_t>()) {
      return of(false, *u, 0);
    }
    if (const auto i = j.get<std::int64_t>()) {
      return of(true, std::uint64_t{0} - static_cast<std::uint64_t>(*i), 0);
    }
    const auto f = j.float_bits();
    if (!f || (*f >> 52U & 0x7FFU) == 0x7FFU) {
      return nullopt;
    }
    const auto biased = static_cast<int>(*f >> 52U & 0x7FFU);
    const std::uint64_t fraction = *f & ((std::uint64_t{1} << 52U) - 1U);
    return of(*f >> 63U != 0, biased == 0 ? fraction : fraction | std::uint64_t{1} << 52U,
              (biased == 0 ? 1 : biased) - 1075);
  }
  [[nodiscard]] constexpr bool is_integer() const noexcept { return exponent >= 0; }
  /** @brief -1, 0 or 1. */
  [[nodiscard]] constexpr int compare(const json_number &o) const noexcept {
    if (bits == 0 || o.bits == 0 || negative != o.negative) {
      const int a = bits == 0 ? 0 : negative ? -1 : 1;
      const int b = o.bits == 0 ? 0 : o.negative ? -1 : 1;
      return a < b ? -1 : a > b ? 1 : 0;
    }
    json_number a = *this;
    json_number b = o;
    a.to_top();
    b.to_top();
    const int way = negative ? -1 : 1;
    if (a.exponent != b.exponent) {
      return a.exponent < b.exponent ? -way : way;
    }
    return a.bits < b.bits ? -way : a.bits > b.bits ? way : 0;
  }

private:
  constexpr void to_top() noexcept {
    while (bits >> 63U == 0) {
      bits *= 2U;
      --exponent;
    }
  }
};

} // namespace reloco::detail
