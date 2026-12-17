// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C17: a value is made only from what its type holds. Converting a value to an enum without a fixed
// underlying type, which holds only what its enumerators' bits can, is unsafe code unless the value is a constant
// it holds; reinterpreting bits as a type some bit patterns of which are not values (bool, such an enum, a pointer,
// or a class or array holding one) with std::bit_cast is unsafe code.
//
// Rust:      std::mem::transmute is unsafe; an integer becomes an enum through a checked conversion (TryFrom).
// Prevents:  invalid values, which are undefined behaviour: a bool that is neither true nor false, an enum value
//            a switch over it does not expect, a pointer made from bits.
// Derived:   whether the enum's underlying type is fixed, and what the target type's bit patterns are.

// checks: reloco-unsafe

#include "rules.hpp"

#include <bit>
#include <cstdint>

using rules::sink;

namespace c17 {
enum color { red, green, blue };         // holds 0 to 3 (two bits)
enum class mode : std::uint8_t { a, b }; // holds every std::uint8_t
enum level : int { low, high };          // holds every int
struct flags {
  bool on;
  std::uint8_t bits;
};
struct pixel {
  std::uint8_t r, g, b, a;
};
} // namespace c17

// case: bad integer_to_unfixed_enum
void bad_integer_to_unfixed_enum(int n) {
  const auto c = static_cast<c17::color>(n); // expect: reloco-unsafe
  sink(c == c17::red ? 1 : 0);
}

// case: good constant_the_enum_holds
void good_constant_the_enum_holds() {
  const auto c = static_cast<c17::color>(2);
  sink(c == c17::blue ? 1 : 0);
}

// case: bad constant_the_enum_does_not_hold
void bad_constant_the_enum_does_not_hold() {
  const auto c = static_cast<c17::color>(9); // expect: reloco-unsafe
  sink(c == c17::blue ? 1 : 0);
}

// case: good integer_to_fixed_enum
void good_integer_to_fixed_enum(int n) {
  const auto m = static_cast<c17::mode>(n);
  const auto l = static_cast<c17::level>(n);
  sink(m == c17::mode::a && l == c17::low ? 1 : 0);
}

// case: bad bit_cast_to_bool
void bad_bit_cast_to_bool(std::uint8_t b) {
  const bool on = std::bit_cast<bool>(b); // expect: reloco-unsafe
  sink(on ? 1 : 0);
}

// case: bad bit_cast_to_a_class_holding_a_bool
void bad_bit_cast_to_a_class_holding_a_bool(std::uint16_t raw) {
  const auto f = std::bit_cast<c17::flags>(raw); // expect: reloco-unsafe
  sink(f.bits);
}

// case: bad bit_cast_to_a_pointer
void bad_bit_cast_to_a_pointer(std::uintptr_t raw) {
  const int *p = std::bit_cast<const int *>(raw); // expect: reloco-unsafe
  sink(p != nullptr ? 1 : 0);
}

// case: good bit_cast_between_plain_values
void good_bit_cast_between_plain_values(std::uint32_t raw) {
  const auto px = std::bit_cast<c17::pixel>(raw);
  const auto f = std::bit_cast<float>(raw);
  sink(px.r + (f > 0.0F ? 1 : 0));
}

// case: good bit_cast_in_unsafe_code
void good_bit_cast_in_unsafe_code(std::uint8_t b) {
  if (b > 1)
    return;
  bool on = false;
  RULES_UNSAFE("b is 0 or 1, checked above: both are bool values") { on = std::bit_cast<bool>(b); }
  sink(on ? 1 : 0);
}
