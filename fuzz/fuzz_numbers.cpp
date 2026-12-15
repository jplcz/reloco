// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Integer text parsing, int_ops.hpp, the checked/saturating/wrapping wrappers, try_from, wide_int (fixed_int.hpp)
// and fixed_point, against references.
//
// Input: [mode] then mode-specific bytes.
// - 0, parsing: [radix] text. string_view::try_parse<T>(radix), try_consume_int<T> and from_str<T> for every
//   integer type, against an independent model of the documented grammar ([+-]digits, radix 2..36).
// - 1, int_ops: pairs of operands for every integer type up to 64 bits. checked_/wrapping_/saturating_/
//   overflowing_ add, sub, mul; checked div, rem, neg, abs; checked_cast and try_from to every type; the checked<T>,
//   saturating<T> and wrapping<T> wrappers. Reference: the compiler's __builtin_*_overflow (harness only: reloco
//   itself never uses builtins) and plain comparisons.
// - 2, wide_int: wide_int<64> and wide_int<128> (signed and unsigned) against int64/uint64 and __int128 for every
//   operator, shift amounts past the width included, and the conversions between widths; wide_int<256> through
//   identities: q * b + r == a with |r| < |b|, shifts that compose, and products of 128-bit values that divide back.
// - 3, fixed_point: sqrt is exact (r^2 <= raw << F < (r + 1)^2) for 32-, 64- and 128-bit representations (the last
//   with a wide_int<256> intermediate), and fixed_point<__int128, F> multiplies and divides like
//   fixed_point<int64_t, F> whenever the 64-bit result fits.

#include "fuzz_common.hpp"

#include <reloco/checked.hpp>
#include <reloco/convert.hpp>
#include <reloco/fixed_int.hpp>
#include <reloco/fixed_point.hpp>
#include <reloco/from_str.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/saturating.hpp>
#include <reloco/string_view.hpp>
#include <reloco/wrapping.hpp>

#include <limits>
#include <type_traits>

#if !defined(__SIZEOF_INT128__)
#error "fuzz_numbers needs __int128 as its reference"
#endif

namespace {

using reloco::error;
using reloco_fuzz::input;
// __extension__: GCC -Wpedantic otherwise rejects __int128.
__extension__ typedef __int128 i128;
__extension__ typedef unsigned __int128 u128;

template <typename T> T take(input &in) {
  u128 v = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    v |= static_cast<u128>(in.take_byte()) << (8U * i);
  }
  return static_cast<T>(v);
}

template <typename T> constexpr i128 min_of() { return static_cast<i128>(std::numeric_limits<T>::min()); }
template <typename T> constexpr i128 max_of() { return static_cast<i128>(std::numeric_limits<T>::max()); }

template <typename F> void for_each_int(F &&f) {
  f(std::int8_t{});
  f(std::uint8_t{});
  f(std::int16_t{});
  f(std::uint16_t{});
  f(std::int32_t{});
  f(std::uint32_t{});
  f(std::int64_t{});
  f(std::uint64_t{});
}

// ---- 0: parsing ----------------------------------------------------------------------------------------------------

struct model_parse {
  bool ok = false;
  error err = error::invalid_argument;
  i128 value = 0;
  std::size_t used = 0;
};

unsigned digit_of(char c) {
  if (c >= '0' && c <= '9') {
    return static_cast<unsigned>(c - '0');
  }
  if (c >= 'a' && c <= 'z') {
    return static_cast<unsigned>(c - 'a') + 10U;
  }
  if (c >= 'A' && c <= 'Z') {
    return static_cast<unsigned>(c - 'A') + 10U;
  }
  return 99;
}

/** @brief The documented grammar: [+-]digits; `-` only for signed types; the whole text unless @p prefix. */
template <typename T> model_parse model(reloco::string_view s, unsigned radix, bool prefix) {
  model_parse m;
  std::size_t i = 0;
  bool negative = false;
  if (i < s.size() && s[i] == '+') {
    ++i;
  } else if (i < s.size() && s[i] == '-') {
    if (!std::is_signed_v<T>) {
      return m;
    }
    negative = true;
    ++i;
  }
  const std::size_t first_digit = i;
  i128 acc = 0;
  constexpr i128 cap = static_cast<i128>(1) << 100; // far past every type: saturate here
  for (; i < s.size() && digit_of(s[i]) < radix; ++i) {
    acc = acc * radix + digit_of(s[i]);
    if (acc > cap) {
      acc = cap;
    }
  }
  if (i == first_digit) {
    return m;
  }
  const i128 value = negative ? -acc : acc;
  if (value < min_of<T>() || value > max_of<T>()) {
    m.err = error::out_of_range;
    return m;
  }
  if (!prefix && i != s.size()) {
    return m; // stray characters (checked only once the number itself fit)
  }
  m.ok = true;
  m.value = value;
  m.used = i;
  return m;
}

void fuzz_parse(input &in) {
  const unsigned radix = 2U + in.take_byte() % 35U;
  const reloco::string_view text = in.text();
  for_each_int([&](auto zero) {
    using T = decltype(zero);
    const model_parse whole = model<T>(text, radix, false);
    const auto r = text.template try_parse<T>(radix);
    RELOCO_FUZZ_CHECK(r.has_value() == whole.ok);
    if (whole.ok) {
      RELOCO_FUZZ_CHECK(static_cast<i128>(*r) == whole.value);
    } else {
      RELOCO_FUZZ_CHECK(r.error() == whole.err);
    }

    const model_parse head = model<T>(text, radix, true);
    reloco::string_view rest = text;
    const auto c = rest.template try_consume_int<T>(radix);
    RELOCO_FUZZ_CHECK(c.has_value() == head.ok);
    if (head.ok) {
      RELOCO_FUZZ_CHECK(static_cast<i128>(*c) == head.value);
      RELOCO_FUZZ_CHECK(rest.size() == text.size() - head.used);
    } else {
      RELOCO_FUZZ_CHECK(c.error() == head.err);
      RELOCO_FUZZ_CHECK(rest.size() == text.size()); // a failed consume leaves the view alone
    }

    const auto d = reloco::from_str<T>(text);
    const auto d10 = text.template try_parse<T>(10);
    RELOCO_FUZZ_CHECK(d.has_value() == d10.has_value());
    RELOCO_FUZZ_CHECK(d.has_value() ? *d == *d10 : d.error() == d10.error());
  });
  const auto b = reloco::from_str<bool>(text);
  RELOCO_FUZZ_CHECK(b.has_value() == (text == "true" || text == "false"));
}

// ---- 1: int_ops ----------------------------------------------------------------------------------------------------

template <typename T> T saturate_toward(bool high) {
  return high ? std::numeric_limits<T>::max() : std::numeric_limits<T>::min();
}

template <typename T> void check_ops(T a, T b) {
  constexpr bool is_signed = std::is_signed_v<T>;
  T wrapped{};

  // add
  bool over = __builtin_add_overflow(a, b, &wrapped);
  {
    const auto c = reloco::checked_add(a, b);
    RELOCO_FUZZ_CHECK(c.has_value() == !over && (over ? c.error() == error::integer_overflow : *c == wrapped));
    RELOCO_FUZZ_CHECK(reloco::wrapping_add(a, b) == wrapped);
    RELOCO_FUZZ_CHECK(reloco::saturating_add(a, b) == (over ? saturate_toward<T>(!is_signed || b > 0) : wrapped));
    const auto o = reloco::overflowing_add(a, b);
    RELOCO_FUZZ_CHECK(o.value == wrapped && o.overflowed == over);
    RELOCO_FUZZ_CHECK((reloco::saturating<T>(a) + reloco::saturating<T>(b)).get() == reloco::saturating_add(a, b));
    RELOCO_FUZZ_CHECK((reloco::wrapping<T>(a) + reloco::wrapping<T>(b)).get() == wrapped);
    const auto w = reloco::checked<T>(a).try_add(reloco::checked<T>(b));
    RELOCO_FUZZ_CHECK(w.has_value() == !over && (over || w->get() == wrapped));
  }
  // sub
  over = __builtin_sub_overflow(a, b, &wrapped);
  {
    const auto c = reloco::checked_sub(a, b);
    RELOCO_FUZZ_CHECK(c.has_value() == !over && (over ? c.error() == error::integer_overflow : *c == wrapped));
    RELOCO_FUZZ_CHECK(reloco::wrapping_sub(a, b) == wrapped);
    RELOCO_FUZZ_CHECK(reloco::saturating_sub(a, b) == (over ? saturate_toward<T>(is_signed && b < 0) : wrapped));
    const auto o = reloco::overflowing_sub(a, b);
    RELOCO_FUZZ_CHECK(o.value == wrapped && o.overflowed == over);
    RELOCO_FUZZ_CHECK((reloco::saturating<T>(a) - reloco::saturating<T>(b)).get() == reloco::saturating_sub(a, b));
    RELOCO_FUZZ_CHECK((reloco::wrapping<T>(a) - reloco::wrapping<T>(b)).get() == wrapped);
    const auto w = reloco::checked<T>(a).try_sub(reloco::checked<T>(b));
    RELOCO_FUZZ_CHECK(w.has_value() == !over && (over || w->get() == wrapped));
  }
  // mul
  over = __builtin_mul_overflow(a, b, &wrapped);
  {
    const auto c = reloco::checked_mul(a, b);
    RELOCO_FUZZ_CHECK(c.has_value() == !over && (over ? c.error() == error::integer_overflow : *c == wrapped));
    RELOCO_FUZZ_CHECK(reloco::wrapping_mul(a, b) == wrapped);
    const bool negative = is_signed && ((a < 0) != (b < 0));
    RELOCO_FUZZ_CHECK(reloco::saturating_mul(a, b) == (over ? saturate_toward<T>(!negative) : wrapped));
    const auto o = reloco::overflowing_mul(a, b);
    RELOCO_FUZZ_CHECK(o.value == wrapped && o.overflowed == over);
    RELOCO_FUZZ_CHECK((reloco::saturating<T>(a) * reloco::saturating<T>(b)).get() == reloco::saturating_mul(a, b));
    RELOCO_FUZZ_CHECK((reloco::wrapping<T>(a) * reloco::wrapping<T>(b)).get() == wrapped);
    const auto w = reloco::checked<T>(a).try_mul(reloco::checked<T>(b));
    RELOCO_FUZZ_CHECK(w.has_value() == !over && (over || w->get() == wrapped));
  }
  // div, rem
  {
    const bool min_by_minus_one = is_signed && a == std::numeric_limits<T>::min() && b == static_cast<T>(-1);
    const auto q = reloco::checked_div(a, b);
    const auto r = reloco::checked_rem(a, b);
    const auto wq = reloco::checked<T>(a).try_div(reloco::checked<T>(b));
    const auto wr = reloco::checked<T>(a).try_rem(reloco::checked<T>(b));
    if (b == 0) {
      RELOCO_FUZZ_CHECK(!q && q.error() == error::division_by_zero);
      RELOCO_FUZZ_CHECK(!r && r.error() == error::division_by_zero);
      RELOCO_FUZZ_CHECK(!wq && !wr);
    } else if (min_by_minus_one) {
      RELOCO_FUZZ_CHECK(!q && q.error() == error::integer_overflow);
      RELOCO_FUZZ_CHECK(!r && r.error() == error::integer_overflow);
      RELOCO_FUZZ_CHECK(!wq && !wr);
    } else {
      RELOCO_FUZZ_CHECK(q && *q == static_cast<T>(a / b));
      RELOCO_FUZZ_CHECK(r && *r == static_cast<T>(a % b));
      RELOCO_FUZZ_CHECK(wq && wq->get() == *q && wr && wr->get() == *r);
    }
  }
  // neg, abs
  {
    const auto n = reloco::checked_neg(a);
    const auto wn = reloco::checked<T>(a).try_neg();
    bool fits = false;
    if constexpr (is_signed) {
      fits = a != std::numeric_limits<T>::min();
    } else {
      fits = a == 0;
    }
    RELOCO_FUZZ_CHECK(n.has_value() == fits && wn.has_value() == fits);
    if (fits) {
      RELOCO_FUZZ_CHECK(static_cast<i128>(*n) == -static_cast<i128>(a) && wn->get() == *n);
    } else {
      RELOCO_FUZZ_CHECK(n.error() == error::integer_overflow);
    }
    if constexpr (is_signed) {
      const auto ab = reloco::checked_abs(a);
      RELOCO_FUZZ_CHECK(ab.has_value() == fits);
      if (fits) {
        RELOCO_FUZZ_CHECK(static_cast<i128>(*ab) == (a < 0 ? -static_cast<i128>(a) : static_cast<i128>(a)));
      }
    }
    RELOCO_FUZZ_CHECK((-reloco::wrapping<T>(a)).get() == reloco::wrapping_sub(T{0}, a));
    RELOCO_FUZZ_CHECK((-reloco::saturating<T>(a)).get() == reloco::saturating_sub(T{0}, a));
  }
  // casts to every type
  for_each_int([&](auto zero) {
    using To = decltype(zero);
    const bool fits = static_cast<i128>(a) >= min_of<To>() && static_cast<i128>(a) <= max_of<To>();
    const auto c = reloco::checked_cast<To>(a);
    RELOCO_FUZZ_CHECK(c.has_value() == fits);
    if (fits) {
      RELOCO_FUZZ_CHECK(static_cast<i128>(*c) == static_cast<i128>(a));
    } else {
      RELOCO_FUZZ_CHECK(c.error() == error::integer_overflow);
    }
    const auto t = reloco::try_from<To>(a);
    RELOCO_FUZZ_CHECK(t.has_value() == fits && (!fits || *t == *c));
  });
}

void fuzz_int_ops(input &in) {
  while (in.size() > 0) {
    switch (in.take_byte() % 8U) {
    case 0: {
      const auto a = take<std::int8_t>(in);
      check_ops(a, take<std::int8_t>(in));
      break;
    }
    case 1: {
      const auto a = take<std::uint8_t>(in);
      check_ops(a, take<std::uint8_t>(in));
      break;
    }
    case 2: {
      const auto a = take<std::int16_t>(in);
      check_ops(a, take<std::int16_t>(in));
      break;
    }
    case 3: {
      const auto a = take<std::uint16_t>(in);
      check_ops(a, take<std::uint16_t>(in));
      break;
    }
    case 4: {
      const auto a = take<std::int32_t>(in);
      check_ops(a, take<std::int32_t>(in));
      break;
    }
    case 5: {
      const auto a = take<std::uint32_t>(in);
      check_ops(a, take<std::uint32_t>(in));
      break;
    }
    case 6: {
      const auto a = take<std::int64_t>(in);
      check_ops(a, take<std::int64_t>(in));
      break;
    }
    default: {
      const auto a = take<std::uint64_t>(in);
      check_ops(a, take<std::uint64_t>(in));
      break;
    }
    }
  }
}

// ---- 2: wide_int ---------------------------------------------------------------------------------------------------

template <std::size_t N, bool S> using wide = reloco::detail::wide_int<N, S>;

/** @brief wide_int<N, S> against the native integer @p Native of the same width, for every operator. */
template <std::size_t N, bool S, typename Native> void check_wide_vs_native(Native a, Native b, unsigned shift) {
  using W = wide<N, S>;
  using U = std::conditional_t<(N == 64), std::uint64_t, u128>; // wraparound arithmetic without signed UB
  const W wa(a);
  const W wb(b);
  const auto ua = static_cast<U>(a);
  const auto ub = static_cast<U>(b);
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa) == a);
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa + wb) == static_cast<Native>(static_cast<U>(ua + ub)));
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa - wb) == static_cast<Native>(static_cast<U>(ua - ub)));
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa * wb) == static_cast<Native>(static_cast<U>(ua * ub)));
  RELOCO_FUZZ_CHECK(static_cast<Native>(-wa) == static_cast<Native>(static_cast<U>(U{0} - ua)));
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa & wb) == static_cast<Native>(a & b));
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa | wb) == static_cast<Native>(a | b));
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa ^ wb) == static_cast<Native>(a ^ b));
  RELOCO_FUZZ_CHECK(static_cast<Native>(~wa) == static_cast<Native>(~a));
  RELOCO_FUZZ_CHECK((wa == wb) == (a == b) && (wa != wb) == (a != b));
  RELOCO_FUZZ_CHECK((wa < wb) == (a < b) && (wa <= wb) == (a <= b) && (wa > wb) == (a > b) && (wa >= wb) == (a >= b));
  RELOCO_FUZZ_CHECK(wa.is_negative() == (S && a < 0));

  // Shifts: native shifts by N or more are undefined; wide_int gives 0 (<<) or the sign fill (>>).
  const Native shl = shift < N ? static_cast<Native>(static_cast<U>(ua << shift)) : Native{0};
  Native shr{};
  if (shift < N) {
    shr = static_cast<Native>(a >> shift); // arithmetic for signed, as C++20 defines (and every compiler did)
  } else {
    shr = (S && a < 0) ? static_cast<Native>(-1) : Native{0};
  }
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa << shift) == shl);
  RELOCO_FUZZ_CHECK(static_cast<Native>(wa >> shift) == shr);

  if (b != 0) {
    const bool min_by_minus_one = S && a == std::numeric_limits<Native>::min() && b == static_cast<Native>(-1);
    if (min_by_minus_one) { // undefined natively; wide_int wraps
      RELOCO_FUZZ_CHECK(static_cast<Native>(wa / wb) == a && static_cast<Native>(wa % wb) == 0);
    } else {
      RELOCO_FUZZ_CHECK(static_cast<Native>(wa / wb) == a / b);
      RELOCO_FUZZ_CHECK(static_cast<Native>(wa % wb) == a % b);
    }
  }

  // Widening sign- or zero-extends; narrowing truncates.
  const wide<256, S> w256(wa);
  RELOCO_FUZZ_CHECK(static_cast<Native>(static_cast<W>(w256)) == a);
  RELOCO_FUZZ_CHECK(w256.is_negative() == wa.is_negative());
  RELOCO_FUZZ_CHECK(static_cast<std::int32_t>(wa) == static_cast<std::int32_t>(a));
  RELOCO_FUZZ_CHECK(static_cast<std::uint16_t>(wa) == static_cast<std::uint16_t>(a));
}

template <bool S> wide<256, S> take_wide256(input &in) {
  wide<256, S> v;
  for (std::size_t i = 0; i < 8; ++i) {
    v.set_limb(i, take<std::uint32_t>(in));
  }
  return v;
}

template <bool S> wide<256, S> magnitude(const wide<256, S> &v) { return v.is_negative() ? -v : v; }

template <bool S> void check_wide256(const wide<256, S> &a, const wide<256, S> &b, unsigned s1, unsigned s2) {
  using W = wide<256, S>;
  using UW = wide<256, false>;
  RELOCO_FUZZ_CHECK((a + b) - b == a);
  RELOCO_FUZZ_CHECK(a - b == a + (-b));
  RELOCO_FUZZ_CHECK(a * (b + W(1)) == a * b + a);
  RELOCO_FUZZ_CHECK(~(a ^ b) == (~a ^ b));
  if (b != W(0)) {
    const W q = a / b;
    const W r = a % b;
    RELOCO_FUZZ_CHECK(q * b + r == a);
    // |r| < |b|, compared as unsigned: the magnitude of the most negative value is 2^255, still exact unsigned.
    RELOCO_FUZZ_CHECK(UW(magnitude(r)) < UW(magnitude(b)));
    if (S && r != W(0)) {
      RELOCO_FUZZ_CHECK(r.is_negative() == a.is_negative()); // the remainder takes the dividend's sign
    }
  }
  // Shifts compose while the total stays inside the width.
  s1 %= 256U;
  s2 %= 256U;
  if (s1 + s2 < 256U) {
    RELOCO_FUZZ_CHECK(((a << s1) << s2) == (a << (s1 + s2)));
    RELOCO_FUZZ_CHECK(((a >> s1) >> s2) == (a >> (s1 + s2)));
  }
  RELOCO_FUZZ_CHECK((a << 256U) == W(0));
  RELOCO_FUZZ_CHECK((a >> 300U) == (a.is_negative() ? W(-1) : W(0)));
}

/** @brief A 256-bit product of two 128-bit values is exact: it divides back, and its low half is the native one. */
void check_wide_product(u128 a, u128 b) {
  using W = wide<256, false>;
  using SW = wide<256, true>;
  const W p = W(a) * W(b);
  RELOCO_FUZZ_CHECK(static_cast<u128>(p) == a * b);
  if (a != 0) {
    RELOCO_FUZZ_CHECK(p / W(a) == W(b) && p % W(a) == W(0));
  }
  const auto sa = static_cast<i128>(a >> 1U);
  const auto sb = -static_cast<i128>(b >> 1U);
  const SW sp = SW(sa) * SW(sb);
  RELOCO_FUZZ_CHECK(sp.is_negative() == (sa != 0 && sb != 0));
  if (sa != 0) {
    RELOCO_FUZZ_CHECK(sp / SW(sa) == SW(sb));
  }
}

void fuzz_wide(input &in) {
  while (in.size() > 0) {
    const std::uint8_t op = in.take_byte();
    const unsigned shift = in.take_byte();
    switch (op % 6U) {
    case 0: {
      const auto a = take<std::int64_t>(in);
      check_wide_vs_native<64, true>(a, take<std::int64_t>(in), shift % 80U);
      break;
    }
    case 1: {
      const auto a = take<std::uint64_t>(in);
      check_wide_vs_native<64, false>(a, take<std::uint64_t>(in), shift % 80U);
      break;
    }
    case 2: {
      const auto a = take<i128>(in);
      check_wide_vs_native<128, true>(a, take<i128>(in), shift % 160U);
      break;
    }
    case 3: {
      const auto a = take<u128>(in);
      check_wide_vs_native<128, false>(a, take<u128>(in), shift % 160U);
      break;
    }
    case 4: {
      const auto a = take_wide256<true>(in);
      const auto b = take_wide256<true>(in);
      check_wide256<true>(a, b, shift, in.take_byte());
      const auto ua = take_wide256<false>(in);
      check_wide256<false>(ua, take_wide256<false>(in), shift, in.take_byte());
      break;
    }
    default: {
      const auto a = take<u128>(in);
      check_wide_product(a, take<u128>(in));
      break;
    }
    }
  }
}

// ---- 3: fixed_point ------------------------------------------------------------------------------------------------

/** @brief sqrt(x).raw() == floor(sqrt(raw << F)), checked in @p Check, wide enough for (r + 1)^2. */
template <typename Rep, unsigned F, typename Check> void check_sqrt(Rep raw) {
  using fp = reloco::fixed_point<Rep, F>;
  const Rep r = fp::from_raw(raw).sqrt().raw();
  if (raw <= 0) {
    RELOCO_FUZZ_CHECK(r == 0);
    return;
  }
  const Check scaled = Check(raw) << F;
  const Check root = Check(r);
  RELOCO_FUZZ_CHECK(root * root <= scaled);
  RELOCO_FUZZ_CHECK(scaled < (root + Check(1)) * (root + Check(1)));
}

template <unsigned F> void check_mul_div(std::int64_t a, std::int64_t b) {
  using narrow = reloco::fixed_point<std::int64_t, F>;
  using broad = reloco::fixed_point<i128, F>; // multiplies and divides through wide_int<256>
  const i128 product = static_cast<i128>(a) * b / (static_cast<i128>(1) << F);
  if (product >= min_of<std::int64_t>() && product <= max_of<std::int64_t>()) {
    RELOCO_FUZZ_CHECK((narrow::from_raw(a) * narrow::from_raw(b)).raw() == product);
    RELOCO_FUZZ_CHECK((broad::from_raw(a) * broad::from_raw(b)).raw() == product);
  }
  if (b != 0) {
    const i128 quotient = (static_cast<i128>(a) * (static_cast<i128>(1) << F)) / b;
    if (quotient >= min_of<std::int64_t>() && quotient <= max_of<std::int64_t>()) {
      RELOCO_FUZZ_CHECK((narrow::from_raw(a) / narrow::from_raw(b)).raw() == quotient);
      RELOCO_FUZZ_CHECK((broad::from_raw(a) / broad::from_raw(b)).raw() == quotient);
    }
  }
}

void fuzz_fixed_point(input &in) {
  while (in.size() > 0) {
    switch (in.take_byte() % 6U) {
    case 0:
      check_sqrt<std::int32_t, 16, std::int64_t>(take<std::int32_t>(in));
      break;
    case 1:
      check_sqrt<std::uint32_t, 11, std::uint64_t>(take<std::uint32_t>(in));
      break;
    case 2:
      check_sqrt<std::int64_t, 32, i128>(take<std::int64_t>(in));
      break;
    case 3:
      check_sqrt<i128, 64, wide<256, true>>(take<i128>(in));
      break;
    case 4: {
      const auto a = take<std::int64_t>(in);
      check_mul_div<16>(a, take<std::int64_t>(in));
      break;
    }
    default: {
      const auto a = take<std::int64_t>(in);
      check_mul_div<32>(a, take<std::int64_t>(in));
      break;
    }
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  switch (in.take_byte() % 4U) {
  case 0:
    fuzz_parse(in);
    break;
  case 1:
    fuzz_int_ops(in);
    break;
  case 2:
    fuzz_wide(in);
    break;
  default:
    fuzz_fixed_point(in);
    break;
  }
  return 0;
}
