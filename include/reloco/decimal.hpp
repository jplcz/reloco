// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file decimal.hpp
 * @brief `decimal`: a number with digits after the point that are exactly those that were written, for money, meters
 * and measurements. 0.10 and 0.20 are 0.30, and nothing is rounded unless it is said how.
 *
 * @code
 * auto price = reloco::decimal::parse("19.99");                            // result<decimal>
 * auto sum = price->times(reloco::decimal(3));                             // 59.97
 * auto tax = sum->times(*rate, 2, reloco::decimal_rounding::half_even);    // to two digits after the point
 * auto all = sum->plus(*tax);
 * auto third = all->divided_by(reloco::decimal(3), 2, reloco::decimal_rounding::half_up);
 * text(all->to_text().view());                                             // "73.76"
 * @endcode
 *
 * It has up to 38 digits, of which up to 38 are after the point, as in most databases. The number of digits after the
 * point (`scale()`) is kept: 2.50 stays 2.50, a sum has as many as the longer one, a product as many as both. It does
 * not count when values are compared: 2.5 == 2.50, and their hashes are the same.
 *
 * - **Exact or an error:** `plus`, `minus` and `times` are never rounded. Zeros at the end are dropped if the digits do
 *   not fit otherwise; if that is not enough, it is `integer_overflow`.
 * - **Rounded:** `divided_by`, `rounded`, and `times` with a scale, in the way that is given each time. The true result
 *   is rounded once.
 * - **Shares:** `share` splits an amount so that the parts make up the whole again, to the last cent.
 *
 * There are no infinities, no NaN and no negative zero. Floats are not used, and there is no conversion from them: what
 * 0.1 means as a float is another number. Nothing allocates.
 */

#include "array.hpp"
#include "big_uint.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_str.hpp"
#include "hash.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief What becomes of digits that are dropped. */
enum class decimal_rounding : std::uint8_t {
  half_even, ///< To the nearest; in the middle, to an even digit, so that errors even out. Banks do this.
  half_up,   ///< To the nearest; in the middle, away from zero: 2.5 is 3, and -2.5 is -3. Taught in school.
  half_down, ///< To the nearest; in the middle, towards zero.
  up,        ///< Away from zero.
  down,      ///< Towards zero: digits are cut off.
  ceiling,   ///< Towards more.
  floor,     ///< Towards less.
};

/** @brief The text of a `decimal`. */
class decimal_text {
public:
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_).subspan(begin_));
  }

private:
  friend class decimal;
  void put_before(char c) noexcept { text_[--begin_] = c; }
  static constexpr std::size_t room = 44; // a sign, a zero, a point and 38 digits
  array<char, room> text_{};
  std::size_t begin_{room};
};

/** @brief See the file comment. Default: 0. */
class decimal {
public:
  static constexpr unsigned max_digits = 38;
  static constexpr unsigned max_scale = 38;

  decimal() noexcept = default;
  /** @brief A whole number. */
  template <typename T, typename = std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>>>
  explicit decimal(T value) noexcept : is_negative_(value < T(0)) {
    static_assert(sizeof(T) <= 8, "decimal: integers of up to 64 bits");
    const auto bits = static_cast<std::uint64_t>(value);
    digits_ = digits_type(is_negative_ ? std::uint64_t{0} - bits : bits);
  }

  /** @brief @p digits with the point @p scale digits from the end: `from_parts(1999, 2)` is 19.99. `out_of_range` if
   * that is more than `max_scale`. */
  [[nodiscard]] static result<decimal> from_parts(std::int64_t digits, unsigned scale) noexcept {
    if (scale > max_scale) {
      return reloco::unexpected(error::out_of_range);
    }
    decimal d(digits);
    d.scale_ = static_cast<std::uint8_t>(scale);
    return d;
  }

  /** @brief Reads `-12.50`, `+3`, `.5` and `1.5e3`. `invalid_argument` for what is no number, and `out_of_range` if it
   * has more digits than there is room for: nothing is rounded. */
  [[nodiscard]] static result<decimal> parse(string_view text) noexcept {
    decimal d;
    const bool is_negative = text.starts_with('-');
    if (is_negative || text.starts_with('+')) {
      text = text.substr(1);
    }
    std::size_t at = 0;
    int scale = 0;
    bool has_digits = false;
    bool has_point = false;
    bool fits = true;
    for (; at < text.size(); ++at) {
      const char c = text[at];
      if (c == '.' && !has_point) {
        has_point = true;
        continue;
      }
      if (c < '0' || c > '9') {
        break;
      }
      has_digits = true;
      fits = fits && scale < most_exponent && d.digits_.multiply(10) == 0 &&
             !d.digits_.add(static_cast<std::uint32_t>(c - '0')) && d.digits_ < power<128>(max_digits);
      scale += has_point ? 1 : 0;
    }
    const auto exponent = read_exponent(text.substr(at));
    if (!has_digits || !exponent.has_value()) {
      return reloco::unexpected(error::invalid_argument);
    }
    scale -= *exponent;
    if (scale < 0 && fits && !d.digits_.is_zero()) { // 1.5e3: zeros before the point
      const unsigned zeros = 0U - static_cast<unsigned>(scale);
      fits = zeros < max_digits;
      if (fits) {
        const auto all = product(d.digits_, zeros);
        fits = all < power<256>(max_digits) && d.digits_.assign(all);
      }
    }
    if (!fits || scale > static_cast<int>(max_scale)) {
      return reloco::unexpected(error::out_of_range);
    }
    d.scale_ = static_cast<std::uint8_t>(std::max(scale, 0));
    d.is_negative_ = is_negative && !d.digits_.is_zero();
    return d;
  }

  /** @brief All digits, with the point where it belongs, and never an exponent. */
  [[nodiscard]] decimal_text to_text() const noexcept {
    decimal_text out;
    digits_type left = digits_;
    for (unsigned i = 0; !left.is_zero() || i <= scale_; ++i) {
      if (i == scale_ && i != 0) {
        out.put_before('.');
      }
      out.put_before(static_cast<char>('0' + left.divide(10)));
    }
    if (is_negative_) {
      out.put_before('-');
    }
    return out;
  }

  /** @brief How many digits are after the point. */
  [[nodiscard]] unsigned scale() const noexcept { return scale_; }
  [[nodiscard]] bool is_zero() const noexcept { return digits_.is_zero(); }
  [[nodiscard]] bool is_negative() const noexcept { return is_negative_; }

  /** @brief The digits without the point: 1999 for 19.99. `integer_overflow` if they do not fit. */
  [[nodiscard]] result<std::int64_t> digits() const noexcept {
    if (digits_.bit_length() > 63) {
      return reloco::unexpected(error::integer_overflow);
    }
    const auto n = static_cast<std::int64_t>(std::uint64_t{digits_.limb(1)} << 32U | digits_.limb(0));
    return is_negative_ ? -n : n;
  }
  /** @brief The whole number that this is. `invalid_argument` if there is more after the point than zeros: use
   * `rounded` before. */
  [[nodiscard]] result<std::int64_t> to_integer() const noexcept {
    const decimal whole = normalized();
    if (whole.scale_ != 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    return whole.digits();
  }

  [[nodiscard]] decimal operator-() const noexcept {
    decimal d = *this;
    d.is_negative_ = !is_negative_ && !is_zero();
    return d;
  }
  [[nodiscard]] decimal abs() const noexcept { return is_negative_ ? -*this : *this; }
  /** @brief The same value without zeros at the end: 2.50 is 2.5, and 100 stays 100. */
  [[nodiscard]] decimal normalized() const noexcept {
    decimal d = *this;
    while (d.scale_ != 0) {
      digits_type tenth = d.digits_;
      if (tenth.divide(10) != 0) {
        break;
      }
      d.digits_ = tenth;
      --d.scale_;
    }
    return d;
  }

  /** @brief The sum, exactly; `integer_overflow`. */
  [[nodiscard]] result<decimal> plus(const decimal &o) const noexcept {
    const unsigned scale = std::max(scale_, o.scale_);
    wide a = product(digits_, scale - scale_);
    wide b = product(o.digits_, scale - o.scale_);
    if (is_negative_ == o.is_negative_) {
      (void)a.add(b); // 2 * 10^76 is less than 2^256
      return exact(a, scale, is_negative_);
    }
    const bool is_less = a < b;
    if (is_less) {
      std::swap(a, b);
    }
    (void)a.subtract(b);
    return exact(a, scale, is_less ? o.is_negative_ : is_negative_);
  }
  /** @brief The difference, exactly; `integer_overflow`. */
  [[nodiscard]] result<decimal> minus(const decimal &o) const noexcept { return plus(-o); }
  /** @brief The product, exactly; `integer_overflow`. */
  [[nodiscard]] result<decimal> times(const decimal &o) const noexcept {
    return exact(product(digits_, o.digits_), unsigned{scale_} + o.scale_, is_negative_ != o.is_negative_);
  }
  /** @brief The product with @p scale digits after the point. */
  [[nodiscard]] result<decimal> times(const decimal &o, unsigned scale, decimal_rounding how) const noexcept {
    return rounded(product(digits_, o.digits_), unsigned{scale_} + o.scale_, is_negative_ != o.is_negative_, scale,
                   how);
  }
  /** @brief The quotient with @p scale digits after the point. `division_by_zero`. */
  [[nodiscard]] result<decimal> divided_by(const decimal &o, unsigned scale, decimal_rounding how) const noexcept {
    if (o.is_zero()) {
      return reloco::unexpected(error::division_by_zero);
    }
    if (scale > max_scale) {
      return reloco::unexpected(error::out_of_range);
    }
    // In whole numbers, and so that the quotient has the digits that are wanted.
    wide rest = widened(digits_);
    wide by = widened(o.digits_);
    const unsigned more = scale + o.scale_;
    if (more >= scale_) {
      if (!multiply(rest, more - scale_)) {
        return reloco::unexpected(error::integer_overflow); // the quotient has more than 38 digits
      }
    } else {
      by = product(o.digits_, scale_ - more);
    }
    wide quotient;
    RELOCO_RETURN_IF_ERROR(rest.divide(by, quotient));
    const bool is_exact = rest.is_zero();
    const wide same = rest;
    (void)rest.add(same); // below 2 * 10^76
    const bool is_negative = is_negative_ != o.is_negative_;
    if (goes_up(how, is_negative, quotient.is_odd(), is_exact ? part::none : half(rest.compare(by)))) {
      (void)quotient.add(1);
    }
    return fitting(quotient, scale, is_negative);
  }
  /** @brief What is left after a division to a whole number that was cut off, with the sign of this one: 7.5 after
   * division by 2 leaves 1.5. */
  [[nodiscard]] result<decimal> remainder(const decimal &o) const noexcept {
    if (o.is_zero()) {
      return reloco::unexpected(error::division_by_zero);
    }
    const unsigned scale = std::max(scale_, o.scale_);
    wide rest = product(digits_, scale - scale_);
    wide quotient;
    RELOCO_RETURN_IF_ERROR(rest.divide(product(o.digits_, scale - o.scale_), quotient));
    return exact(rest, scale, is_negative_);
  }
  /** @brief The same with @p scale digits after the point, of which zeros are added if there are fewer. */
  [[nodiscard]] result<decimal> rounded(unsigned scale, decimal_rounding how) const noexcept {
    return rounded(widened(digits_), scale_, is_negative_, scale, how);
  }

  /** @brief Share @p i of @p count ones, as equal as its digits after the point allow. All of them make up the whole:
   * 10.00 in 3 is 3.34, 3.33 and 3.33. `out_of_range` if @p i is not below @p count. */
  [[nodiscard]] result<decimal> share(std::uint32_t i, std::uint32_t count) const noexcept {
    if (i >= count) {
      return reloco::unexpected(error::out_of_range);
    }
    decimal d = *this;
    if (i < d.digits_.divide(count)) {
      (void)d.digits_.add(1);
    }
    d.is_negative_ = is_negative_ && !d.is_zero();
    return d;
  }

  /** @brief -1, 0 or 1, by value. */
  [[nodiscard]] int compare(const decimal &o) const noexcept {
    if (is_negative_ != o.is_negative_) {
      return is_negative_ ? -1 : 1;
    }
    const unsigned scale = std::max(scale_, o.scale_);
    const int n = product(digits_, scale - scale_).compare(product(o.digits_, scale - o.scale_));
    return is_negative_ ? -n : n;
  }
  friend bool operator==(const decimal &a, const decimal &b) noexcept { return a.compare(b) == 0; }
  friend bool operator!=(const decimal &a, const decimal &b) noexcept { return a.compare(b) != 0; }
  friend bool operator<(const decimal &a, const decimal &b) noexcept { return a.compare(b) < 0; }
  friend bool operator>(const decimal &a, const decimal &b) noexcept { return a.compare(b) > 0; }
  friend bool operator<=(const decimal &a, const decimal &b) noexcept { return a.compare(b) <= 0; }
  friend bool operator>=(const decimal &a, const decimal &b) noexcept { return a.compare(b) >= 0; }

private:
  friend struct hash_traits<decimal>;
  using digits_type = big_uint<128>; // 10^38 is less than 2^127
  using wide = big_uint<256>;        // 10^77 is less
  static constexpr int most_exponent = 10'000;

  /** @brief How much was dropped, of one unit of the last digit. */
  enum class part : std::uint8_t { none, below_half, one_half, above_half };
  [[nodiscard]] static part half(int compared) noexcept {
    return compared < 0 ? part::below_half : compared == 0 ? part::one_half : part::above_half;
  }

  /** @brief `1.5e3`: what follows the digits. 0 if nothing does. */
  [[nodiscard]] static optional<int> read_exponent(string_view text) noexcept {
    if (text.empty()) {
      return 0;
    }
    if (!text.starts_with('e') && !text.starts_with('E')) {
      return nullopt;
    }
    text = text.substr(1);
    const bool is_negative = text.starts_with('-');
    if (is_negative || text.starts_with('+')) {
      text = text.substr(1);
    }
    int n = 0;
    for (const char c : text) {
      if (c < '0' || c > '9') {
        return nullopt;
      }
      n = std::min(n * 10 + (c - '0'), most_exponent);
    }
    return text.empty() ? nullopt : optional<int>(is_negative ? -n : n);
  }

  /** @brief @p n times 10^@p zeros; `false` if it does not fit. */
  template <std::size_t B> [[nodiscard]] static bool multiply(big_uint<B> &n, unsigned zeros) noexcept {
    for (; zeros >= 9; zeros -= 9) {
      if (n.multiply(1'000'000'000U) != 0) {
        return false;
      }
    }
    for (; zeros != 0; --zeros) {
      if (n.multiply(10) != 0) {
        return false;
      }
    }
    return true;
  }
  /** @brief 10^@p n. */
  template <std::size_t B> [[nodiscard]] static big_uint<B> power(unsigned n) noexcept {
    big_uint<B> p(1U);
    (void)multiply(p, n);
    return p;
  }
  [[nodiscard]] static wide widened(const digits_type &n) noexcept {
    wide w;
    (void)w.assign(n);
    return w;
  }
  /** @brief @p n times 10^@p zeros, of which there are no more than 38. */
  [[nodiscard]] static wide product(const digits_type &n, unsigned zeros) noexcept {
    wide p = widened(n);
    (void)multiply(p, zeros);
    return p;
  }
  [[nodiscard]] static wide product(const digits_type &a, const digits_type &b) noexcept {
    wide p;
    for (std::size_t i = digits_type::limb_count; i-- != 0;) {
      (void)p.multiply(1U << 16U);
      (void)p.multiply(1U << 16U);
      wide some = widened(a);
      (void)some.multiply(b.limb(i));
      (void)p.add(some);
    }
    return p;
  }

  [[nodiscard]] static bool goes_up(decimal_rounding how, bool is_negative, bool is_odd, part dropped) noexcept {
    switch (how) {
    case decimal_rounding::half_even:
      return dropped == part::above_half || (dropped == part::one_half && is_odd);
    case decimal_rounding::half_up:
      return dropped >= part::one_half;
    case decimal_rounding::half_down:
      return dropped == part::above_half;
    case decimal_rounding::up:
      return dropped != part::none;
    case decimal_rounding::ceiling:
      return dropped != part::none && !is_negative;
    case decimal_rounding::floor:
      return dropped != part::none && is_negative;
    case decimal_rounding::down:
      break;
    }
    return false;
  }

  /** @brief A result that has at most `max_scale` digits after the point already. */
  [[nodiscard]] static result<decimal> fitting(const wide &n, unsigned scale, bool is_negative) noexcept {
    decimal d;
    if (n >= power<256>(max_digits) || !d.digits_.assign(n)) {
      return reloco::unexpected(error::integer_overflow);
    }
    d.scale_ = static_cast<std::uint8_t>(scale);
    d.is_negative_ = is_negative && !d.digits_.is_zero();
    return d;
  }
  /** @brief Drops zeros until it fits. */
  [[nodiscard]] static result<decimal> exact(wide n, unsigned scale, bool is_negative) noexcept {
    const wide most = power<256>(max_digits);
    while (scale > max_scale || (scale != 0 && n >= most)) {
      if (n.divide(10) != 0) {
        return reloco::unexpected(error::integer_overflow);
      }
      --scale;
    }
    return fitting(n, scale, is_negative);
  }
  [[nodiscard]] static result<decimal> rounded(wide n, unsigned scale, bool is_negative, unsigned to,
                                               decimal_rounding how) noexcept {
    if (to > max_scale) {
      return reloco::unexpected(error::out_of_range);
    }
    if (scale <= to) {
      if (!multiply(n, to - scale)) {
        return reloco::unexpected(error::integer_overflow);
      }
      return fitting(n, to, is_negative);
    }
    std::uint32_t last = 0;
    bool has_more = false; // after the last digit that is dropped
    for (; scale > to; --scale) {
      has_more = has_more || last != 0;
      last = n.divide(10);
    }
    const part dropped = last == 0 && !has_more ? part::none : half(last != 5 ? (last < 5 ? -1 : 1) : has_more ? 1 : 0);
    if (goes_up(how, is_negative, n.is_odd(), dropped)) {
      (void)n.add(1);
    }
    return fitting(n, to, is_negative);
  }

  digits_type digits_{};
  std::uint8_t scale_{0};
  bool is_negative_{false};
};

/** @brief Values that are equal have the same hash: 2.5 and 2.50. */
template <> struct hash_traits<decimal> {
  template <typename H> static void hash(H &hasher, const decimal &value) noexcept {
    const decimal d = value.normalized();
    for (std::size_t i = 0; i < decimal::digits_type::limb_count; ++i) {
      hash_value(hasher, d.digits_.limb(i));
    }
    hash_value(hasher, static_cast<std::uint32_t>(d.scale_) * 2U + (d.is_negative_ ? 1U : 0U));
  }
};

template <> struct from_str_traits<decimal> {
  static result<decimal> parse(string_view text) noexcept { return decimal::parse(text); }
};

} // namespace reloco
