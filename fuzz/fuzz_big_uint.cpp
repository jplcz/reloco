// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// big_uint.hpp: a division undone by a multiplication, text and bytes read again, and montgomery against long division.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/big_uint.hpp>

#include <cstdint>

namespace {

using reloco::big_uint;
using reloco::span;

constexpr std::size_t size = 192;
using number = big_uint<size>;
using twice = big_uint<2 * size>;

void divide(const number &a, const number &b) {
  number rest = a;
  number q;
  const bool ok = rest.divide(b, q).has_value();
  RELOCO_FUZZ_CHECK(ok == !b.is_zero());
  if (ok) {
    RELOCO_FUZZ_CHECK(rest < b);
    twice all;
    twice more;
    multiply(q, b, all);
    RELOCO_FUZZ_CHECK(more.assign(rest) && !all.add(more) && all.compare(a) == 0);
  }
}

void text(const number &a) {
  reloco::array<char, number::decimal_size> room{};
  number again;
  const auto hex = a.write_hex(room.as_span());
  RELOCO_FUZZ_CHECK(hex.has_value() && again.read_hex(*hex).has_value() && again == a);
  number gone = a;
  const auto digits = gone.write_decimal(room.as_span());
  RELOCO_FUZZ_CHECK(digits.has_value() && gone.is_zero());
  RELOCO_FUZZ_CHECK(again.read_decimal(*digits).has_value() && again == a);
  reloco::array<std::byte, number::byte_count> bytes{};
  RELOCO_FUZZ_CHECK(a.write_be(bytes.as_span()).has_value());
  RELOCO_FUZZ_CHECK(again.read_be(bytes.as_span()).has_value() && again == a);
}

void modular(const number &a, const number &b, const number &m) {
  reloco::montgomery<size> mod;
  const bool ok = mod.set_modulus(m).has_value();
  RELOCO_FUZZ_CHECK(ok == (m.is_odd() && m.bit_length() > 1));
  if (!ok) {
    return;
  }
  number am;
  number out;
  mod.enter(a, am);
  mod.multiply(am, b, out); // a * 2^size * b / 2^size
  twice all;
  twice unused;
  multiply(a, b, all);
  RELOCO_FUZZ_CHECK(all.divide(m, unused).has_value() && all.compare(out) == 0);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t length) {
  const span<const std::byte> all(reinterpret_cast<const std::byte *>(data), length);
  constexpr std::size_t bytes = number::byte_count;
  if (length < 3 * bytes) {
    return 0;
  }
  number a;
  number b;
  number m;
  RELOCO_FUZZ_CHECK(a.read_be(all.first(bytes)).has_value() && b.read_le(all.subspan(bytes, bytes)).has_value() &&
                    m.read_be(all.subspan(2 * bytes, bytes)).has_value());
  divide(a, b);
  divide(b, m);
  text(a);
  modular(a, b, m);
  return 0;
}
