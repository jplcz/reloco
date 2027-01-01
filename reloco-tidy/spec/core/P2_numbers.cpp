// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule P2: a number keeps its value. C++ converts between number types without a word, and an unsigned difference
// below 0 is a very large number. Lengths that were checked and then changed are behind many overflows.
//
//  * A value that is cut to a smaller type: the range that the code shows does not fit. With it the position of
//    `find`, the result of `memcmp`, and a character read as an int.
//  * A result that is widened, but was worked out in the smaller type: `1 << n` in 32 bits, a division of integers
//    that becomes a double.
//  * A number asked for being true: `if (s.find(x))`, `bool same = a.compare(b)`, an error code of -1.
//  * A check that passes when it should not: `len > limit - used` with a `used` that nobody has compared, and
//    `v.size() - 1` where v may be empty. Loops up to `i <= v.size()`, and down while `i - 1 > last`.
//  * A question with one answer: an unsigned `i >= 0`, `a - b > 0`; and one asked too late: `v[i] && i < v.size()`.
//  * A loop that ends only at `at == size` while `at` moves by more than one: a step over the end goes on behind it.
//  * A product of two signed numbers of 64 bits that may be anything, as those of a file may.
//  * A sum or difference of two signed numbers that may be anything, converted to an unsigned type of the same size: it
//    is meant to wrap around, but signed numbers do not.
//  * A plain char that is put together with other numbers: from 0x80 on it is negative on most processors.
//
// Rust:      no implicit conversions (`as`, `try_from`), `Option<usize>` from find, overflow checks, `for x in v`.
// Prevents:  CWE-190, CWE-191, CWE-193, CWE-197 and the overflows that follow.
// Derived:   from the ranges that the types, conditions, masks and constants around the expression show.
// Optional:  `reloco-surprise.Strict: true` reports every unsigned difference in a comparison that may wrap, every
//            shift widened afterwards, and every sum or difference of two signed numbers that may be anything. Mostly
//            these are right, as a class or a loop keeps `at <= size`, and the numbers are small.
// checks: reloco-surprise
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace p2 {
void use(std::uint64_t);
void lots(int);

// case: bad cut_to_a_smaller_type
void bad_cut_to_a_smaller_type(std::size_t n, std::uint8_t length) {
  lots(n);                        // expect: reloco-surprise
  std::uint8_t body = length - 8; // expect: reloco-surprise
  use(body);
}
// case: good shown_to_fit
void good_shown_to_fit(std::size_t n, std::uint8_t length) {
  if (n < 1000)
    lots(n);
  if (length < 8)
    return;
  std::uint8_t body = length - 8;
  std::uint8_t low = n & 0xFF;
  use(body + low);
  lots(static_cast<int>(n));
}

// case: bad comparison_cut_to_a_char
bool bad_comparison_cut_to_a_char(const char *a, const char *b) {
  const char r = std::memcmp(a, b, 20); // expect: reloco-surprise
  return r == 0;
}
// case: bad comparison_kept_as_a_bool
bool bad_comparison_kept_as_a_bool(const std::string &a, const std::string &b) {
  const bool same = a.compare(b); // expect: reloco-surprise
  return same;
}
// case: good comparison_with_zero
bool good_comparison_with_zero(const std::string &a, const std::string &b, const char *c, const char *d) {
  return a.compare(b) == 0 && std::memcmp(c, d, 20) == 0;
}

// case: bad error_as_true
int check(int key);
bool bad_error_as_true(int key) { return check(key); } // expect: reloco-surprise
// case: good question_with_any_number
int is_known(int key);
bool good_question_with_any_number(int key) { return is_known(key); }

// case: bad position_as_a_question
bool bad_position_as_a_question(const std::string &s) {
  int at = s.find('x'); // expect: reloco-surprise
  use(at == 3);
  if (s.find('x')) // expect: reloco-surprise
    return true;
  return false;
}
// case: good position_compared
bool good_position_compared(const std::string &s) { return s.find('x') != std::string::npos; }

// case: bad end_of_input_as_a_character
void bad_end_of_input_as_a_character() {
  char c = getchar(); // expect: reloco-surprise
  use(c == 'x');
}

// case: bad widened_after_the_shift
void bad_widened_after_the_shift(int n) { use(1U << n); } // expect: reloco-surprise
// case: good widened_before_the_shift
void good_widened_before_the_shift(int n) {
  use(std::uint64_t{1} << n);
  use(1U << (n & 7));
}

// case: bad whole_division
double bad_whole_division(int a, int b) { return a / b; } // expect: reloco-surprise
// case: good division
double good_division(int a, int b) { return static_cast<double>(a) / b; }

// case: bad limit_less_something_unchecked
bool bad_limit_less_something_unchecked(std::size_t len, std::size_t used) {
  return len > 4096 - 2 - used; // expect: reloco-surprise
}
// case: bad size_less_one
int bad_size_less_one(const std::vector<int> &v) {
  int pairs = 0;
  for (std::size_t i = 0; i < v.size() - 1; ++i) // expect: reloco-surprise
    ++pairs;
  return pairs;
}
// case: good differences
bool good_differences(std::size_t len, std::size_t used, const std::vector<int> &v) {
  if (used > 4094 || len > 4096 - 2 - used)
    return false;
  if (v.empty())
    return false;
  return len < v.size() - 1;
}

// case: bad loop_past_the_end
int bad_loop_past_the_end(const std::vector<int> &v) {
  int sum = 0;
  for (std::size_t i = 0; i <= v.size(); ++i) // expect: reloco-surprise
    sum += v[i];
  return sum;
}
// case: good loop_with_a_step_at_the_end
int good_loop_with_a_step_at_the_end(const std::string &s) {
  int words = 0;
  for (std::size_t i = 0; i <= s.size(); ++i)
    if (i == s.size() || s[i] == ' ')
      ++words;
  return words;
}

// Taken from CVEs: a loop that never ends, a check that always passes.
// case: bad counts_down_for_ever
int bad_counts_down_for_ever(const std::vector<int> &v) {
  int sum = 0;
  for (unsigned i = 9; i >= 0; --i) // expect: reloco-surprise
    sum += v.at(i);
  return sum;
}
// case: good counts_down
int good_counts_down(const std::vector<int> &v) {
  int sum = 0;
  for (std::size_t i = v.size(); i > 0; --i)
    sum += v[i - 1];
  return sum;
}

// case: bad counts_down_past_zero
int bad_counts_down_past_zero(const std::vector<int> &v, unsigned levels, unsigned last) {
  int sum = 0;
  for (unsigned i = levels; i - 1 > last; --i) // expect: reloco-surprise
    sum += v.at(i - 1);
  return sum;
}
// case: good counts_down_to_the_last
int good_counts_down_to_the_last(const std::vector<int> &v, unsigned levels, unsigned last) {
  int sum = 0;
  for (unsigned i = levels; i > last && i - 1 > last; --i)
    sum += v.at(i - 1);
  return sum;
}

// case: bad product_of_anything
bool bad_product_of_anything(std::int64_t factor, std::int64_t alignment) {
  const std::int64_t offset = factor * alignment; // expect: reloco-surprise
  return offset > 8;
}
template <typename Abi> struct table {
  struct entry {
    std::int64_t alignment{1};
  };
  // case: bad product_in_a_template
  static bool bad_product_in_a_template(const entry &e, std::int64_t factor) {
    return factor * e.alignment > 8; // expect: reloco-surprise
  }
  // case: good product_of_the_parameter
  static Abi good_product_of_the_parameter(Abi a, Abi b) { return a * b; }
};
bool in_a_template(std::int64_t n) {
  return table<std::int64_t>::bad_product_in_a_template({n}, n) &&
         table<std::int64_t>::good_product_of_the_parameter(n, n) != 0;
}
// case: good product_in_range
std::int64_t good_product_in_range(std::int64_t factor, std::int64_t alignment, std::int64_t n) {
  if (factor < -1000 || factor > 1000 || alignment < -16 || alignment > 16)
    return n * 8;
  return factor * alignment;
}

// case: bad difference_above_zero
bool bad_difference_above_zero(std::size_t room, std::size_t used) {
  return room - used > 0; // expect: reloco-surprise
}
// case: good compared_with_each_other
bool good_compared_with_each_other(std::size_t room, std::size_t used) { return room > used; }

// case: bad index_checked_late
std::size_t bad_index_checked_late(const std::vector<int> &v) {
  std::size_t i = 0;
  while (v[i] != 0 && i < v.size()) // expect: reloco-surprise
    ++i;
  return i;
}
// case: good index_checked_first
std::size_t good_index_checked_first(const std::vector<int> &v) {
  std::size_t i = 0;
  while (i < v.size() && v[i] != 0)
    ++i;
  return i;
}

// CVE-2003-0161: bytes of 0x80 to 0xFF are negative.
// case: bad character_with_a_sign
std::uint32_t bad_character_with_a_sign(const std::string &s) {
  return static_cast<std::uint32_t>(s[0]) << 8 | 1U; // expect: reloco-surprise
}
// case: good character_as_a_byte
std::uint32_t good_character_as_a_byte(const std::string &s) {
  return static_cast<std::uint32_t>(static_cast<unsigned char>(s[0])) << 8 | 1U;
}
// case: good character_as_a_digit
unsigned good_character_as_a_digit(char c) { return c >= '0' && c <= '9' ? static_cast<unsigned>(c - '0') : 0U; }

// A field of a report, whose limits the device chooses too.
struct limits {
  std::int32_t least;
  std::int32_t most;
};
std::int32_t any_number();

// case: bad signed_difference_meant_to_wrap
std::uint32_t bad_signed_difference_meant_to_wrap(std::int32_t v, const limits &f) {
  return static_cast<std::uint32_t>(v - f.least) + 1U; // expect: reloco-surprise
}
// case: bad signed_difference_of_an_optional
std::uint32_t bad_signed_difference_of_an_optional(const std::optional<std::int32_t> &v, const limits &f) {
  return v ? static_cast<std::uint32_t>(*v - f.least) : 0U; // expect: reloco-surprise
}
// case: bad signed_difference_of_an_optional_in_a_template
template <unsigned Fields> struct bad_decoder {
  struct field {
    std::int32_t least;
  };
  static std::uint32_t from_least(const std::optional<std::int32_t> &v, const field &f) {
    return v ? static_cast<std::uint32_t>(*v - f.least) : 0U; // expect: reloco-surprise
  }
};
std::uint32_t bad_signed_difference_of_an_optional_in_a_template(const bad_decoder<4>::field &f) {
  return bad_decoder<4>::from_least(any_number(), f);
}
// case: bad product_of_an_optional
std::int64_t bad_product_of_an_optional(const std::optional<std::int64_t> &v, std::int64_t scale) {
  return v ? *v * scale : 0; // expect: reloco-surprise
}
// case: good number_of_a_template
template <typename Number> std::uint64_t good_of_any_number(Number a, Number b) {
  return static_cast<std::uint64_t>(a - b);
}
template <typename Number> struct good_pair {
  Number a, b;
  std::uint64_t apart() const { return static_cast<std::uint64_t>(a - b); }
};
std::uint64_t good_number_of_a_template(std::int64_t a, std::int64_t b) {
  return good_of_any_number(a, b) + good_pair<std::int64_t>{a, b}.apart();
}
// case: bad signed_sum_meant_to_wrap
std::uint64_t bad_signed_sum_meant_to_wrap(std::int64_t at, std::int64_t by) {
  const std::uint64_t sum = at + by; // expect: reloco-surprise
  return sum;
}
// case: bad difference_that_is_not_negative
std::uint32_t bad_difference_that_is_not_negative(const limits &f) {
  return f.most >= f.least ? static_cast<std::uint32_t>(f.most - f.least) : 0U; // expect: reloco-surprise
}
// case: bad signed_difference_in_an_instantiation
template <typename Limits> struct bad_of_a_template {
  static std::uint32_t from_least(std::int32_t v, const Limits &f) {
    return static_cast<std::uint32_t>(v - f.least); // expect: reloco-surprise
  }
};
std::uint32_t bad_signed_difference_in_an_instantiation(const limits &f) {
  return bad_of_a_template<limits>::from_least(any_number(), f);
}
// case: good converted_before_the_difference
std::uint32_t good_converted_before_the_difference(std::int32_t v, const limits &f) {
  return static_cast<std::uint32_t>(v) - static_cast<std::uint32_t>(f.least);
}
// case: good difference_in_a_wider_type
std::uint32_t good_difference_in_a_wider_type(std::int32_t v, const limits &f) {
  const std::int64_t d = std::int64_t{v} - f.least;
  return d >= 0 && d <= 255 ? static_cast<std::uint32_t>(d) : 0U;
}
// case: good difference_of_what_is_known
std::uint32_t good_difference_of_what_is_known(std::int32_t v, std::uint8_t least) {
  return v >= least ? static_cast<std::uint32_t>(v - least) : 0U;
}
// case: good sum_that_was_asked_for
std::uint32_t good_sum_that_was_asked_for(std::int32_t a, std::int32_t b) {
  return b >= 0 && a <= INT32_MAX - b ? static_cast<std::uint32_t>(a + b) : 0U;
}
// case: good only_strict_reports_this_sum
std::int32_t good_only_strict_reports_this_sum(const limits &f) { return f.most - f.least; }

// case: bad end_stepped_over
std::size_t bad_end_stepped_over(const std::vector<unsigned char> &v) {
  std::size_t records = 0;
  for (std::size_t at = 0; at != v.size(); at += 1U + v[at]) // expect: reloco-surprise
    ++records;
  return records;
}
// case: bad end_stepped_over_inside
std::size_t bad_end_stepped_over_inside(const std::vector<unsigned char> &v) {
  std::size_t at = 0;
  for (;;) {
    if (at == v.size()) // expect: reloco-surprise
      return at;
    at += 1U + v[at];
  }
}
// case: good end_reached_or_passed
std::size_t good_end_reached_or_passed(const std::vector<unsigned char> &v) {
  std::size_t records = 0;
  for (std::size_t at = 0; at < v.size(); at += 1U + v[at])
    ++records;
  return records;
}
// case: good steps_of_one_and_down_to_zero
std::size_t good_steps_of_one_and_down_to_zero(const std::vector<unsigned char> &v, std::size_t left) {
  std::size_t at = 0;
  for (; at != v.size(); ++at)
    use(v[at]);
  while (left != 0)
    left -= left < 8 ? left : 8;
  return left;
}
} // namespace p2
