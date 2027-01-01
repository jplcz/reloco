// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// decimal.hpp: any texts as numbers, and calculations with them.
//
// - A number's text is read back as the same number, with the same digits.
// - What was added can be taken away again, and a product has the order of its factors and the sign that it should.
// - A rounded quotient is off by less than one unit, or by half a unit at most, and never to the wrong side.
// - Shares make up the whole. Comparing is an order, and values that are equal have one hash.
//
// Input: a way of rounding, a scale and a count (1 byte each), then two numbers with a space between them.

#include "fuzz_common.hpp"

#include <reloco/decimal.hpp>

namespace {

using reloco::decimal;
using rounding = reloco::decimal_rounding;

void check_text(const decimal &d) {
  const auto text = d.to_text();
  const auto back = decimal::parse(text.view());
  RELOCO_FUZZ_CHECK(back && *back == d && back->scale() == d.scale());
}

void check_quotient(const decimal &a, const decimal &b, unsigned scale, rounding how) {
  const auto q = a.divided_by(b, scale, how);
  if (!q) {
    return;
  }
  check_text(*q);
  RELOCO_FUZZ_CHECK(q->scale() == scale);
  const auto back = q->times(b);
  const auto off = back ? a.minus(*back) : back; // of b units
  const auto unit = b.abs().times(decimal::from_parts(1, scale).value());
  const auto twice = off ? off->times(decimal(2)) : off;
  if (!unit || !twice) {
    return;
  }
  const bool to_nearest = how <= rounding::half_down;
  RELOCO_FUZZ_CHECK(to_nearest ? twice->abs() <= *unit : off->abs() < *unit);
  const bool is_negative = a.is_negative() != b.is_negative();
  const int side = q->abs().times(b.abs()).value().compare(a.abs()); // 1: away from zero
  RELOCO_FUZZ_CHECK(how != rounding::down || side <= 0);
  RELOCO_FUZZ_CHECK(how != rounding::up || side >= 0);
  RELOCO_FUZZ_CHECK(how != rounding::floor || (is_negative ? side >= 0 : side <= 0));
  RELOCO_FUZZ_CHECK(how != rounding::ceiling || (is_negative ? side <= 0 : side >= 0));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const auto how = static_cast<rounding>(in.take_byte() % 7U);
  const unsigned scale = in.take_byte() % 40U;
  const unsigned count = in.take_byte() % 8U;
  const auto text = in.text();
  const std::size_t space = text.find(' ');
  const auto a = decimal::parse(text.substr(0, space));
  const auto b = decimal::parse(space == reloco::string_view::npos ? "3" : text.substr(space + 1));
  if (!a || !b) {
    return 0;
  }
  check_text(*a);
  const int order = a->compare(*b);
  RELOCO_FUZZ_CHECK(b->compare(*a) == -order);
  const reloco::hash<decimal> hash;
  RELOCO_FUZZ_CHECK(order != 0 || hash(*a) == hash(*b));
  if (const auto sum = a->plus(*b)) {
    check_text(*sum);
    RELOCO_FUZZ_CHECK(sum->compare(*a) == b->compare(decimal()));
    if (const auto back = sum->minus(*b)) {
      RELOCO_FUZZ_CHECK(*back == *a);
    }
  }
  if (const auto all = a->times(*b)) {
    check_text(*all);
    RELOCO_FUZZ_CHECK(*all == b->times(*a).value() && all->is_zero() == (a->is_zero() || b->is_zero()));
    RELOCO_FUZZ_CHECK(all->is_zero() || all->is_negative() == (a->is_negative() != b->is_negative()));
    if (!b->is_zero()) {
      if (const auto back = all->divided_by(*b, a->scale(), how)) {
        RELOCO_FUZZ_CHECK(*back == *a);
      }
    }
  }
  check_quotient(*a, *b, scale, how);
  if (const auto rest = a->remainder(*b)) {
    RELOCO_FUZZ_CHECK(rest->abs() < b->abs() && (rest->is_zero() || rest->is_negative() == a->is_negative()));
  }
  decimal whole;
  for (unsigned i = 0; i < count; ++i) {
    whole = whole.plus(a->share(i, count).value()).value();
  }
  RELOCO_FUZZ_CHECK(count == 0 || whole == *a);
  return 0;
}
