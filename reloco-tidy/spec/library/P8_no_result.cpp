// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P8: a number that stands for "there is none" is no number, and one that by its own limits is out of range is
// never right.
//
//  * A function that returns SIZE_MAX, npos or -1 beside places or counts: its result is no part of a sum, no index and
//    no length before it was compared. `v[first + find(x)]` is the element before the first one, and no check of an
//    index sees that. The same for a local that is npos until something is found, for what comes out of a result<T>,
//    and for a function that is given it and counts with it. No object is larger than half of the address space, so for
//    std::size_t each constant above that is none, SIZE_MAX - 1 or 1 << 63 as well, and for a signed type each below 0.
//    Of an unsigned type that is narrower than a pointer it is only the greatest value: a uint32_t may count to 3 GiB.
//  * A shift by up to all bits (`n <= 32`), an unsigned difference that is always below 0 (`if (n < 4) skip(n - 4)`), a
//    divisor that is always 0, and in safe code, too, an index whose own limit is past the end of an array.
//
// One more than "none" is 0, and `s.rfind('/') + 1` may well mean that. As an index it is still the wrong element. The
// greatest number in place of a sum that is too large is no "none", and -1 beside 1 is an order or a side.
//
// Rust:      `Option<usize>` from find and position; overflow checks; `checked_shl`.
// Prevents:  CWE-129, CWE-191, CWE-253, CWE-369, CWE-393, CWE-823, CWE-1335.
// Derived:   from what the bodies that are seen return, up to a few calls deep, and the conditions before the use.
//            Virtual functions and those without a body say nothing.
// Declared:  nothing. A function that returns `optional<std::size_t>` cannot be used wrongly.
// checks: reloco-index,reloco-surprise
#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace p8 {

using numbers = reloco::vector<int>;
struct room {
  std::size_t first = 0;
  std::size_t count = 0;
};
constexpr std::size_t outside = SIZE_MAX;
void use(std::size_t);

std::size_t place_of(std::size_t n) noexcept { return n < 4 ? n : outside; }
int number_of(const numbers &all, int x) noexcept {
  for (std::size_t i = 0; i < all.size(); ++i)
    if (all[i] == x)
      return static_cast<int>(i);
  return -1;
}
std::size_t handed_on(std::size_t n) noexcept { return place_of(n / 2); }
reloco::result<std::size_t> place_in(const room &r, std::size_t n) noexcept {
  if (r.count == 0)
    return reloco::unexpected(reloco::error::invalid_argument);
  if (n >= r.count)
    return outside;
  return n;
}
int get(const numbers &all, const room &r, std::size_t i) noexcept { return all[r.first + i]; }
int get_if_there(const numbers &all, const room &r, std::size_t i) noexcept {
  return i < r.count ? all[r.first + i] : 0;
}

// case: bad marker_added_up
int marker_added_up(const numbers &all, const room &r, std::size_t n) noexcept {
  return all[r.first + place_of(n)]; // expect: reloco-surprise
}
// case: bad marker_in_a_local
int marker_in_a_local(const numbers &all, const room &r, std::size_t n) noexcept {
  const std::size_t place = place_of(n);
  return all[r.first + place]; // expect: reloco-surprise
}
// case: bad marker_as_index
int marker_as_index(const numbers &all, std::size_t n) noexcept {
  return all[place_of(n)]; // expect: reloco-surprise
}
// case: bad marker_as_length
reloco::span<const int> marker_as_length(reloco::span<const int> all, std::size_t n) noexcept {
  return all.first(place_of(n)); // expect: reloco-surprise
}
// case: bad marker_handed_on
std::size_t marker_handed_on(std::size_t n) noexcept {
  return 8 * handed_on(n); // expect: reloco-surprise
}
// case: bad marker_below_zero
int marker_below_zero(const numbers &all, const int (&weights)[8], int x) noexcept {
  return weights[number_of(all, x)]; // expect: reloco-surprise
}
// case: bad marker_through_result
reloco::result<int> marker_through_result(const numbers &all, const room &r, std::size_t n) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::size_t place, place_in(r, n));
  return all[r.first + place]; // expect: reloco-surprise
}
// case: bad marker_given_to_a_function
reloco::result<int> marker_given_to_a_function(const numbers &all, const room &r, std::size_t n) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::size_t place, place_in(r, n));
  return get(all, r, place); // expect: reloco-surprise
}
// case: bad nothing_found
int nothing_found(const numbers &all) noexcept {
  std::size_t best = outside;
  for (std::size_t i = 0; i < all.size(); ++i)
    if (all[i] > 7)
      best = i;
  return all[best]; // expect: reloco-surprise
}
// case: bad position_that_is_npos
bool position_that_is_npos(const std::string &s) {
  return s[s.find(':') + 1] == ' '; // expect: reloco-surprise
}

// case: bad almost_the_greatest
constexpr std::size_t busy = SIZE_MAX - 1;
std::size_t slot_of(std::size_t n, bool locked) noexcept { return locked ? busy : n; }
std::size_t almost_the_greatest(std::size_t n, bool locked) noexcept {
  return slot_of(n, locked) + 1; // expect: reloco-surprise
}
// case: bad more_than_an_object_can_have
std::size_t bytes_of(std::size_t n) noexcept {
  if (n > 4096)
    return std::size_t{1} << (sizeof(std::size_t) * 8 - 1);
  return n;
}
std::size_t more_than_an_object_can_have(std::size_t n) noexcept {
  return 8 * bytes_of(n); // expect: reloco-surprise
}
// case: bad error_number_below_zero
int length_in(const numbers &all, std::size_t n) noexcept {
  if (n >= all.size())
    return -22;
  return all[n];
}
int error_number_below_zero(const numbers &all, std::size_t n) noexcept {
  return 4 + length_in(all, n); // expect: reloco-surprise
}

// case: good marker_compared_first
int marker_compared_first(const numbers &all, const room &r, std::size_t n) noexcept {
  const std::size_t place = place_of(n);
  if (place == outside)
    return 0;
  return all[r.first + place];
}
// case: good marker_bounded_from_above
int marker_bounded_from_above(const numbers &all, const room &r, std::size_t n) noexcept {
  const std::size_t place = place_of(n);
  return place < r.count ? all[r.first + place] : 0;
}
// case: good marker_only_compared
bool marker_only_compared(std::size_t n) noexcept { return place_of(n) != outside; }
// case: good marker_given_to_who_asks
int marker_given_to_who_asks(const numbers &all, const room &r, std::size_t n) noexcept {
  return get_if_there(all, r, place_of(n));
}
// case: good result_compared
reloco::result<int> result_compared(const numbers &all, const room &r, std::size_t n) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::size_t place, place_in(r, n));
  if (place == outside)
    return 0;
  return get(all, r, place);
}
// case: good something_found
int something_found(const numbers &all) noexcept {
  std::size_t best = outside;
  for (std::size_t i = 0; i < all.size(); ++i)
    if (best == outside || all[i] > all[best])
      best = i;
  return best == outside ? 0 : all[best];
}
// case: good set_before_the_use
int set_before_the_use(const numbers &all, std::size_t n) noexcept {
  std::size_t at = outside;
  at = n;
  return all[at];
}
// case: good behind_the_last_or_at_the_start
std::size_t behind_the_last_or_at_the_start(const std::string &path) { return path.rfind('/') + 1; }
// case: good up_to_the_first_or_all
std::string up_to_the_first_or_all(const std::string &line) { return line.substr(0, line.find('#')); }
// case: good one_or_the_other
std::size_t limit_of(bool any, std::size_t n) noexcept { return any ? SIZE_MAX : 16; }
bool one_or_the_other(bool any, std::size_t n) noexcept { return n < limit_of(any, n); }

// case: good large_number_of_a_smaller_type
static_assert(sizeof(std::size_t) > sizeof(std::uint32_t), "the rule reports it where 3 GiB are half of all there is");
std::uint32_t kept_for(std::uint32_t n) noexcept { return n == 0 ? 0xC0000000U : n; }
std::uint64_t large_number_of_a_smaller_type(std::uint32_t n) noexcept { return std::uint64_t{16} + kept_for(n); }
// case: good largest_size
std::size_t size_or_most(std::size_t n) noexcept { return n == 0 ? SIZE_MAX / 2 : n; }
std::size_t largest_size(std::size_t n) noexcept { return size_or_most(n) - 1; }
// case: good same_call_compared
int digit(char c) noexcept { return c >= '0' && c <= '9' ? c - '0' : -1; }
int same_call_compared(char a, char b) noexcept { return digit(a) < 0 || digit(b) < 0 ? 0 : digit(a) * 10 + digit(b); }
// case: good which_of_two
int order_of(int a, int b) noexcept {
  if (a == b)
    return 0;
  const int side = a < b ? -1 : 1;
  return a < 0 ? -side : side;
}
int which_of_two(int a, int b, int c) noexcept { return order_of(a, b) * order_of(b, c); }
// case: good which_side
int side_of(int area) noexcept { return area < 0 ? -1 : area > 0; }
bool which_side(int a, int b) noexcept { return side_of(a) * side_of(b) < 0; }
// case: good more_than_any_room
std::size_t both(std::size_t a, std::size_t b) noexcept { return a > SIZE_MAX - b ? SIZE_MAX : a + b; }
bool more_than_any_room(std::size_t a, std::size_t b, std::size_t room) noexcept {
  return both(a, b) != room && both(a, b) - 1 < room;
}

// ---- by its own limits out of range

// case: bad shift_by_all_bits
std::uint32_t shift_by_all_bits(std::uint32_t x, unsigned n) noexcept {
  return n <= 32 ? x << n : 0; // expect: reloco-surprise
}
// case: bad shift_with_a_wide_mask
std::uint32_t shift_with_a_wide_mask(std::uint32_t x, unsigned n) noexcept {
  return x >> (n & 63); // expect: reloco-surprise
}
// case: bad always_below_zero
void always_below_zero(std::size_t n) {
  if (n < 4)
    use(n - 4); // expect: reloco-surprise
}
// case: bad always_divided_by_zero
unsigned always_divided_by_zero(unsigned x, unsigned n) noexcept {
  return n == 0 ? x / n : x; // expect: reloco-surprise
}
// case: bad limit_past_the_end
int limit_past_the_end(const reloco::array<int, 8> &a, std::size_t i) noexcept {
  return i <= 8 ? a[i] : 0; // expect: reloco-index
}
// case: bad mask_past_the_end
int mask_past_the_end(const int (&a)[8], std::size_t i) noexcept {
  return a[i & 15]; // expect: reloco-index
}
// case: good within_the_limits
std::uint32_t within_the_limits(std::uint32_t x, unsigned n, const reloco::array<int, 8> &a) noexcept {
  if (n > 32)
    return 0;
  if (n == 32)
    return 1;
  return (x << n) + (std::uint64_t{x} << (n & 63) != 0 ? 1U : 0U) + static_cast<std::uint32_t>(a[n & 7]);
}
// case: good whole_steps
std::uint64_t whole_steps(const reloco::array<std::uint8_t, 4> &a, std::uint64_t x) noexcept {
  std::uint64_t sum = 0;
  for (unsigned shift = 0; shift < 70; shift += 7)
    sum += x >> shift;
  for (std::size_t i = 0; i < 4; i += 2)
    sum += static_cast<std::uint64_t>(a[i]) << 8U | a[i + 1];
  return sum;
}
// case: good as_many_as_it_has
int as_many_as_it_has(const reloco::array<int, 4> &a) noexcept {
  int sum = 0;
  for (std::size_t i = 1; i < 8; ++i)
    sum += i < a.size() ? a[i] : 0;
  return sum;
}
// case: good never_reached
template <std::size_t N> int next_of(const reloco::array<int, N> &a) noexcept {
  int sum = 0;
  for (std::size_t i = 0; i < N; ++i)
    sum += i + 1 < N ? a[i + 1] : 0;
  return sum;
}
int never_reached(const reloco::array<int, 1> &a) noexcept { return next_of(a); }
// case: good around_the_end
std::size_t around_the_end(std::size_t at, std::size_t size) noexcept { return at < 4 ? at - 4 + size : at - 4; }

} // namespace p8
