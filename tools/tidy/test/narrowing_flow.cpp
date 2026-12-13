// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-narrowing-flow
#include <cstdint>

std::uint8_t ok_mask(std::uint32_t x) noexcept { return static_cast<std::uint8_t>(x & 0xFFu); }
std::uint8_t ok_mod(std::uint32_t x) noexcept { return static_cast<std::uint8_t>(x % 256u); }
std::uint8_t ok_shift(std::uint32_t x) noexcept { return static_cast<std::uint8_t>(x >> 24); }
std::uint8_t ok_constant() noexcept { return static_cast<std::uint8_t>(200); }
std::uint64_t ok_widen(std::uint32_t x) noexcept { return static_cast<std::uint64_t>(x); }
std::uint32_t ok_small(std::uint8_t a, std::uint8_t b) noexcept { return static_cast<std::uint32_t>(a + b); }
std::uint8_t ok_bytes(char c) noexcept { return static_cast<std::uint8_t>(c); }
std::int16_t ok_clamped(std::int32_t x) noexcept { return static_cast<std::int16_t>(x % 1000); }

std::uint8_t bad_truncate(std::uint32_t x) noexcept { return static_cast<std::uint8_t>(x); }  // expect: reloco-narrowing-flow
std::uint32_t bad_sign(std::int32_t x) noexcept { return static_cast<std::uint32_t>(x); }  // expect: reloco-narrowing-flow
std::int32_t bad_unsigned_big(std::uint64_t x) noexcept { return static_cast<std::int32_t>(x >> 8); }  // expect: reloco-narrowing-flow
std::uint8_t bad_arith(std::uint8_t a, std::uint8_t b) noexcept { return static_cast<std::uint8_t>(a + b); }  // expect: reloco-narrowing-flow
std::uint16_t suppressed(std::uint32_t x) noexcept { return static_cast<std::uint16_t>(x); }  // NOLINT(reloco-narrowing-flow)
// An all-ones constant is a deliberate mask, not a narrowing.
std::uint32_t all_ones() noexcept { return static_cast<std::uint32_t>(-1); }

// A counting loop bounds its variable: [0, 9] fits a byte.
std::uint8_t ok_loop_bound() noexcept {
  std::uint8_t last = 0;
  for (std::int32_t i = 0; i < 10; ++i)
    last = static_cast<std::uint8_t>(i);
  return last;
}
// The body rewrites the variable, so the bound proves nothing.
std::uint8_t bad_loop_written(std::uint32_t k) noexcept {
  std::uint8_t last = 0;
  for (std::uint32_t i = 0; i < 10; ++i) {
    i = k;
    last = static_cast<std::uint8_t>(i);  // expect: reloco-narrowing-flow
  }
  return last;
}
// The bound does not fit a byte.
std::uint8_t bad_loop_wide() noexcept {
  std::uint8_t last = 0;
  for (std::uint32_t i = 0; i < 1000; ++i)
    last = static_cast<std::uint8_t>(i);  // expect: reloco-narrowing-flow
  return last;
}
// Division by a constant bounds a dividend of either sign: [-35, 220] / 40 is [0, 5].
std::uint8_t cube_level(std::uint8_t v) noexcept { return static_cast<std::uint8_t>((v - 35) / 40); }
// ... and a negative result is still caught: [-300, -45] / 2 is [-150, -22].
std::uint8_t bad_negative_quotient(std::uint8_t v) noexcept {
  return static_cast<std::uint8_t>((v - 300) / 2);  // expect: reloco-narrowing-flow
}
// A negative divisor flips the range: [0, 255] / -1 is [-255, 0].
std::int8_t bad_negative_divisor(std::uint8_t v) noexcept { return static_cast<std::int8_t>(v / -1); }  // expect: reloco-narrowing-flow
std::int16_t negative_divisor(std::uint8_t v) noexcept { return static_cast<std::int16_t>(v / -2); }
// Or/xor of non-negative operands stays below the next power of two: flag enums combine within their type.
enum class flags8 : std::uint8_t { a = 1, b = 0x80 };
flags8 combine(flags8 x, flags8 y) noexcept {
  return static_cast<flags8>(static_cast<std::uint8_t>(x) | static_cast<std::uint8_t>(y));
}
std::uint8_t toggle(std::uint8_t x, std::uint8_t y) noexcept { return static_cast<std::uint8_t>(x ^ y); }
// ... but a wider operand still overflows the byte.
std::uint8_t bad_wide_or(std::uint8_t x, std::uint16_t y) noexcept { return static_cast<std::uint8_t>(x | y); }  // expect: reloco-narrowing-flow
// A left shift by a known amount scales the range: [0, 15] << 4 is [0, 240].
std::uint8_t high_nibble(std::uint8_t v) noexcept { return static_cast<std::uint8_t>((v & 0x0FU) << 4U); }
std::uint8_t bad_shift(std::uint8_t v) noexcept { return static_cast<std::uint8_t>((v & 0x1FU) << 4U); }  // expect: reloco-narrowing-flow
// A value proven to be a byte goes into a char as UTF-8 does; one that is not a byte still does not.
char continuation_byte(std::uint32_t u) noexcept { return static_cast<char>(0x80U | (u & 0x3FU)); }
char bad_unmasked_char(std::uint32_t u) noexcept { return static_cast<char>(0xC0U | (u >> 6)); }  // expect: reloco-narrowing-flow
