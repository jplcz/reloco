// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file known_bits.hpp
 * @brief What is known about a number that nobody has computed yet: `known_bits` has each bit that is certainly 0 or 1,
 * and `value_range` between which two numbers it is. Both can be computed with, as the number itself would be.
 *
 * @code
 * using reloco::known_bits;
 * const auto x = known_bits::unknown(32);
 * const auto aligned = x & known_bits::constant(32, ~7U);          // the lowest three bits are 0
 * (aligned + known_bits::constant(32, 4)).trailing_zeros();         // 2: known to be 4 more than a multiple of 8
 *
 * using reloco::value_range;
 * const auto byte = value_range::between(32, 0, 255);
 * const auto index = byte + value_range::constant(32, 1);           // 1 to 256
 * index.max_unsigned() < 300;                                       // so this access needs no check
 * @endcode
 *
 * Whatever values the operands have among those that are possible, the result has the one of the operation among its
 * own; it may allow more than that. Numbers are of 1 to 64 bits and wrap around. Operands of different widths are
 * errors of the program (`RELOCO_ASSERT`).
 */

#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "optional.hpp"

#include <cstdint>

namespace reloco {

/** @brief Which bits of a number are known, and what they are. */
class known_bits {
public:
  /** @brief Nothing is known. */
  [[nodiscard]] static constexpr known_bits unknown(unsigned width) noexcept {
    return known_bits(width, 0, ~std::uint64_t{0});
  }
  /** @brief It is the lowest @p width bits of @p value. */
  [[nodiscard]] static constexpr known_bits constant(unsigned width, std::uint64_t value) noexcept {
    return known_bits(width, value, 0);
  }
  /** @brief These bits are 0, those are 1, and the others are not known. Asserts that none is both. */
  [[nodiscard]] static constexpr known_bits of(unsigned width, std::uint64_t zeros, std::uint64_t ones) noexcept {
    RELOCO_ASSERT((zeros & ones) == 0, "known_bits: a bit cannot be 0 and 1");
    return known_bits(width, ones, ~(zeros | ones));
  }

  [[nodiscard]] constexpr unsigned width() const noexcept { return width_; }
  /** @brief The bits that are certainly 0, and those that are certainly 1. */
  [[nodiscard]] constexpr std::uint64_t zeros() const noexcept { return ~(ones_ | open_) & all(); }
  [[nodiscard]] constexpr std::uint64_t ones() const noexcept { return ones_; }
  /** @brief The number, if all bits are known. */
  [[nodiscard]] constexpr optional<std::uint64_t> value() const noexcept {
    return open_ == 0 ? optional<std::uint64_t>(ones_) : optional<std::uint64_t>();
  }
  /** @brief Whether the number can be @p value. */
  [[nodiscard]] constexpr bool allows(std::uint64_t value) const noexcept { return (value & ~open_) == ones_; }
  [[nodiscard]] constexpr std::uint64_t min_unsigned() const noexcept { return ones_; }
  [[nodiscard]] constexpr std::uint64_t max_unsigned() const noexcept { return ones_ | open_; }
  /** @brief How many of the lowest, or highest, bits are certainly 0. */
  [[nodiscard]] constexpr unsigned trailing_zeros() const noexcept {
    const std::uint64_t maybe = ones_ | open_;
    return maybe == 0 ? width_ : reloco::trailing_zeros(maybe);
  }
  [[nodiscard]] constexpr unsigned leading_zeros() const noexcept {
    return reloco::leading_zeros(ones_ | open_) - (64U - width_);
  }

  /** @brief What is known if it is one or the other, as where two ways through a program meet. */
  [[nodiscard]] constexpr known_bits either(known_bits b) const noexcept {
    same_width(b);
    const std::uint64_t open = open_ | b.open_ | (ones_ ^ b.ones_);
    return known_bits(width_, ones_ & ~open, open);
  }
  /** @brief What is known if both hold, or nothing if that cannot be. */
  [[nodiscard]] constexpr optional<known_bits> both(known_bits b) const noexcept {
    same_width(b);
    if (((ones_ ^ b.ones_) & ~open_ & ~b.open_) != 0) {
      return nullopt;
    }
    return known_bits(width_, ones_ | b.ones_, open_ & b.open_);
  }

  [[nodiscard]] friend constexpr known_bits operator&(known_bits a, known_bits b) noexcept {
    a.same_width(b);
    const std::uint64_t ones = a.ones_ & b.ones_;
    return known_bits(a.width_, ones, (a.ones_ | a.open_) & (b.ones_ | b.open_) & ~ones);
  }
  [[nodiscard]] friend constexpr known_bits operator|(known_bits a, known_bits b) noexcept {
    a.same_width(b);
    const std::uint64_t ones = a.ones_ | b.ones_;
    return known_bits(a.width_, ones, (a.open_ | b.open_) & ~ones);
  }
  [[nodiscard]] friend constexpr known_bits operator^(known_bits a, known_bits b) noexcept {
    a.same_width(b);
    const std::uint64_t open = a.open_ | b.open_;
    return known_bits(a.width_, (a.ones_ ^ b.ones_) & ~open, open);
  }
  [[nodiscard]] friend constexpr known_bits operator~(known_bits a) noexcept {
    return known_bits(a.width_, a.zeros(), a.open_);
  }
  // The carries of the largest and the lowest sum differ exactly where a carry is not known.
  [[nodiscard]] friend constexpr known_bits operator+(known_bits a, known_bits b) noexcept {
    a.same_width(b);
    const std::uint64_t low = a.ones_ + b.ones_;
    const std::uint64_t open = ((low + a.open_ + b.open_) ^ low) | a.open_ | b.open_;
    return known_bits(a.width_, low & ~open, open);
  }
  [[nodiscard]] friend constexpr known_bits operator-(known_bits a, known_bits b) noexcept {
    a.same_width(b);
    const std::uint64_t middle = a.ones_ - b.ones_;
    const std::uint64_t open = ((middle + a.open_) ^ (middle - b.open_)) | a.open_ | b.open_;
    return known_bits(a.width_, middle & ~open, open);
  }
  /** @brief As a sum of one factor, shifted, for each bit of the other. */
  [[nodiscard]] friend constexpr known_bits operator*(known_bits a, known_bits b) noexcept {
    a.same_width(b);
    known_bits unsure = constant(a.width_, 0);
    for (unsigned i = 0; i < a.width_; ++i) {
      if ((a.ones_ >> i & 1U) != 0) {
        unsure = unsure + known_bits(a.width_, 0, b.open_ << i);
      } else if ((a.open_ >> i & 1U) != 0) {
        unsure = unsure + known_bits(a.width_, 0, (b.ones_ | b.open_) << i);
      }
    }
    return constant(a.width_, a.ones_ * b.ones_) + unsure;
  }

  /** @brief By a known number of bits, less than the width. */
  [[nodiscard]] constexpr known_bits shifted_left(unsigned by) const noexcept {
    RELOCO_ASSERT(by < width_, "known_bits: shifted by too much");
    return known_bits(width_, ones_ << by, open_ << by);
  }
  [[nodiscard]] constexpr known_bits shifted_right(unsigned by) const noexcept {
    RELOCO_ASSERT(by < width_, "known_bits: shifted by too much");
    return known_bits(width_, ones_ >> by, open_ >> by);
  }
  [[nodiscard]] constexpr known_bits shifted_right_signed(unsigned by) const noexcept {
    const known_bits wide = sign_extended(64);
    RELOCO_ASSERT(by < width_, "known_bits: shifted by too much");
    const std::uint64_t in = by == 0 ? 0 : ~(~std::uint64_t{0} >> by);
    return known_bits(width_, wide.ones_ >> by | ((wide.ones_ >> 63U) != 0 ? in : 0),
                      wide.open_ >> by | ((wide.open_ >> 63U) != 0 ? in : 0));
  }

  [[nodiscard]] constexpr known_bits truncated(unsigned width) const noexcept {
    RELOCO_ASSERT(width <= width_, "known_bits: truncating makes it narrower");
    return known_bits(width, ones_, open_);
  }
  [[nodiscard]] constexpr known_bits zero_extended(unsigned width) const noexcept {
    RELOCO_ASSERT(width >= width_, "known_bits: extending makes it wider");
    return known_bits(width, ones_, open_);
  }
  [[nodiscard]] constexpr known_bits sign_extended(unsigned width) const noexcept {
    RELOCO_ASSERT(width >= width_, "known_bits: extending makes it wider");
    const std::uint64_t in = ~all();
    return known_bits(width, ones_ | ((ones_ >> (width_ - 1) & 1U) != 0 ? in : 0),
                      open_ | ((open_ >> (width_ - 1) & 1U) != 0 ? in : 0));
  }

  [[nodiscard]] friend constexpr bool operator==(known_bits a, known_bits b) noexcept {
    return a.width_ == b.width_ && a.ones_ == b.ones_ && a.open_ == b.open_;
  }
  [[nodiscard]] friend constexpr bool operator!=(known_bits a, known_bits b) noexcept { return !(a == b); }

private:
  constexpr known_bits(unsigned width, std::uint64_t ones, std::uint64_t open) noexcept
      : ones_(ones & low_bits<std::uint64_t>(width)), open_(open & low_bits<std::uint64_t>(width)), width_(width) {
    RELOCO_ASSERT(width != 0 && width <= 64, "known_bits: 1 to 64 bits");
  }
  [[nodiscard]] constexpr std::uint64_t all() const noexcept { return low_bits<std::uint64_t>(width_); }
  constexpr void same_width(known_bits b) const noexcept {
    RELOCO_ASSERT(width_ == b.width_, "known_bits: numbers of different widths");
  }
  std::uint64_t ones_;
  std::uint64_t open_; // the bits that are not known; never one that is in ones_
  unsigned width_;
};

/** @brief The numbers from a first to a last one, both included, going up and from the largest on to 0. There is
 * always at least one. */
class value_range {
public:
  [[nodiscard]] static constexpr value_range full(unsigned width) noexcept {
    return value_range(width, 0, ~std::uint64_t{0});
  }
  [[nodiscard]] static constexpr value_range constant(unsigned width, std::uint64_t value) noexcept {
    return value_range(width, value, value);
  }
  /** @brief From @p first up to @p last. If that is lower, over the largest number and 0: from -1 to 1 for example. */
  [[nodiscard]] static constexpr value_range between(unsigned width, std::uint64_t first, std::uint64_t last) noexcept {
    return value_range(width, first, last);
  }
  /** @brief The shortest one with all numbers that @p bits allows. */
  [[nodiscard]] static constexpr value_range from(known_bits bits) noexcept {
    const std::uint64_t sign = std::uint64_t{1} << (bits.width() - 1);
    const value_range plain(bits.width(), bits.min_unsigned(), bits.max_unsigned());
    if (((bits.zeros() | bits.ones()) & sign) != 0) {
      return plain;
    }
    // Of an unknown sign: from the lowest of the negative ones to the largest of the others.
    const value_range wrapped(bits.width(), bits.min_unsigned() | sign, bits.max_unsigned() & ~sign);
    return wrapped.distance() < plain.distance() ? wrapped : plain;
  }

  [[nodiscard]] constexpr unsigned width() const noexcept { return width_; }
  [[nodiscard]] constexpr std::uint64_t first() const noexcept { return first_; }
  [[nodiscard]] constexpr std::uint64_t last() const noexcept { return last_; }
  [[nodiscard]] constexpr bool is_full() const noexcept { return distance() == all(); }
  /** @brief The number, if there is only one. */
  [[nodiscard]] constexpr optional<std::uint64_t> value() const noexcept {
    return first_ == last_ ? optional<std::uint64_t>(first_) : optional<std::uint64_t>();
  }
  [[nodiscard]] constexpr bool allows(std::uint64_t value) const noexcept {
    return ((value - first_) & all()) <= distance();
  }
  /** @brief Whether all numbers of @p b are in this one. */
  [[nodiscard]] constexpr bool contains(value_range b) const noexcept {
    same_width(b);
    const std::uint64_t before = (b.first_ - first_) & all();
    return is_full() || (before <= distance() && b.distance() <= distance() - before);
  }

  [[nodiscard]] constexpr std::uint64_t min_unsigned() const noexcept { return first_ <= last_ ? first_ : 0; }
  [[nodiscard]] constexpr std::uint64_t max_unsigned() const noexcept { return first_ <= last_ ? last_ : all(); }
  [[nodiscard]] constexpr std::int64_t min_signed() const noexcept {
    const std::uint64_t lowest = std::uint64_t{1} << (width_ - 1);
    return with_sign(allows(lowest) ? lowest : first_);
  }
  [[nodiscard]] constexpr std::int64_t max_signed() const noexcept {
    const std::uint64_t highest = all() >> 1U;
    return with_sign(allows(highest) ? highest : last_);
  }
  /** @brief The bits that all its numbers have in common. */
  [[nodiscard]] constexpr known_bits bits() const noexcept {
    const std::uint64_t low = min_unsigned();
    const std::uint64_t differ = low ^ max_unsigned();
    const std::uint64_t open = differ == 0 ? 0 : low_bits<std::uint64_t>(64U - leading_zeros(differ));
    return known_bits::of(width_, ~low & ~open, low & ~open);
  }

  /** @brief The shortest one with all numbers of both. */
  [[nodiscard]] constexpr value_range either(value_range b) const noexcept {
    if (contains(b)) {
      return *this;
    }
    if (b.contains(*this)) {
      return b;
    }
    if (allows(b.first_) && allows(b.last_)) {
      return full(width_); // they meet at both ends
    }
    const value_range forward(width_, first_, b.last_);
    const value_range backward(width_, b.first_, last_);
    const bool a = forward.contains(*this) && forward.contains(b);
    const bool c = backward.contains(*this) && backward.contains(b);
    return a && (!c || forward.distance() <= backward.distance()) ? forward : backward;
  }
  /** @brief The numbers that are in both, or nothing if there are none. If they are two pieces it is the shorter of
   * the two ranges. */
  [[nodiscard]] constexpr optional<value_range> both(value_range b) const noexcept {
    if (contains(b)) {
      return b;
    }
    if (b.contains(*this)) {
      return *this;
    }
    const bool at_first = allows(b.first_);
    const bool at_last = allows(b.last_);
    if (at_first && at_last) {
      return distance() < b.distance() ? *this : b;
    }
    if (at_first) {
      return value_range(width_, b.first_, last_);
    }
    if (at_last) {
      return value_range(width_, first_, b.last_);
    }
    return nullopt;
  }

  [[nodiscard]] friend constexpr value_range operator+(value_range a, value_range b) noexcept {
    a.same_width(b);
    return b.distance() > a.all() - a.distance() ? full(a.width_)
                                                 : value_range(a.width_, a.first_ + b.first_, a.last_ + b.last_);
  }
  [[nodiscard]] friend constexpr value_range operator-(value_range a, value_range b) noexcept {
    a.same_width(b);
    return b.distance() > a.all() - a.distance() ? full(a.width_)
                                                 : value_range(a.width_, a.first_ - b.last_, a.last_ - b.first_);
  }
  /** @brief Exact at both ends if no product wraps around, or else everything. */
  [[nodiscard]] friend constexpr value_range operator*(value_range a, value_range b) noexcept {
    a.same_width(b);
    const std::uint64_t most = b.max_unsigned();
    if (most != 0 && a.max_unsigned() > a.all() / most) {
      return full(a.width_);
    }
    return value_range(a.width_, a.min_unsigned() * b.min_unsigned(), a.max_unsigned() * most);
  }

  [[nodiscard]] friend constexpr bool operator==(value_range a, value_range b) noexcept {
    return a.width_ == b.width_ && a.first_ == b.first_ && a.last_ == b.last_;
  }
  [[nodiscard]] friend constexpr bool operator!=(value_range a, value_range b) noexcept { return !(a == b); }

private:
  constexpr value_range(unsigned width, std::uint64_t first, std::uint64_t last) noexcept
      : first_(first & low_bits<std::uint64_t>(width)), last_(last & low_bits<std::uint64_t>(width)), width_(width) {
    RELOCO_ASSERT(width != 0 && width <= 64, "value_range: 1 to 64 bits");
    if (distance() == all()) { // everything has one form
      first_ = 0;
      last_ = all();
    }
  }
  [[nodiscard]] constexpr std::uint64_t all() const noexcept { return low_bits<std::uint64_t>(width_); }
  // How many numbers there are, less one.
  [[nodiscard]] constexpr std::uint64_t distance() const noexcept { return (last_ - first_) & all(); }
  constexpr void same_width(value_range b) const noexcept {
    RELOCO_ASSERT(width_ == b.width_, "value_range: numbers of different widths");
  }
  [[nodiscard]] constexpr std::int64_t with_sign(std::uint64_t v) const noexcept {
    const std::uint64_t sign = std::uint64_t{1} << (width_ - 1);
    return static_cast<std::int64_t>((v ^ sign) - sign);
  }
  std::uint64_t first_;
  std::uint64_t last_;
  unsigned width_;
};

} // namespace reloco
