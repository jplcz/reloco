// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file big_uint.hpp
 * @brief Unsigned integers of any fixed size, for exact arithmetic, and arithmetic modulo an odd number.
 *
 * @code
 * reloco::big_uint<256> a;
 * if (auto ok = a.read_decimal("340282366920938463463374607431768211456"); !ok) ...   // error::out_of_range
 * if (a.add(b)) ...                                             // true: the sum did not fit; a has its low 256 bits
 *
 * reloco::big_uint<512> product;
 * reloco::multiply(a, b, product);                              // exact
 * reloco::big_uint<512> quotient;
 * if (auto ok = product.divide(b, quotient); !ok) ...           // product is now the remainder; or division_by_zero
 *
 * reloco::array<char, 160> text;
 * auto digits = quotient.write_decimal(text.as_span());         // result<string_view>; quotient is now 0
 * @endcode
 *
 * Numbers may be large (RSA has 4096 bits), so everything works in place, by reference, and needs only a few words of
 * stack. Results that do not fit say so. `fixed_int.hpp` is the other choice: signed too, with the operators of a
 * built-in integer, by value, wrapping silently.
 *
 * `montgomery<Bits>` multiplies modulo an odd number, without divisions:
 *
 * @code
 * reloco::montgomery<2048> mod;
 * if (auto ok = mod.set_modulus(n); !ok) ...                    // invalid_argument: even, or 1
 * mod.enter(x, x_m);                                            // to its form, in which all of them have to be
 * mod.power(x_m, exponent, out_m, scratch);
 * mod.leave(out_m, out);                                        // out = x to the power of exponent, modulo n
 * @endcode
 *
 * @warning This is NOT meant for secrets. The time that the functions take tells about the numbers, and nobody
 * reviewed this code. Only `montgomery`'s `add`, `subtract`, `multiply`, `enter` and `leave` always do the same steps.
 * For cryptography use a proper crypto library: `signature.hpp`, `key_exchange.hpp`.
 */

#include "array.hpp"
#include "bit_ops.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief A number from 0 to 2^@p Bits - 1; see `big_uint.hpp`. */
template <std::size_t Bits> class big_uint {
  static_assert(Bits >= 32 && Bits % 32 == 0, "big_uint: the size must be a multiple of 32 bits");

public:
  /** @brief It consists of so many digits of 32 bits. */
  static constexpr std::size_t limb_count = Bits / 32;
  static constexpr std::size_t bit_count = Bits;
  static constexpr std::size_t byte_count = Bits / 8;

  constexpr big_uint() noexcept = default;
  /** @brief Needs 64 bits if @p value does. */
  template <typename T,
            std::enable_if_t<
                std::is_unsigned_v<T> && !std::is_same_v<T, bool> && sizeof(T) <= Bits / 8 && sizeof(T) <= 8, int> = 0>
  explicit constexpr big_uint(T value) noexcept {
    limbs_[0] = static_cast<std::uint32_t>(value);
    if constexpr (sizeof(T) > 4) {
      limbs_[1] = static_cast<std::uint32_t>(value >> 32U);
    }
  }
  /** @brief From its digits of 32 bits, the lowest first. */
  explicit constexpr big_uint(const array<std::uint32_t, limb_count> &limbs) noexcept : limbs_(limbs) {}

  // --- looking -------------------------------------------------------------------------------------------------------

  /** @brief A digit of 32 bits, 0 being the lowest; above the highest they are 0. */
  [[nodiscard]] constexpr std::uint32_t limb(std::size_t i) const noexcept { return i < limb_count ? limbs_[i] : 0U; }
  constexpr void set_limb(std::size_t i, std::uint32_t value) noexcept { limbs_[i] = value; }
  [[nodiscard]] constexpr bool bit(std::size_t i) const noexcept { return ((limb(i / 32) >> (i % 32)) & 1U) != 0; }
  constexpr void set_bit(std::size_t i) noexcept { limbs_[i / 32] |= std::uint32_t{1} << (i % 32); }

  [[nodiscard]] constexpr bool is_zero() const noexcept { return used_limbs() == 0; }
  [[nodiscard]] constexpr bool is_odd() const noexcept { return (limbs_[0] & 1U) != 0; }
  /** @brief How many digits of 32 bits it has without the zeros in front. */
  [[nodiscard]] constexpr std::size_t used_limbs() const noexcept {
    std::size_t n = limb_count;
    while (n != 0 && limbs_[n - 1] == 0) {
      --n;
    }
    return n;
  }
  /** @brief How many bits it has without the zeros in front. */
  [[nodiscard]] constexpr std::size_t bit_length() const noexcept {
    const std::size_t n = used_limbs();
    return n == 0 ? 0 : n * 32 - reloco::leading_zeros(limbs_[n - 1]);
  }

  /** @brief Below 0, 0 or above 0, as this is less than @p other, equal, or greater. */
  template <std::size_t B> [[nodiscard]] constexpr int compare(const big_uint<B> &other) const noexcept {
    for (std::size_t i = limb_count > B / 32 ? limb_count : B / 32; i-- != 0;) {
      if (limb(i) != other.limb(i)) {
        return limb(i) < other.limb(i) ? -1 : 1;
      }
    }
    return 0;
  }
  [[nodiscard]] friend constexpr bool operator==(const big_uint &a, const big_uint &b) noexcept {
    return a.compare(b) == 0;
  }
  [[nodiscard]] friend constexpr bool operator!=(const big_uint &a, const big_uint &b) noexcept {
    return a.compare(b) != 0;
  }
  [[nodiscard]] friend constexpr bool operator<(const big_uint &a, const big_uint &b) noexcept {
    return a.compare(b) < 0;
  }
  [[nodiscard]] friend constexpr bool operator>(const big_uint &a, const big_uint &b) noexcept {
    return a.compare(b) > 0;
  }
  [[nodiscard]] friend constexpr bool operator<=(const big_uint &a, const big_uint &b) noexcept {
    return a.compare(b) <= 0;
  }
  [[nodiscard]] friend constexpr bool operator>=(const big_uint &a, const big_uint &b) noexcept {
    return a.compare(b) >= 0;
  }

  // --- arithmetic ----------------------------------------------------------------------------------------------------

  constexpr void clear() noexcept {
    for (std::uint32_t &l : limbs_) {
      l = 0;
    }
  }
  /** @brief Takes the value of one of another size; false if it did not fit, and only its low bits are here. */
  template <std::size_t B> [[nodiscard]] constexpr bool assign(const big_uint<B> &other) noexcept {
    for (std::size_t i = 0; i < limb_count; ++i) {
      limbs_[i] = other.limb(i);
    }
    return other.used_limbs() <= limb_count;
  }

  /** @brief Adds; true if the sum did not fit: then 2^Bits is missing from it. */
  [[nodiscard]] constexpr bool add(const big_uint &other) noexcept {
    std::uint64_t carry = 0;
    for (std::size_t i = 0; i < limb_count; ++i) {
      carry += std::uint64_t{limbs_[i]} + other.limbs_[i];
      limbs_[i] = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
    return carry != 0;
  }
  [[nodiscard]] constexpr bool add(std::uint32_t little) noexcept {
    std::uint64_t carry = little;
    for (std::size_t i = 0; i < limb_count && carry != 0; ++i) {
      carry += limbs_[i];
      limbs_[i] = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
    return carry != 0;
  }
  /** @brief Subtracts; true if @p other was greater: then 2^Bits was added. */
  [[nodiscard]] constexpr bool subtract(const big_uint &other) noexcept {
    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < limb_count; ++i) {
      const std::uint64_t d = std::uint64_t{limbs_[i]} - other.limbs_[i] - borrow;
      limbs_[i] = static_cast<std::uint32_t>(d);
      borrow = d >> 63U;
    }
    return borrow != 0;
  }
  [[nodiscard]] constexpr bool subtract(std::uint32_t little) noexcept {
    std::uint64_t borrow = little;
    for (std::size_t i = 0; i < limb_count && borrow != 0; ++i) {
      const std::uint64_t d = std::uint64_t{limbs_[i]} - borrow;
      limbs_[i] = static_cast<std::uint32_t>(d);
      borrow = d >> 63U;
    }
    return borrow != 0;
  }
  /** @brief Multiplies by @p small and gives what did not fit: that times 2^Bits is missing. For two large numbers
   * there is the function `reloco::multiply`. */
  [[nodiscard]] constexpr std::uint32_t multiply(std::uint32_t little) noexcept {
    std::uint64_t carry = 0;
    for (std::uint32_t &l : limbs_) {
      carry += std::uint64_t{l} * little;
      l = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
    return static_cast<std::uint32_t>(carry);
  }
  /** @brief Divides by @p small, which is not 0, and gives the remainder. */
  [[nodiscard]] constexpr std::uint32_t divide(std::uint32_t little) noexcept {
    RELOCO_ASSERT(little != 0, "big_uint: division by zero");
    std::uint64_t rest = 0;
    for (std::size_t i = limb_count; i-- != 0;) {
      rest = (rest << 32U) | limbs_[i];
      limbs_[i] = static_cast<std::uint32_t>(rest / little);
      rest %= little;
    }
    return static_cast<std::uint32_t>(rest);
  }
  /** @brief Divides by @p by: the result goes to @p quotient, and the remainder is what is left here.
   * `division_by_zero`, with nothing changed, if @p by is 0. */
  template <std::size_t B>
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> divide(const big_uint<B> &by, big_uint &quotient) noexcept {
    const std::size_t n = by.used_limbs();
    if (n == 0) {
      return reloco::unexpected(error::division_by_zero);
    }
    quotient.clear();
    if (n > limb_count) {
      return {};
    }
    if (n == 1) {
      const std::uint32_t rest = divide(by.limb(0));
      quotient = *this;
      clear();
      limbs_[0] = rest;
      return {};
    }
    // Knuth's algorithm D. Its numbers are shifted so that the divisor's highest bit is set: this one in place, with
    // one digit more, and the divisor's digits as they are read.
    const unsigned shift = reloco::leading_zeros(by.limb(n - 1));
    const auto divisor = [&by, shift](std::size_t i) noexcept {
      const std::uint64_t two = (std::uint64_t{by.limb(i)} << 32U) | (i == 0 ? 0U : by.limb(i - 1));
      return static_cast<std::uint32_t>((two << shift) >> 32U);
    };
    std::uint32_t above = shift_up(shift);
    for (std::size_t j = limb_count - n + 1; j-- != 0;) {
      const std::uint32_t highest = j + n == limb_count ? above : limbs_[j + n];
      const std::uint64_t two = (std::uint64_t{highest} << 32U) | limbs_[j + n - 1];
      std::uint64_t digit = two / divisor(n - 1);
      std::uint64_t rest = two % divisor(n - 1);
      while ((digit >> 32U) != 0 || saturating_product(digit, divisor(n - 2)) > ((rest << 32U) | limbs_[j + n - 2])) {
        --digit;
        rest += divisor(n - 1);
        if ((rest >> 32U) != 0) {
          break;
        }
      }
      std::uint64_t carry = 0;
      std::uint64_t borrow = 0;
      for (std::size_t i = 0; i < n; ++i) {
        carry += digit * divisor(i);
        const std::uint64_t d = std::uint64_t{limbs_[i + j]} - static_cast<std::uint32_t>(carry) - borrow;
        limbs_[i + j] = static_cast<std::uint32_t>(d);
        borrow = d >> 63U;
        carry >>= 32U;
      }
      std::uint64_t top = std::uint64_t{highest} - carry - borrow;
      if ((top >> 63U) != 0) { // the digit was one too many
        --digit;
        carry = 0;
        for (std::size_t i = 0; i < n; ++i) {
          carry += std::uint64_t{limbs_[i + j]} + divisor(i);
          limbs_[i + j] = static_cast<std::uint32_t>(carry);
          carry >>= 32U;
        }
        top += carry;
      }
      if (j + n == limb_count) {
        above = static_cast<std::uint32_t>(top);
      } else {
        limbs_[j + n] = static_cast<std::uint32_t>(top);
      }
      quotient.limbs_[j] = static_cast<std::uint32_t>(digit);
    }
    *this >>= shift;
    return {};
  }

  /** @brief Shifts by any number of bits; what leaves the number is lost. */
  constexpr big_uint &operator<<=(std::size_t bits) & noexcept {
    const std::size_t whole = bits / 32;
    for (std::size_t i = limb_count; whole != 0 && i-- != 0;) {
      limbs_[i] = i >= whole ? limbs_[i - whole] : 0U;
    }
    (void)shift_up(static_cast<unsigned>(bits % 32));
    return *this;
  }
  constexpr big_uint &operator>>=(std::size_t bits) & noexcept {
    const std::size_t whole = bits / 32;
    const auto rest = static_cast<unsigned>(bits % 32);
    for (std::size_t i = 0; i < limb_count; ++i) {
      const std::uint64_t two = (std::uint64_t{limb(i + whole + 1)} << 32U) | limb(i + whole);
      limbs_[i] = static_cast<std::uint32_t>(two >> rest);
    }
    return *this;
  }

  // --- bytes ---------------------------------------------------------------------------------------------------------

  /** @brief Reads the number that @p bytes are, the highest first. `out_of_range` if it does not fit; zeros in front do
   * not matter. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> read_be(span<const std::byte> bytes) noexcept {
    return read_bytes(bytes.size(), [&bytes](std::size_t i) noexcept { return bytes[bytes.size() - 1 - i]; });
  }
  /** @brief As `read_be`, with the lowest byte first. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> read_le(span<const std::byte> bytes) noexcept {
    return read_bytes(bytes.size(), [&bytes](std::size_t i) noexcept { return bytes[i]; });
  }
  /** @brief Fills @p out with the number, the highest byte first, and zeros in front. `out_of_range` if it does not
   * fit.
   */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> write_be(span<std::byte> out) const noexcept {
    if ((bit_length() + 7) / 8 > out.size()) {
      return reloco::unexpected(error::out_of_range);
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[out.size() - 1 - i] = byte(i);
    }
    return {};
  }
  /** @brief As `write_be`, with the lowest byte first. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> write_le(span<std::byte> out) const noexcept {
    if ((bit_length() + 7) / 8 > out.size()) {
      return reloco::unexpected(error::out_of_range);
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = byte(i);
    }
    return {};
  }

  // --- text ----------------------------------------------------------------------------------------------------------

  /** @brief Reads decimal digits, nothing else. `invalid_argument` for anything else, `out_of_range` if the number does
   * not fit; then the value is not specified. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> read_decimal(string_view text) noexcept { return read_text(text, 10); }
  /** @brief As `read_decimal`, with digits of 16, in either case, and no prefix. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> read_hex(string_view text) noexcept { return read_text(text, 16); }

  /** @brief Writes the number at the end of @p out and gives where it is. Uses the number up: it is 0 then.
   * `capacity_exceeded` if there is no room, `decimal_size` characters always being enough. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<string_view> write_decimal(span<char> out RELOCO_LIFETIMEBOUND) noexcept {
    std::size_t at = out.size();
    do {
      std::uint32_t nine = divide(1'000'000'000U);
      const bool last = is_zero();
      for (int i = 0; i < 9 && (!last || nine != 0 || i == 0); ++i) {
        if (at == 0) {
          return reloco::unexpected(error::capacity_exceeded);
        }
        out[--at] = static_cast<char>('0' + nine % 10);
        nine /= 10;
      }
    } while (!is_zero());
    return string_view(out.subspan(at));
  }
  /** @brief Writes the number in hexadecimal, in small letters without zeros in front, at the end of @p out, and gives
   * where it is. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<string_view> write_hex(span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    const std::size_t n = is_zero() ? 1 : (bit_length() + 3) / 4;
    if (n > out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < n; ++i) {
      const std::uint32_t d = (limb(i / 8) >> (i % 8 * 4)) & 15U;
      out[out.size() - 1 - i] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
    }
    return string_view(out.subspan(out.size() - n));
  }
  static constexpr std::size_t decimal_size = Bits * 28 / 93 + 1; // 28/93 is a little more than log10(2)
  static constexpr std::size_t hex_size = Bits / 4;

private:
  /** Shifts by less than a digit; gives what left. */
  constexpr std::uint32_t shift_up(unsigned bits) noexcept {
    std::uint64_t carry = 0;
    for (std::uint32_t &l : limbs_) {
      carry |= std::uint64_t{l} << bits;
      l = static_cast<std::uint32_t>(carry);
      carry >>= 32U;
    }
    return static_cast<std::uint32_t>(carry);
  }
  /** The byte number i, from the lowest. */
  [[nodiscard]] constexpr std::byte byte(std::size_t i) const noexcept {
    return static_cast<std::byte>((limb(i / 4) >> (i % 4 * 8)) & 0xFFU);
  }
  template <typename At> [[nodiscard]] RELOCO_CONSTEXPR20 result<void> read_bytes(std::size_t size, At at) noexcept {
    clear();
    for (std::size_t i = 0; i < size; ++i) {
      const auto b = std::to_integer<std::uint32_t>(at(i));
      if (i < byte_count) {
        limbs_[i / 4] |= b << (i % 4 * 8);
      } else if (b != 0) {
        return reloco::unexpected(error::out_of_range);
      }
    }
    return {};
  }
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> read_text(string_view text, std::uint32_t base) noexcept {
    clear();
    if (text.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    bool fits = true;
    for (const char c : text) {
      const std::uint32_t d = c >= '0' && c <= '9'   ? static_cast<std::uint32_t>(c - '0')
                              : c >= 'a' && c <= 'f' ? static_cast<std::uint32_t>(c - 'a') + 10
                              : c >= 'A' && c <= 'F' ? static_cast<std::uint32_t>(c - 'A') + 10
                                                     : 16U;
      if (d >= base) {
        return reloco::unexpected(error::invalid_argument);
      }
      if (fits) {
        fits = multiply(base) == 0 && !add(d);
      }
    }
    if (!fits) {
      return reloco::unexpected(error::out_of_range);
    }
    return {};
  }

  array<std::uint32_t, limb_count> limbs_{};
};

/** @brief @p out = @p a times @p b, which always fits. */
template <std::size_t A, std::size_t B, std::size_t C>
constexpr void multiply(const big_uint<A> &a, const big_uint<B> &b, big_uint<C> &out) noexcept {
  static_assert(C >= A + B, "big_uint: the product needs as many bits as both numbers together");
  out.clear();
  for (std::size_t i = 0; i < A / 32; ++i) {
    std::uint64_t carry = 0;
    for (std::size_t j = 0; j < B / 32; ++j) {
      carry += std::uint64_t{a.limb(i)} * b.limb(j) + out.limb(i + j);
      out.set_limb(i + j, static_cast<std::uint32_t>(carry));
      carry >>= 32U;
    }
    out.set_limb(i + B / 32, static_cast<std::uint32_t>(carry));
  }
}

/**
 * @brief Arithmetic modulo an odd number; see `big_uint.hpp`.
 *
 * Its functions take and give numbers below the modulus in Montgomery's form, x * 2^Bits modulo the modulus: `enter`
 * and `leave` convert. An output is always another object than the inputs.
 */
template <std::size_t Bits> class montgomery {
public:
  using number = big_uint<Bits>;

  /** @brief Before anything else, and as often as needed. `invalid_argument` if @p modulus is even or 1. Takes a
   * moment: about as long as 6 + @p Bits / 64 multiplications. */
  [[nodiscard]] RELOCO_CONSTEXPR20 result<void> set_modulus(const number &modulus) noexcept {
    const std::size_t bits = modulus.bit_length();
    if (!modulus.is_odd() || bits < 2) {
      return reloco::unexpected(error::invalid_argument);
    }
    modulus_ = modulus;
    std::uint32_t inverse = 1; // of the lowest digit; each step doubles the bits that are right
    for (int i = 0; i < 5; ++i) {
      inverse *= 2U - modulus.limb(0) * inverse;
    }
    negative_inverse_ = 0U - inverse;
    // 1 in Montgomery's form is 2^Bits. From there to 2^(Bits + digits), and by squaring 5 times to 2^(2 * Bits).
    one_.clear();
    one_.set_bit(bits - 1);
    for (std::size_t i = bits - 1; i < Bits + number::limb_count; ++i) {
      twice(modulus_, one_);
    }
    product(modulus_, negative_inverse_, one_, one_, square_);
    for (int i = 0; i < 2; ++i) {
      product(modulus_, negative_inverse_, square_, square_, one_);
      product(modulus_, negative_inverse_, one_, one_, square_);
    }
    run(modulus_, negative_inverse_, square_, [](std::size_t i) noexcept { return i == 0 ? 1U : 0U; }, one_);
    return {};
  }
  [[nodiscard]] constexpr const number &modulus() const noexcept RELOCO_LIFETIMEBOUND { return modulus_; }
  /** @brief 1, in Montgomery's form. */
  [[nodiscard]] constexpr const number &one() const noexcept RELOCO_LIFETIMEBOUND { return one_; }

  /** @brief To Montgomery's form. Here @p a may be any number, and is reduced. */
  constexpr void enter(const number &a, number &out) const noexcept { multiply(a, square_, out); }
  constexpr void leave(const number &a, number &out) const noexcept {
    run(modulus_, negative_inverse_, a, [](std::size_t i) noexcept { return i == 0 ? 1U : 0U; }, out);
  }

  constexpr void add(number &a, const number &b) const noexcept { reduce_once(modulus_, a, a.add(b) ? 1U : 0U); }
  constexpr void double_it(number &a) const noexcept { twice(modulus_, a); }
  constexpr void subtract(number &a, const number &b) const noexcept {
    const std::uint32_t mask = a.subtract(b) ? ~std::uint32_t{0} : 0U;
    std::uint64_t carry = 0;
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      carry += std::uint64_t{a.limb(i)} + (modulus_.limb(i) & mask);
      a.set_limb(i, static_cast<std::uint32_t>(carry));
      carry >>= 32U;
    }
  }
  constexpr void multiply(const number &a, const number &b, number &out) const noexcept {
    product(modulus_, negative_inverse_, a, b, out);
  }
  /** @brief @p out = @p a to the power of @p exponent, an ordinary number, which is no secret. @p scratch is any other
   * object. */
  template <std::size_t E>
  constexpr void power(const number &a, const big_uint<E> &exponent, number &out, number &scratch) const noexcept {
    out = one_;
    for (std::size_t i = exponent.bit_length(); i-- != 0;) {
      multiply(out, out, scratch);
      if (exponent.bit(i)) {
        multiply(scratch, a, out);
      } else {
        out = scratch;
      }
    }
  }

private:
  /** a, with 2^Bits more if above is 1, was below twice the modulus and is then below it. */
  static constexpr void reduce_once(const number &modulus, number &a, std::uint32_t above) noexcept {
    std::uint64_t borrow = 0;
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      borrow = (std::uint64_t{a.limb(i)} - modulus.limb(i) - borrow) >> 63U;
    }
    const std::uint32_t mask = 0U - (above | (1U - static_cast<std::uint32_t>(borrow)));
    borrow = 0;
    for (std::size_t i = 0; i < number::limb_count; ++i) {
      const std::uint64_t d = std::uint64_t{a.limb(i)} - (modulus.limb(i) & mask) - borrow;
      a.set_limb(i, static_cast<std::uint32_t>(d));
      borrow = d >> 63U;
    }
  }

  /** out = a * b / 2^Bits, with a digit of b and one of the reduction in turn, so that no more than two digits are
   * needed besides out. */
  template <typename Digit>
  static constexpr void run(const number &modulus, std::uint32_t negative_inverse, const number &a, Digit b,
                            number &out) noexcept {
    constexpr std::size_t n = number::limb_count;
    out.clear();
    std::uint32_t above = 0;
    for (std::size_t i = 0; i < n; ++i) {
      const std::uint32_t digit = b(i);
      std::uint64_t carry = 0;
      for (std::size_t j = 0; j < n; ++j) {
        carry += std::uint64_t{a.limb(j)} * digit + out.limb(j);
        out.set_limb(j, static_cast<std::uint32_t>(carry));
        carry >>= 32U;
      }
      const std::uint64_t top = carry + above;
      const std::uint32_t zero = out.limb(0) * negative_inverse; // so much of the modulus makes the lowest digit 0
      carry = (std::uint64_t{zero} * modulus.limb(0) + out.limb(0)) >> 32U;
      for (std::size_t j = 1; j < n; ++j) {
        carry += std::uint64_t{zero} * modulus.limb(j) + out.limb(j);
        out.set_limb(j - 1, static_cast<std::uint32_t>(carry));
        carry >>= 32U;
      }
      carry += static_cast<std::uint32_t>(top);
      out.set_limb(n - 1, static_cast<std::uint32_t>(carry));
      above = static_cast<std::uint32_t>(top >> 32U) + static_cast<std::uint32_t>(carry >> 32U);
    }
    reduce_once(modulus, out, above);
  }
  static constexpr void product(const number &modulus, std::uint32_t negative_inverse, const number &a, const number &b,
                                number &out) noexcept {
    run(modulus, negative_inverse, a, [&b](std::size_t i) noexcept { return b.limb(i); }, out);
  }
  static constexpr void twice(const number &modulus, number &a) noexcept {
    const std::uint32_t top = a.limb(number::limb_count - 1) >> 31U;
    a <<= 1;
    reduce_once(modulus, a, top);
  }

  number modulus_;
  number square_; // 2^(2 * Bits) modulo it
  number one_;
  std::uint32_t negative_inverse_{0};
};

} // namespace reloco
