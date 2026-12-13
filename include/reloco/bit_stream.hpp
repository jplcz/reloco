// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file bit_stream.hpp
 * @brief Bounds-checked bit-level reading (`bit_reader`) and writing (`bit_writer`) over a caller-owned byte buffer.
 *
 * The bit counterparts of `byte_cursor.hpp`: fields of any width from 1 to 64 bits, packed with no regard for byte
 * boundaries, as in Huffman codes, compressed formats, hardware register dumps and packed radio or network headers.
 * Nothing allocates; every operation is all-or-nothing (on failure the position is unchanged and the writer's buffer
 * untouched), and running out of data or room is `error::out_of_bounds`.
 *
 * Formats disagree on bit order within a byte, so it is a template parameter:
 * - `bit_order::msb_first`: the first bit is bit 7 of byte 0, and a multi-bit field is stored most significant bit
 *   first. Used by most network protocols, JPEG, H.264, and structo's debug symbol table.
 * - `bit_order::lsb_first`: the first bit is bit 0 of byte 0, and a field is stored least significant bit first.
 *   Used by DEFLATE (zlib, gzip, PNG) and LZ4-style formats.
 * Either way `read_bits(n)` returns the field as an unsigned number, so a field written with `write_bits(v, n)` reads
 * back as `v`.
 *
 * @code
 * reloco::array<std::byte, 4> buf{};
 * reloco::bit_writer<> w(buf.as_span());
 * (void)w.write_bits(0b101, 3);
 * (void)w.write_bits(0x1F, 5);
 * reloco::bit_reader<> r(w.written());
 * auto v = r.read_bits(3); // 0b101
 * @endcode
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The order of bits within each byte, and of a field's bits in the stream. */
enum class bit_order {
  msb_first, ///< Bit 7 first; fields most significant bit first.
  lsb_first, ///< Bit 0 first; fields least significant bit first.
};

namespace detail {

template <bit_order Order> [[nodiscard]] constexpr unsigned bit_shift_in_byte(std::size_t bit_pos) noexcept {
  const auto in_byte = static_cast<unsigned>(bit_pos % 8U);
  return Order == bit_order::msb_first ? 7U - in_byte : in_byte;
}

} // namespace detail

/** @brief Reads bit fields from a byte span. A small view: copy it to save a position. */
template <bit_order Order = bit_order::msb_first> class RELOCO_POINTER bit_reader {
public:
  /** @brief Reads @p data from its first bit, or from byte @p start_byte (which must be within @p data). */
  explicit constexpr bit_reader(span<const std::byte> data RELOCO_LIFETIMEBOUND, std::size_t start_byte = 0) noexcept
      : data_(data), bit_pos_(start_byte * 8U) {
    RELOCO_ASSERT(start_byte <= data.size(), "bit_reader: start_byte past the end");
  }

  /** @brief Bits consumed from the start of the span. */
  [[nodiscard]] constexpr std::size_t bit_position() const noexcept { return bit_pos_; }
  /** @brief Bits left to read. */
  [[nodiscard]] constexpr std::size_t bits_remaining() const noexcept { return data_.size() * 8U - bit_pos_; }
  /** @brief The byte holding the next bit; after `align()`, the next whole byte to read. */
  [[nodiscard]] constexpr std::size_t byte_position() const noexcept { return bit_pos_ / 8U; }
  /** @brief Whether the next bit starts a byte. */
  [[nodiscard]] constexpr bool is_aligned() const noexcept { return bit_pos_ % 8U == 0; }

  /** @brief Reads one bit. */
  [[nodiscard]] result<bool> read_bit() noexcept {
    if (bits_remaining() == 0)
      return reloco::unexpected(error::out_of_bounds);
    return take_bit();
  }

  /** @brief Reads an @p count -bit field (0 to 64) as an unsigned number. */
  [[nodiscard]] result<std::uint64_t> read_bits(unsigned count) noexcept {
    if (count > 64)
      return reloco::unexpected(error::invalid_argument);
    if (count > bits_remaining())
      return reloco::unexpected(error::out_of_bounds);
    std::uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) {
      const std::uint64_t bit = take_bit() ? 1U : 0U;
      if constexpr (Order == bit_order::msb_first)
        value = (value << 1U) | bit;
      else
        value |= bit << i;
    }
    return value;
  }

  /** @brief Like `read_bits`, without consuming the bits. */
  [[nodiscard]] result<std::uint64_t> peek_bits(unsigned count) const noexcept {
    bit_reader copy = *this;
    return copy.read_bits(count);
  }

  /** @brief Skips @p count bits. */
  [[nodiscard]] result<void> skip_bits(std::size_t count) noexcept {
    if (count > bits_remaining())
      return reloco::unexpected(error::out_of_bounds);
    bit_pos_ += count;
    return {};
  }

  /** @brief Skips to the start of the next byte, unless already there. */
  constexpr void align() noexcept { bit_pos_ = (bit_pos_ + 7U) / 8U * 8U; }

private:
  constexpr bool take_bit() noexcept {
    const auto byte = static_cast<unsigned>(static_cast<std::uint8_t>(data_[bit_pos_ / 8U]));
    const bool bit = ((byte >> detail::bit_shift_in_byte<Order>(bit_pos_)) & 1U) != 0;
    ++bit_pos_;
    return bit;
  }

  span<const std::byte> data_;
  std::size_t bit_pos_;
};

/** @brief Writes bit fields into a byte span. Bits past the written position keep their prior values until written. */
template <bit_order Order = bit_order::msb_first> class RELOCO_POINTER bit_writer {
public:
  explicit constexpr bit_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  /** @brief Bits written so far. */
  [[nodiscard]] constexpr std::size_t bit_position() const noexcept { return bit_pos_; }
  /** @brief Bits of room left. */
  [[nodiscard]] constexpr std::size_t bits_remaining() const noexcept { return out_.size() * 8U - bit_pos_; }
  /** @brief Bytes touched so far, the last one possibly partial. */
  [[nodiscard]] constexpr std::size_t bytes_used() const noexcept { return (bit_pos_ + 7U) / 8U; }
  /** @brief Whether the next bit starts a byte. */
  [[nodiscard]] constexpr bool is_aligned() const noexcept { return bit_pos_ % 8U == 0; }
  /** @brief The bytes touched so far (`bytes_used()` of them). */
  [[nodiscard]] span<const std::byte> written() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(out_).first(bytes_used());
  }

  /** @brief Writes one bit. */
  [[nodiscard]] result<void> write_bit(bool bit) noexcept {
    if (bits_remaining() == 0)
      return reloco::unexpected(error::out_of_bounds);
    put_bit(bit);
    return {};
  }

  /** @brief Writes the low @p count bits (0 to 64) of @p value. Higher bits of @p value must be zero. */
  [[nodiscard]] result<void> write_bits(std::uint64_t value, unsigned count) noexcept {
    if (count > 64 || (count < 64 && (value >> count) != 0))
      return reloco::unexpected(error::invalid_argument);
    if (count > bits_remaining())
      return reloco::unexpected(error::out_of_bounds);
    for (unsigned i = 0; i < count; ++i) {
      const unsigned which = Order == bit_order::msb_first ? count - 1U - i : i;
      put_bit(((value >> which) & 1U) != 0);
    }
    return {};
  }

  /** @brief Pads with zero bits to the next byte boundary. Always fits: the partial byte is already in the buffer. */
  constexpr void align() noexcept {
    while (!is_aligned())
      put_bit(false);
  }

private:
  constexpr void put_bit(bool bit) noexcept {
    const std::size_t index = bit_pos_ / 8U;
    const unsigned mask = 1U << detail::bit_shift_in_byte<Order>(bit_pos_);
    auto byte = static_cast<unsigned>(static_cast<std::uint8_t>(out_[index]));
    byte = bit ? (byte | mask) : (byte & ~mask);
    out_[index] = static_cast<std::byte>(byte & 0xFFU);
    ++bit_pos_;
  }

  span<std::byte> out_;
  std::size_t bit_pos_ = 0;
};

} // namespace reloco
