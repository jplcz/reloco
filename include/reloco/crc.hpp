// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file crc.hpp
 * @brief Cyclic redundancy checks: one `constexpr` engine for any CRC of
 * 8 to 64 bits, described by its Rocksoft/"CRC catalogue" parameters, and
 * the common presets.
 *
 * | Preset              | Catalogue name     | Used by                                |
 * |---------------------|--------------------|----------------------------------------|
 * | `crc8`              | CRC-8/SMBUS        | SMBus PEC, many sensors                |
 * | `crc16_ccitt_false` | CRC-16/IBM-3740    | "CCITT-FALSE": framing, flash images   |
 * | `crc16_xmodem`      | CRC-16/XMODEM      | XMODEM, YMODEM, ZMODEM                 |
 * | `crc16_modbus`      | CRC-16/MODBUS      | Modbus RTU                             |
 * | `crc32`             | CRC-32/ISO-HDLC    | zlib, gzip, PNG, Ethernet, U-Boot      |
 * | `crc32c`            | CRC-32/ISCSI       | iSCSI, SCTP, ext4, Btrfs; SSE4.2 `crc32` |
 * | `crc32_mpeg2`       | CRC-32/MPEG-2      | MPEG transport streams, STM32 CRC unit |
 * | `crc64_xz`          | CRC-64/XZ          | xz, 7-Zip                              |
 * | `crc64_ecma182`     | CRC-64/ECMA-182    | ECMA-182 tape                          |
 *
 * Each preset is a `crc<Params>` with an incremental API, plus a
 * one-shot `compute`:
 *
 * @code
 * std::uint32_t whole = reloco::crc32::compute(bytes);
 *
 * reloco::crc32 running;
 * running.update(header);
 * running.update(payload);
 * std::uint32_t same = running.value();
 *
 * // continue from a value computed elsewhere (zlib's crc32(prev, ...)):
 * std::uint32_t more = reloco::crc32::resume(same).update(tail).value();
 * @endcode
 *
 * `crc<Params>` (`crc_mode::bitwise`) processes one bit at a time with
 * no table: the smallest code, enough for checking images and frames.
 * `crc<Params, crc_mode::table>` uses a 256-entry `constexpr` table
 * (256 x the value size in read-only data) and is several times faster.
 * Both give identical results and work in constant expressions.
 *
 * Input is any byte-like span (`char`, `unsigned char`, `std::uint8_t`,
 * `std::byte`; see `byte_like.hpp`), so a `string_view` or a
 * `span<const std::byte>` works directly.
 */

#include "array.hpp"
#include "byte_like.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/**
 * @brief A CRC's catalogue parameters: register type @p T, @p Width bits,
 * generator polynomial @p Poly (normal form, without the top bit),
 * initial register @p Init, input/output reflection, and final XOR.
 * `check` is the CRC of the ASCII string "123456789", as listed in the
 * catalogue, and is verified at compile time.
 */
template <typename T, unsigned Width, T Poly, T Init, bool RefIn, bool RefOut, T XorOut, T Check> struct crc_params {
  static_assert(std::is_unsigned_v<T>, "crc_params: T must be an unsigned integer type");
  static_assert(Width >= 8 && Width <= static_cast<unsigned>(std::numeric_limits<T>::digits),
                "crc_params: Width must be between 8 and the bits of T");
  using value_type = T;
  static constexpr unsigned width = Width;
  static constexpr T poly = Poly;
  static constexpr T init = Init;
  static constexpr bool refin = RefIn;
  static constexpr bool refout = RefOut;
  static constexpr T xorout = XorOut;
  static constexpr T check = Check;
};

/** @brief How `crc` processes input. */
enum class crc_mode {
  bitwise, ///< No table: smallest code.
  table,   ///< One 256-entry table per CRC: faster.
};

namespace detail {

template <typename T, unsigned Width> constexpr T crc_mask() noexcept {
  return Width == static_cast<unsigned>(std::numeric_limits<T>::digits)
             ? static_cast<T>(~T{0})
             : static_cast<T>((T{1} << (Width % static_cast<unsigned>(std::numeric_limits<T>::digits))) - 1);
}

template <typename T, unsigned Width> constexpr T crc_reflect(T value) noexcept {
  T out = 0;
  for (unsigned i = 0; i < Width; ++i) {
    out = static_cast<T>((static_cast<std::uint64_t>(out) << 1) | (static_cast<std::uint64_t>(value) & 1U));
    value = static_cast<T>(value >> 1);
  }
  return out;
}

/** One input byte through the register, bit by bit. The register is kept reflected when the input is. */
template <typename P>
constexpr typename P::value_type crc_step_bitwise(typename P::value_type reg, unsigned char byte) noexcept {
  using T = typename P::value_type;
  constexpr T mask = crc_mask<T, P::width>();
  if constexpr (P::refin) {
    constexpr T poly = crc_reflect<T, P::width>(P::poly);
    reg = static_cast<T>(reg ^ byte);
    for (int bit = 0; bit < 8; ++bit)
      reg = static_cast<T>((reg & 1U) != 0 ? (reg >> 1) ^ poly : reg >> 1);
  } else {
    constexpr T top = static_cast<T>(T{1} << (P::width - 1));
    reg = static_cast<T>(reg ^ (static_cast<T>(byte) << (P::width - 8)));
    for (int bit = 0; bit < 8; ++bit)
      reg = static_cast<T>(((reg & top) != 0 ? (reg << 1) ^ P::poly : reg << 1) & mask);
  }
  return reg;
}

template <typename P> constexpr array<typename P::value_type, 256> crc_make_table() noexcept {
  using T = typename P::value_type;
  array<T, 256> table{};
  // Entry i is byte i run through an empty register: the step for one byte, whichever end of the register it
  // enters at (crc_step_table aligns the index accordingly).

  for (unsigned i = 0; i < 256; ++i)
    table[i] = crc_step_bitwise<P>(T{0}, static_cast<unsigned char>(i));

  return table;
}

template <typename P> inline constexpr array<typename P::value_type, 256> crc_table = crc_make_table<P>();

template <typename P>
constexpr typename P::value_type crc_step_table(typename P::value_type reg, unsigned char byte) noexcept {
  using T = typename P::value_type;
  constexpr T mask = crc_mask<T, P::width>();
  if constexpr (P::refin) {

    const auto index = static_cast<std::size_t>(static_cast<unsigned>(reg ^ byte) & 0xFFU);
    return static_cast<T>((P::width > 8 ? (reg >> 8) : T{0}) ^ crc_table<P>[index]);

  } else {
    const auto index = static_cast<std::size_t>(static_cast<unsigned>((reg >> (P::width - 8)) ^ byte) & 0xFFU);

    return static_cast<T>(((P::width > 8 ? (reg << 8) : T{0}) ^ crc_table<P>[index]) & mask);
  }
}

} // namespace detail

/** @brief An incremental CRC described by @p Params. */
template <typename Params, crc_mode Mode = crc_mode::bitwise> class crc {
public:
  using params = Params;
  using value_type = typename Params::value_type;

  /** @brief A fresh computation. */
  constexpr crc() noexcept : reg_(start_register()) {}

  /** @brief Continues a computation whose current `value()` was @p value (zlib's `crc32(value, ...)`). */
  [[nodiscard]] static constexpr crc resume(value_type value) noexcept {
    crc c;
    const auto raw = static_cast<value_type>((value ^ Params::xorout) & mask);
    c.reg_ = Params::refout == Params::refin ? raw : detail::crc_reflect<value_type, Params::width>(raw);
    return c;
  }

  /** @brief Feeds @p data. */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  constexpr crc &update(span<B> data) & noexcept RELOCO_LIFETIMEBOUND {
    for (const B &b : data)
      reg_ = step(reg_, static_cast<unsigned char>(b));
    return *this;
  }

  /** @brief Feeds @p data (rvalue chaining: `crc32::resume(v).update(x).value()`). */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  [[nodiscard]] constexpr crc &&update(span<B> data) && noexcept RELOCO_LIFETIMEBOUND {
    update(data);
    return static_cast<crc &&>(*this);
  }

  /** @brief Feeds one byte. */
  constexpr crc &update_byte(unsigned char byte) & noexcept RELOCO_LIFETIMEBOUND {
    reg_ = step(reg_, byte);
    return *this;
  }

  /** @brief The CRC of everything fed so far. Feeding may continue afterwards. */
  [[nodiscard]] constexpr value_type value() const noexcept {
    const value_type out =
        Params::refout == Params::refin ? reg_ : detail::crc_reflect<value_type, Params::width>(reg_);
    return static_cast<value_type>((out ^ Params::xorout) & mask);
  }

  /** @brief Starts over. */
  constexpr void reset() noexcept { reg_ = start_register(); }

  /** @brief The CRC of @p data in one call. */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  [[nodiscard]] static constexpr value_type compute(span<B> data) noexcept {
    crc c;
    c.update(data);
    return c.value();
  }

private:
  static constexpr value_type mask = detail::crc_mask<value_type, Params::width>();

  static constexpr value_type start_register() noexcept {
    return Params::refin ? detail::crc_reflect<value_type, Params::width>(Params::init) : Params::init;
  }

  static constexpr value_type step(value_type reg, unsigned char byte) noexcept {
    if constexpr (Mode == crc_mode::table)
      return detail::crc_step_table<Params>(reg, byte);
    else
      return detail::crc_step_bitwise<Params>(reg, byte);
  }

  value_type reg_;
};

// clang-format off
using crc8_params              = crc_params<std::uint8_t, 8, 0x07, 0x00, false, false, 0x00, 0xF4>;
using crc16_ccitt_false_params = crc_params<std::uint16_t, 16, 0x1021, 0xFFFF, false, false, 0x0000, 0x29B1>;
using crc16_xmodem_params      = crc_params<std::uint16_t, 16, 0x1021, 0x0000, false, false, 0x0000, 0x31C3>;
using crc16_modbus_params      = crc_params<std::uint16_t, 16, 0x8005, 0xFFFF, true, true, 0x0000, 0x4B37>;
using crc32_params             = crc_params<std::uint32_t, 32, 0x04C11DB7, 0xFFFFFFFF, true, true, 0xFFFFFFFF, 0xCBF43926>;
using crc32c_params            = crc_params<std::uint32_t, 32, 0x1EDC6F41, 0xFFFFFFFF, true, true, 0xFFFFFFFF, 0xE3069283>;
using crc32_mpeg2_params       = crc_params<std::uint32_t, 32, 0x04C11DB7, 0xFFFFFFFF, false, false, 0x00000000, 0x0376E6E7>;
using crc64_xz_params          = crc_params<std::uint64_t, 64, 0x42F0E1EBA9EA3693, 0xFFFFFFFFFFFFFFFF, true, true,
                                            0xFFFFFFFFFFFFFFFF, 0x995DC9BBDF1939FA>;
using crc64_ecma182_params     = crc_params<std::uint64_t, 64, 0x42F0E1EBA9EA3693, 0x0, false, false, 0x0,
                                            0x6C40DF5F0B497347>;
// clang-format on

using crc8 = crc<crc8_params>;
using crc16_ccitt_false = crc<crc16_ccitt_false_params>;
using crc16_xmodem = crc<crc16_xmodem_params>;
using crc16_modbus = crc<crc16_modbus_params>;
using crc32 = crc<crc32_params>;
using crc32c = crc<crc32c_params>;
using crc32_mpeg2 = crc<crc32_mpeg2_params>;
using crc64_xz = crc<crc64_xz_params>;
using crc64_ecma182 = crc<crc64_ecma182_params>;

namespace detail {
template <typename P> constexpr bool crc_check_matches() noexcept {
  constexpr array<char, 9> digits{'1', '2', '3', '4', '5', '6', '7', '8', '9'};
  return crc<P>::compute(digits.as_span()) == P::check &&
         crc<P, crc_mode::table>::compute(digits.as_span()) == P::check;
}
static_assert(crc_check_matches<crc8_params>());
static_assert(crc_check_matches<crc16_ccitt_false_params>());
static_assert(crc_check_matches<crc16_xmodem_params>());
static_assert(crc_check_matches<crc16_modbus_params>());
static_assert(crc_check_matches<crc32_params>());
static_assert(crc_check_matches<crc32c_params>());
static_assert(crc_check_matches<crc32_mpeg2_params>());
static_assert(crc_check_matches<crc64_xz_params>());
static_assert(crc_check_matches<crc64_ecma182_params>());
} // namespace detail

} // namespace reloco
