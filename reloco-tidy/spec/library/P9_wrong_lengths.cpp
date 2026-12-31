// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P9: a length or a place that is right for every input but one, and nobody asked about that one.
//
//  * `memcpy(to, from + 12, len - 12)` of a message that is shorter than its header: the difference wraps, and is a
//    length near the greatest one. Also `count - 1` as an index, and the two sides the wrong way round. An upper limit
//    (`len > 1500`) is no answer to that. Only where nothing checks it at run time: a span stops the program there.
//  * `a[i]` after a loop that was to find i, and found nothing.
//  * `parts[d.part]` where `part` is -1 until somebody sets it.
//  * `1U << countr_zero(mask)` and `1U << (bit_width(mask) - 1)` of a mask without a bit.
//  * An error that went on as a length: -5 in a uint16_t is 65531, -1 in a uint8_t is 255, and `pos < 0` never sees it.
//
// Rust:      slices check at run time, and a difference that wraps is a panic in debug builds; `checked_sub`.
// Prevents:  CWE-125, CWE-129, CWE-191, CWE-195, CWE-787, CWE-1335. CVE-2026-160782, CVE-2026-88833, CVE-2026-7423
//            and CVE-2026-67298 (length less header), CVE-2026-63868 (the wrong way round), CVE-2025-38146 (count - 1),
//            CVE-2026-97423 (a member that is still -1), CVE-2026-98636 and CVE-2026-98135 (the lowest bit of 0),
//            CVE-2026-113781, CVE-2026-54616 and CVE-2026-93670 (errors as lengths and places).
// Derived:   from the ranges of both sides and the comparisons before. What is known only in another function has to be
//            said here, too: with a comparison or RELOCO_ASSERT.
// Declared:  nothing.
// checks: reloco-index,reloco-surprise
#include <reloco/array.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace p9 {

using bytes = const std::uint8_t *;
using room = std::uint8_t *;
struct attribute {
  std::uint8_t size = 0;
  std::uint8_t kind = 0;
};
struct decoder {
  int part = -1;
  int next = 0;
};

// case: bad header_not_there
void header_not_there(room to, bytes from, std::size_t len) {
  RELOCO_UNSAFE("spec") {
    std::memcpy(to, from + 12, len - 12); // expect: reloco-surprise
  }
}
// case: bad header_not_there_in_a_local
void header_not_there_in_a_local(room to, bytes from, std::size_t len) {
  RELOCO_UNSAFE("spec") {
    const std::size_t rest = len - 12; // expect: reloco-surprise
    std::memcpy(to, from + 12, rest);
  }
}
// case: bad header_not_there_in_16_bits
void header_not_there_in_16_bits(room to, bytes from, std::uint16_t len) {
  RELOCO_UNSAFE("spec") {
    const auto rest = static_cast<std::uint16_t>(len - 24); // expect: reloco-surprise
    std::memcpy(to, from, rest);
  }
}
// case: bad only_too_long_is_refused
void only_too_long_is_refused(room to, bytes from, std::size_t len) {
  RELOCO_UNSAFE("spec") {
    if (len > 1500)
      return;
    std::memcpy(to, from + 12, len - 12); // expect: reloco-surprise
  }
}
// case: bad wrong_way_round
void wrong_way_round(room to, bytes from, const attribute &a) {
  RELOCO_UNSAFE("spec") {
    const std::size_t n = sizeof(attribute) - a.size; // expect: reloco-surprise
    std::memcpy(to, from, n);
  }
}
// case: bad last_of_none
int last_of_none(const int *all, std::uint32_t count) {
  RELOCO_UNSAFE("spec") {
    return all[count - 1]; // expect: reloco-surprise
  }
}
// case: bad compared_after_it_wrapped
bool compared_after_it_wrapped(std::size_t len, std::size_t start, std::size_t want) {
  return len - 1 - start >= want; // expect: reloco-surprise
}
// case: good header_is_there
void header_is_there(room to, bytes from, std::size_t len) {
  RELOCO_UNSAFE("spec") {
    if (len < 12)
      return;
    std::memcpy(to, from + 12, len - 12);
  }
}
// case: good both_limits
void both_limits(room to, bytes from, std::size_t len) {
  RELOCO_UNSAFE("spec") {
    if (len > 1500 || len <= 12)
      return;
    std::memcpy(to, from + 12, len - 12);
  }
}
// case: good compared_with_each_other
void compared_with_each_other(room to, bytes from, std::size_t at, std::size_t end) {
  RELOCO_UNSAFE("spec") {
    if (at > end)
      return;
    std::memcpy(to, from + at, end - at);
  }
}
// case: good from_the_second_on
int from_the_second_on(const int (&all)[16]) {
  int sum = 0;
  RELOCO_UNSAFE("spec") {
    for (std::size_t i = 1; i < 16; ++i)
      sum += all[i] - all[i - 1];
  }
  return sum;
}
// case: good a_span_checks_it
int a_span_checks_it(reloco::span<const int> all) { return all[all.size() - 1]; }

// case: bad search_found_nothing
int search_found_nothing(const reloco::array<int, 8> &all, int x) {
  std::size_t i = 0;
  for (; i < 8; ++i)
    if (all[i] == x)
      break;
  return all[i]; // expect: reloco-surprise
}
// case: good search_is_asked
int search_is_asked(const reloco::array<int, 8> &all, int x) {
  std::size_t i = 0;
  for (; i < 8; ++i)
    if (all[i] == x)
      break;
  return i == 8 ? 0 : all[i];
}
// case: good search_starts_anew
int search_starts_anew(const reloco::array<int, 8> &all, int x) {
  std::size_t i = 0;
  for (; i < 8; ++i)
    if (all[i] == x)
      break;
  i = 0;
  return all[i];
}

// case: bad member_never_set
int member_never_set(reloco::span<const int> parts, const decoder &d) {
  return parts[static_cast<std::size_t>(d.part)]; // expect: reloco-surprise
}
// case: good member_is_asked
int member_is_asked(reloco::span<const int> parts, const decoder &d) {
  return d.part < 0 ? 0 : parts[static_cast<std::size_t>(d.part)];
}
// case: good member_starts_as_a_place
int member_starts_as_a_place(reloco::span<const int> parts, const decoder &d) {
  return parts[static_cast<std::size_t>(d.next)];
}

// case: bad lowest_bit_of_none
std::uint32_t lowest_bit_of_none(std::uint32_t mask) {
  return 1U << std::countr_zero(mask); // expect: reloco-surprise
}
// case: bad highest_bit_of_none
std::uint32_t highest_bit_of_none(std::uint32_t mask) {
  const auto at = std::bit_width(mask) - 1;
  return 1U << at; // expect: reloco-surprise
}
// case: good lowest_bit_of_some
std::uint32_t lowest_bit_of_some(std::uint32_t mask) { return mask == 0 ? 0 : 1U << std::countr_zero(mask); }
// case: good while_there_are_bits
std::uint32_t while_there_are_bits(std::uint32_t mask) {
  std::uint32_t all = 0;
  while (mask != 0) {
    all ^= 1U << std::countr_zero(mask);
    mask &= mask - 1;
  }
  return all;
}

int unpack(reloco::span<const std::uint8_t> in) {
  if (in.empty())
    return 0;
  return in[0] == 7 ? -1 : int{in[0]};
}
std::uint8_t free_place(std::uint32_t used) {
  for (unsigned i = 0; i < 32; ++i)
    if ((used >> i & 1U) == 0)
      return static_cast<std::uint8_t>(i);
  return static_cast<std::uint8_t>(-1);
}

// case: bad only_zero_is_refused
void only_zero_is_refused(room to, bytes from, reloco::span<const std::uint8_t> in) {
  RELOCO_UNSAFE("spec") {
    const int n = unpack(in);
    if (n == 0)
      return;
    std::memcpy(to, from, static_cast<std::size_t>(n)); // expect: reloco-surprise
  }
}
// case: bad error_in_16_bits
void error_in_16_bits(room to, bytes from, reloco::span<const std::uint8_t> in) {
  RELOCO_UNSAFE("spec") {
    const auto n = static_cast<std::uint16_t>(unpack(in));
    std::memcpy(to, from, n); // expect: reloco-surprise
  }
}
// case: bad never_below_zero
int never_below_zero(reloco::span<const int> all, std::uint32_t used) {
  const std::uint8_t at = free_place(used);
  if (static_cast<int>(at) < 0)
    return 0;
  return all[at]; // expect: reloco-surprise
}
// case: good errors_are_refused
void errors_are_refused(room to, bytes from, reloco::span<const std::uint8_t> in) {
  RELOCO_UNSAFE("spec") {
    const int n = unpack(in);
    if (n <= 0)
      return;
    std::memcpy(to, from, static_cast<std::size_t>(n));
  }
}
// case: good compared_with_the_same_number
int compared_with_the_same_number(reloco::span<const int> all, std::uint32_t used) {
  const std::uint8_t at = free_place(used);
  return at == 0xFF ? 0 : all[at];
}

} // namespace p9
