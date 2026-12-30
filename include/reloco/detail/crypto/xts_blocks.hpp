// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file xts_blocks.hpp
 * @brief XTS for libraries that only have AES in ECB mode. */

#include "../../span.hpp"

#include "xts_kind.hpp"

#include "../../endian.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::detail {

/**
 * @brief An XTS engine from one for blocks, a class with
 *
 * @code
 * bool begin(span<const std::byte> data_key, span<const std::byte> tweak_key) noexcept;
 * bool encrypt_tweak(xts_tweak &tweak) noexcept;                    // one block, with the second key
 * bool blocks(bool encrypting, span<std::byte> data) noexcept;      // each block on its own, with the first key
 * @endcode
 */
template <typename Blocks> class xts_over_blocks {
public:
  static constexpr const char *name = Blocks::name;
  static constexpr bool supported = true;

  xts_over_blocks() noexcept = default;
  xts_over_blocks(const xts_over_blocks &) = delete;
  xts_over_blocks &operator=(const xts_over_blocks &) = delete;
  ~xts_over_blocks() = default;

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    return blocks_.begin(key.first(key.size() / 2), key.subspan(key.size() / 2));
  }
  [[nodiscard]] bool crypt(bool encrypting, const xts_tweak &tweak, span<std::byte> data) noexcept {
    xts_tweak first = tweak;
    if (!blocks_.encrypt_tweak(first)) {
      return false;
    }
    mask(first, data);
    if (!blocks_.blocks(encrypting, data)) {
      return false;
    }
    mask(first, data);
    return true;
  }

private:
  /** @brief XORs each block with a mask: the first one times a power of x in GF(2^128). */
  static void mask(const xts_tweak &first, span<std::byte> data) noexcept {
    std::uint64_t low = try_load<std::uint64_t, byte_order::little>(first.as_span()).value();
    std::uint64_t high = try_load<std::uint64_t, byte_order::little>(first.as_span().subspan(8)).value();
    for (; data.size() >= 16; data = data.subspan(16)) {
      try_store<byte_order::little>(data, try_load<std::uint64_t, byte_order::little>(data).value() ^ low).value();
      const span<std::byte> rest = data.subspan(8);
      try_store<byte_order::little>(rest, try_load<std::uint64_t, byte_order::little>(rest).value() ^ high).value();
      const std::uint64_t carry = std::uint64_t{0} - (high >> 63U);
      high = high << 1U | low >> 63U;
      low = low << 1U ^ (carry & 0x87U);
    }
  }

  Blocks blocks_{};
};

} // namespace reloco::detail
