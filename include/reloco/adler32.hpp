// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file adler32.hpp
 * @brief Adler-32 (RFC 1950), the checksum zlib streams end with: weaker than a CRC but cheaper to compute.
 *
 * Same interface as the `crc.hpp` presets: incremental `update`, `value`, `resume` to continue a value computed
 * elsewhere (zlib's `adler32(prev, ...)`), and one-shot `compute`. Fully `constexpr`.
 *
 * @code
 * std::uint32_t whole = reloco::adler32::compute(bytes);
 * std::uint32_t more = reloco::adler32::resume(whole).update(tail).value();
 * @endcode
 */

#include "byte_like.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief Adler-32: two sums modulo 65521, `value() == (b << 16) | a`. */
class adler32 {
public:
  using value_type = std::uint32_t;

  /** @brief A fresh computation (value 1). */
  constexpr adler32() noexcept = default;

  /** @brief Continues a computation whose current `value()` was @p value. */
  [[nodiscard]] static constexpr adler32 resume(value_type value) noexcept {
    adler32 c;
    c.a_ = value & 0xFFFFU;
    c.b_ = value >> 16U;
    return c;
  }

  /** @brief Feeds @p data. */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  constexpr adler32 &update(span<B> data) & noexcept RELOCO_LIFETIMEBOUND {
    std::size_t i = 0;
    const std::size_t n = data.size();
    while (i < n) {
      // 5552 bytes is the most that can be summed before b can overflow 32 bits (zlib's NMAX).
      const std::size_t chunk_end = n - i > nmax ? i + nmax : n;
      for (; i < chunk_end; ++i) {
        a_ += static_cast<unsigned char>(data[i]);
        b_ += a_;
      }
      a_ %= mod;
      b_ %= mod;
    }
    return *this;
  }

  /** @brief Feeds @p data (rvalue chaining: `adler32::resume(v).update(x).value()`). */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  [[nodiscard]] constexpr adler32 &&update(span<B> data) && noexcept RELOCO_LIFETIMEBOUND {
    update(data);
    return static_cast<adler32 &&>(*this);
  }

  /** @brief Feeds one byte. */
  constexpr adler32 &update_byte(unsigned char byte) & noexcept RELOCO_LIFETIMEBOUND {
    a_ = (a_ + byte) % mod;
    b_ = (b_ + a_) % mod;
    return *this;
  }

  /** @brief The checksum of everything fed so far. Feeding may continue afterwards. */
  [[nodiscard]] constexpr value_type value() const noexcept { return (b_ << 16U) | a_; }

  /** @brief Starts over. */
  constexpr void reset() noexcept {
    a_ = 1;
    b_ = 0;
  }

  /** @brief The checksum of @p data in one call. */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  [[nodiscard]] static constexpr value_type compute(span<B> data) noexcept {
    adler32 c;
    c.update(data);
    return c.value();
  }

private:
  static constexpr std::uint32_t mod = 65521;
  static constexpr std::size_t nmax = 5552;
  std::uint32_t a_ = 1;
  std::uint32_t b_ = 0;
};

} // namespace reloco
