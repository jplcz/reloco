// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sized_int.hpp
 * @brief Integers whose width is known only at run time, from 1 to @p MaxBits bits: what a compiler needs to compute
 * with the constants of the program that it compiles. No allocation.
 *
 * @code
 * using number = reloco::sized_int<128>;
 * const number a = number::from_signed(12, -5);
 * const number b = number::from_unsigned(12, 4095);     // the same bits as -1
 * a + b;                                                // -6, in 12 bits
 * a.checked_add_unsigned(b);                            // integer_overflow
 * a.divide_signed(b);                                   // result: 5
 * a.sign_extended(100).to_signed();                     // result: -5
 * @endcode
 *
 * The bits have no sign; the operations for which that matters are there twice. The usual ones wrap around, those that
 * begin with `checked_` do not. Two numbers in one operation must have the same width, or it is an error of the program
 * (`RELOCO_ASSERT`). If the width is known when compiling, see `fixed_int.hpp`.
 */

#include "big_uint.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>

namespace reloco {

/** @brief An integer of 1 to @p MaxBits bits; see the file comment. */
template <std::size_t MaxBits = 128> class sized_int {
  static_assert(MaxBits >= 64 && MaxBits % 32 == 0 && MaxBits <= 1U << 20U, "sized_int: a multiple of 32, from 64 on");

public:
  static constexpr unsigned max_width = MaxBits;

  /** @brief 0. */
  constexpr explicit sized_int(unsigned width) noexcept : width_(width) {
    RELOCO_ASSERT(width != 0 && width <= MaxBits, "sized_int: no such width");
  }
  /** @brief The lowest @p width bits of @p value. */
  [[nodiscard]] static constexpr sized_int from_unsigned(unsigned width, std::uint64_t value) noexcept {
    return sized_int(width, number(value));
  }
  [[nodiscard]] static constexpr sized_int from_signed(unsigned width, std::int64_t value) noexcept {
    const sized_int out(width, number(static_cast<std::uint64_t>(value)));
    return width <= 64 ? out : from_unsigned(64, static_cast<std::uint64_t>(value)).sign_extended(width);
  }
  [[nodiscard]] static constexpr sized_int max_unsigned(unsigned width) noexcept { return ~sized_int(width); }
  [[nodiscard]] static constexpr sized_int min_signed(unsigned width) noexcept {
    sized_int out(width);
    out.bits_.set_bit(width - 1);
    return out;
  }
  [[nodiscard]] static constexpr sized_int max_signed(unsigned width) noexcept { return ~min_signed(width); }
  /** @brief Reads decimal digits, or digits of 16 after `0x`, with a `-` in front or not. `out_of_range` if neither a
   * signed nor an unsigned number of this width can be that. */
  [[nodiscard]] static RELOCO_CONSTEXPR20 result<sized_int> parse(unsigned width, string_view text) noexcept {
    sized_int out(width);
    const bool negative = !text.empty() && text[0] == '-';
    text = text.substr(negative ? 1 : 0);
    const bool hex = text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    RELOCO_RETURN_IF_ERROR(hex ? out.bits_.read_hex(text.substr(2)) : out.bits_.read_decimal(text));
    if (out.bits_.bit_length() > width || (negative && out.compare_unsigned(min_signed(width)) > 0)) {
      return reloco::unexpected(error::out_of_range);
    }
    return negative ? -out : out;
  }

  // --- what it is ----------------------------------------------------------------------------------------------------

  [[nodiscard]] constexpr unsigned width() const noexcept { return width_; }
  [[nodiscard]] constexpr bool is_zero() const noexcept { return bits_.is_zero(); }
  /** @brief Whether the highest bit is set. */
  [[nodiscard]] constexpr bool is_negative() const noexcept { return bits_.bit(width_ - 1); }
  [[nodiscard]] constexpr bool bit(unsigned i) const noexcept { return i < width_ && bits_.bit(i); }
  /** @brief The bits as they are, 32 at a time; 0 beyond the width. */
  [[nodiscard]] constexpr std::uint32_t limb(std::size_t i) const noexcept { return bits_.limb(i); }
  [[nodiscard]] constexpr unsigned leading_zeros() const noexcept {
    return width_ - static_cast<unsigned>(bits_.bit_length());
  }
  [[nodiscard]] constexpr unsigned trailing_zeros() const noexcept {
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      if (bits_.limb(i) != 0) {
        return static_cast<unsigned>(i) * 32U + reloco::trailing_zeros(bits_.limb(i));
      }
    }
    return width_;
  }
  [[nodiscard]] constexpr unsigned count_ones() const noexcept {
    unsigned n = 0;
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      n += reloco::count_ones(bits_.limb(i));
    }
    return n;
  }
  /** @brief The number, or `out_of_range` if it needs more than 64 bits. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<std::uint64_t> to_unsigned() const noexcept {
    if (bits_.bit_length() > 64) {
      return reloco::unexpected(error::out_of_range);
    }
    return low64();
  }
  [[nodiscard]] RELOCO_CONSTEXPR20 result<std::int64_t> to_signed() const noexcept {
    const sized_int wide = width_ < 64 ? sign_extended(64) : *this;
    if (wide.width_ > 64 && wide.truncated(64).sign_extended(wide.width_) != wide) {
      return reloco::unexpected(error::out_of_range);
    }
    return static_cast<std::int64_t>(wide.low64());
  }
  /** @brief Room that is always enough for `write_unsigned` and `write_signed`. */
  static constexpr std::size_t text_size = big_uint<MaxBits>::decimal_size + 1;
  /** @brief Writes it as a decimal number at the end of @p out, and gives where it is. `capacity_exceeded` if there is
   * no room. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<string_view>
  write_unsigned(span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    number rest = bits_;
    return rest.write_decimal(out);
  }
  [[nodiscard]] RELOCO_CONSTEXPR20 result<string_view>
  write_signed(span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const string_view digits, magnitude().write_unsigned(out));
    if (!is_negative()) {
      return digits;
    }
    if (digits.size() == out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::size_t at = out.size() - digits.size() - 1;
    out[at] = '-';
    return string_view(out.subspan(at));
  }

  // --- other widths --------------------------------------------------------------------------------------------------

  /** @brief The lowest @p width bits, which is not more than there are. */
  [[nodiscard]] constexpr sized_int truncated(unsigned width) const noexcept {
    RELOCO_ASSERT(width <= width_, "sized_int: truncating makes it narrower");
    return sized_int(width, bits_);
  }
  /** @brief With zeros in front, up to @p width bits, which is not less than there are. */
  [[nodiscard]] constexpr sized_int zero_extended(unsigned width) const noexcept {
    RELOCO_ASSERT(width >= width_, "sized_int: extending makes it wider");
    return sized_int(width, bits_);
  }
  /** @brief With copies of the highest bit in front. */
  [[nodiscard]] constexpr sized_int sign_extended(unsigned width) const noexcept {
    const sized_int wide = zero_extended(width);
    return is_negative() ? wide | max_unsigned(width).shifted_left(width_) : wide;
  }

  // --- arithmetic ----------------------------------------------------------------------------------------------------

  [[nodiscard]] friend constexpr sized_int operator+(const sized_int &a, const sized_int &b) noexcept {
    a.same_width(b);
    number sum = a.bits_;
    (void)sum.add(b.bits_);
    return sized_int(a.width_, sum);
  }
  [[nodiscard]] friend constexpr sized_int operator-(const sized_int &a, const sized_int &b) noexcept {
    a.same_width(b);
    number rest = a.bits_;
    (void)rest.subtract(b.bits_);
    return sized_int(a.width_, rest);
  }
  [[nodiscard]] friend constexpr sized_int operator*(const sized_int &a, const sized_int &b) noexcept {
    a.same_width(b);
    number low;
    for (std::size_t i = 0; i < number::limb_count; ++i) { // only the digits that are kept
      std::uint64_t carry = 0;
      for (std::size_t j = 0; i + j < number::limb_count; ++j) {
        carry += std::uint64_t{a.bits_.limb(i)} * b.bits_.limb(j) + low.limb(i + j);
        low.set_limb(i + j, static_cast<std::uint32_t>(carry));
        carry >>= 32U;
      }
    }
    return sized_int(a.width_, low);
  }
  [[nodiscard]] friend constexpr sized_int operator-(const sized_int &a) noexcept { return sized_int(a.width_) - a; }
  /** @brief Without the sign; the lowest signed number stays as it is, which is right as an unsigned one. */
  [[nodiscard]] constexpr sized_int magnitude() const noexcept { return is_negative() ? -*this : *this; }

  /** @brief `integer_overflow` if the sum, difference or product is not a number of this width. */
  [[nodiscard]] constexpr result<sized_int> checked_add_unsigned(const sized_int &b) const noexcept {
    const sized_int sum = *this + b;
    return unless(sum.compare_unsigned(b) < 0, sum);
  }
  [[nodiscard]] constexpr result<sized_int> checked_add_signed(const sized_int &b) const noexcept {
    const sized_int sum = *this + b;
    return unless(is_negative() == b.is_negative() && sum.is_negative() != b.is_negative(), sum);
  }
  [[nodiscard]] constexpr result<sized_int> checked_subtract_unsigned(const sized_int &b) const noexcept {
    return unless(compare_unsigned(b) < 0, *this - b);
  }
  [[nodiscard]] constexpr result<sized_int> checked_subtract_signed(const sized_int &b) const noexcept {
    const sized_int rest = *this - b;
    return unless(is_negative() != b.is_negative() && rest.is_negative() == b.is_negative(), rest);
  }
  [[nodiscard]] RELOCO_CONSTEXPR20 result<sized_int> checked_multiply_unsigned(const sized_int &b) const noexcept {
    const sized_int product = *this * b;
    if (b.is_zero()) {
      return product;
    }
    return unless(max_unsigned(width_).quotient(b).compare_unsigned(*this) < 0, product);
  }
  [[nodiscard]] RELOCO_CONSTEXPR20 result<sized_int> checked_multiply_signed(const sized_int &b) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const sized_int size, magnitude().checked_multiply_unsigned(b.magnitude()));
    const bool negative = is_negative() != b.is_negative();
    const sized_int most = negative ? min_signed(width_) : max_signed(width_);
    return unless(size.compare_unsigned(most) > 0, negative ? -size : size);
  }

  /** @brief `division_by_zero`, or the quotient without what is behind the point. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<sized_int> divide_unsigned(const sized_int &b) const noexcept {
    same_width(b);
    if (b.is_zero()) {
      return reloco::unexpected(error::division_by_zero);
    }
    return quotient(b);
  }
  /** @brief Rounds to zero, as C++ does. `integer_overflow` for the lowest number by -1. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<sized_int> divide_signed(const sized_int &b) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const sized_int size, magnitude().divide_unsigned(b.magnitude()));
    if (is_negative() != b.is_negative()) {
      return -size;
    }
    return unless(size.is_negative(), size);
  }
  /** @brief `division_by_zero`, or what is left. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<sized_int> remainder_unsigned(const sized_int &b) const noexcept {
    same_width(b);
    number rest = bits_;
    number times;
    RELOCO_RETURN_IF_ERROR(rest.divide(b.bits_, times));
    return sized_int(width_, rest);
  }
  /** @brief The same with the sign of this number, as in C++. For the lowest number by -1 it is 0. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<sized_int> remainder_signed(const sized_int &b) const noexcept {
    RELOCO_ASSIGN_OR_RETURN(const sized_int size, magnitude().remainder_unsigned(b.magnitude()));
    return is_negative() ? -size : size;
  }

  // --- bits ----------------------------------------------------------------------------------------------------------

  [[nodiscard]] friend constexpr sized_int operator&(const sized_int &a, const sized_int &b) noexcept {
    return a.each(b, [](std::uint32_t x, std::uint32_t y) noexcept { return x & y; });
  }
  [[nodiscard]] friend constexpr sized_int operator|(const sized_int &a, const sized_int &b) noexcept {
    return a.each(b, [](std::uint32_t x, std::uint32_t y) noexcept { return x | y; });
  }
  [[nodiscard]] friend constexpr sized_int operator^(const sized_int &a, const sized_int &b) noexcept {
    return a.each(b, [](std::uint32_t x, std::uint32_t y) noexcept { return x ^ y; });
  }
  [[nodiscard]] friend constexpr sized_int operator~(const sized_int &a) noexcept {
    return a.each(a, [](std::uint32_t x, std::uint32_t) noexcept { return ~x; });
  }
  /** @brief By any number of bits: by the width or more, nothing is left (or only the sign). */
  [[nodiscard]] constexpr sized_int shifted_left(unsigned by) const noexcept {
    number out = bits_;
    out <<= by < width_ ? by : MaxBits;
    return sized_int(width_, out);
  }
  [[nodiscard]] constexpr sized_int shifted_right(unsigned by) const noexcept {
    number out = bits_;
    out >>= by < width_ ? by : MaxBits;
    return sized_int(width_, out);
  }
  /** @brief The highest bit comes in at the top. */
  [[nodiscard]] constexpr sized_int shifted_right_signed(unsigned by) const noexcept {
    return is_negative() ? ~(~*this).shifted_right(by) : shifted_right(by);
  }

  // --- order ---------------------------------------------------------------------------------------------------------

  /** @brief Whether width and bits are the same. */
  [[nodiscard]] friend constexpr bool operator==(const sized_int &a, const sized_int &b) noexcept {
    return a.width_ == b.width_ && a.bits_ == b.bits_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const sized_int &a, const sized_int &b) noexcept { return !(a == b); }
  /** @brief Below 0 if this is less, 0 if both are the same, above 0 if it is more. */
  [[nodiscard]] constexpr int compare_unsigned(const sized_int &b) const noexcept {
    same_width(b);
    return bits_.compare(b.bits_);
  }
  [[nodiscard]] constexpr int compare_signed(const sized_int &b) const noexcept {
    return is_negative() != b.is_negative() ? (is_negative() ? -1 : 1) : compare_unsigned(b);
  }

private:
  using number = big_uint<MaxBits>;

  // Bits above the width are lost.
  constexpr sized_int(unsigned width, const number &bits) noexcept : sized_int(width) {
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      const std::size_t before = i * 32;
      const std::uint32_t keep =
          before >= width ? 0U
                          : low_bits<std::uint32_t>(width - before < 32 ? static_cast<unsigned>(width - before) : 32U);
      bits_.set_limb(i, bits.limb(i) & keep);
    }
  }
  constexpr void same_width(const sized_int &b) const noexcept {
    RELOCO_ASSERT(width_ == b.width_, "sized_int: numbers of different widths");
  }
  [[nodiscard]] static constexpr result<sized_int> unless(bool overflow, const sized_int &value) noexcept {
    if (overflow) {
      return reloco::unexpected(error::integer_overflow);
    }
    return value;
  }
  [[nodiscard]] constexpr std::uint64_t low64() const noexcept {
    return std::uint64_t{bits_.limb(1)} << 32U | bits_.limb(0);
  }
  // b is not 0.
  [[nodiscard]] RELOCO_CONSTEXPR20 sized_int quotient(const sized_int &b) const noexcept {
    sized_int out(width_);
    number rest = bits_;
    const auto done = rest.divide(b.bits_, out.bits_);
    RELOCO_ASSERT(done.has_value(), "sized_int: division by zero");
    return out;
  }
  template <typename F> [[nodiscard]] constexpr sized_int each(const sized_int &b, F f) const noexcept {
    same_width(b);
    number out;
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      out.set_limb(i, f(bits_.limb(i), b.bits_.limb(i)));
    }
    return sized_int(width_, out);
  }

  number bits_{};
  unsigned width_;
};

} // namespace reloco

template <std::size_t MaxBits> struct std::hash<reloco::sized_int<MaxBits>> {
  std::size_t operator()(const reloco::sized_int<MaxBits> &n) const noexcept {
    std::uint64_t h = n.width();
    for (std::size_t i = 0; i < MaxBits / 32; ++i) {
      h = (h ^ n.limb(i)) * 0x9E3779B97F4A7C15U;
      h ^= h >> 32U;
    }
    return static_cast<std::size_t>(h);
  }
};
