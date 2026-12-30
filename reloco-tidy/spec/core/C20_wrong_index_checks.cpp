// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C20: a check of an index has to be right. Safe code needs no rule for that: `array` and `span` check every
// index when the program runs. In unsafe code nothing does. An index without any check is what the reason given there
// vouches for, but one whose own check is wrong is a mistake: a signed index compared with its upper limit and never
// with 0, or a limit past the end of the array. And everywhere, a product that is computed in 32 bits and then widened
// may have wrapped before: a check that uses it checks the wrong number.
//
// Rust:      an index is a `usize`, and `u32` does not become one without `as`; clippy's `indexing_slicing`,
//            rustc's `unconditional_panic` for a constant index, overflow checks of debug builds.
// Prevents:  reads and writes in front of an array or behind it, and sizes and offsets that have wrapped.
// Derived:   the values that an index can have, from its type, constants, masks, remainders and shifts, and from the
//            conditions that hold where it is used and that nothing has changed since: an enclosing if, loop, ?: or &&,
//            an earlier `if (...) return;`, an assertion.
// Declared:  nothing. A product that cannot wrap for a reason the code does not show is widened first
//            (`std::size_t{a} * b`), which costs nothing.
// checks: reloco-index
#include <cstddef>
#include <cstdint>

#define UNSAFE(reason) [[clang::annotate("reloco_unsafe", reason)]]
#define ASSERT(c)                                                                                                      \
  do {                                                                                                                 \
    if (!(c))                                                                                                          \
      __builtin_trap();                                                                                                \
  } while (0)

int table[8] = {1, 2, 3, 4, 5, 6, 7, 8};
volatile int sink;
volatile int from_outside = -3;

template <typename T, std::size_t N> struct array {
  T data_[N];
  UNSAFE("the caller checked i") const T &unchecked_at(std::size_t i) const noexcept {
    UNSAFE("as above") { return data_[i]; }
  }
};
struct header {
  std::uint8_t kind;
  std::uint16_t count;
  std::uint32_t width;
  std::uint32_t height;
};

// ---- a signed index that is only checked from above

// case: bad half_checked run
int half_checked(int i) {
  UNSAFE("i is checked") {
    return i < 8 ? table[i] : 0; // expect: reloco-index
  }
}
void bad_half_checked() { sink = half_checked(from_outside); }

// case: bad half_checked_early_return run
int half_checked_early_return(int i) {
  if (i >= 8) {
    return 0;
  }
  UNSAFE("i is checked") {
    return table[i]; // expect: reloco-index
  }
}
void bad_half_checked_early_return() { sink = half_checked_early_return(from_outside); }

// case: bad half_checked_assertion run
int half_checked_assertion(const int *p, int i, int n) {
  ASSERT(i < n);
  UNSAFE("i is checked") {
    return p[i]; // expect: reloco-index
  }
}
void bad_half_checked_assertion() { sink = half_checked_assertion(new int[8]{}, from_outside, 8); }

// case: bad half_checked_cast
int half_checked_cast(const array<int, 8> &a, int i) {
  UNSAFE("i is checked") {
    return i < 8 ? a.unchecked_at(static_cast<std::size_t>(i)) : 0; // expect: reloco-index
  }
}

// case: good both_checked run
int both_checked(int i) {
  UNSAFE("i is checked") { return i >= 0 && i < 8 ? table[i] : 0; }
}
void good_both_checked() { sink = both_checked(from_outside); }

// case: good both_checked_apart run
int both_checked_apart(int i) {
  if (i < 0) {
    return 0;
  }
  if (i >= 8) {
    return 0;
  }
  UNSAFE("i is checked") { return table[i]; }
}
void good_both_checked_apart() { sink = both_checked_apart(from_outside); }

// case: good checked_as_unsigned run
int checked_as_unsigned(int i) {
  UNSAFE("a negative i is a huge unsigned number") { return static_cast<unsigned>(i) < 8 ? table[i] : 0; }
}
int checked_against_size(int i, std::size_t n) {
  UNSAFE("a negative i is a huge unsigned number") { return static_cast<std::size_t>(i) < n ? table[i] : 0; }
}
void good_checked_as_unsigned() { sink = checked_as_unsigned(from_outside) + checked_against_size(from_outside, 8); }

// case: good never_negative run
int never_negative(std::uint8_t b) {
  const int i = b;
  UNSAFE("i is a byte below 8") { return i < 8 ? table[i] : 0; }
}
int counts_up(int n) {
  int s = 0;
  for (int i = 0; i < n; ++i) {
    UNSAFE("n is at most 8") { s += table[i]; }
  }
  return s;
}
void good_never_negative() { sink = never_negative(200) + counts_up(8); }

// An index without any check: the reason says why it is right.
// case: good unchecked run
int unchecked(int i) {
  UNSAFE("the caller passes an index of the table") { return table[i]; }
}
int unchecked_unsigned(unsigned i) {
  UNSAFE("the caller passes an index of the table") { return table[i]; }
}
void good_unchecked() { sink = unchecked(3) + unchecked_unsigned(4); }

// ---- a limit past the end

// case: bad wide_mask run
int wide_mask(unsigned i) {
  UNSAFE("the mask keeps i inside") {
    return table[i & 15U]; // expect: reloco-index
  }
}
void bad_wide_mask() { sink = wide_mask(12); }

// case: bad one_too_many run
int one_too_many() {
  int s = 0;
  for (int i = 0; i <= 8; ++i) {
    UNSAFE("i is checked") {
      s += table[i]; // expect: reloco-index
    }
  }
  return s;
}
void bad_one_too_many() { sink = one_too_many(); }

// case: bad wide_shift run
int wide_shift(std::uint8_t b) {
  UNSAFE("b is below 8") {
    return b >> 4U == 0 ? table[b] : 0; // expect: reloco-index
  }
}
void bad_wide_shift() { sink = wide_shift(11); }

// case: bad wide_limit_of_array
int wide_limit_of_array(const array<int, 8> &a, std::size_t i) {
  if (i > 8) {
    return 0;
  }
  UNSAFE("i is checked") {
    return a.unchecked_at(i); // expect: reloco-index
  }
}

// case: bad wide_limit_of_instantiation
template <std::size_t N> int wide_limit_of_instantiation(const array<int, N> &a, std::size_t i) {
  UNSAFE("the remainder keeps i inside") {
    return a.unchecked_at(i % 16); // expect: reloco-index
  }
}
int instantiates(const array<int, 8> &a, const array<int, 16> &b, std::size_t i) {
  return wide_limit_of_instantiation(a, i) + wide_limit_of_instantiation(b, i);
}

// case: bad starts_at_the_end run
int starts_at_the_end() {
  int s = 0;
  for (int i = 8; i >= 0; --i) {
    UNSAFE("i is checked") {
      s += table[i]; // expect: reloco-index
    }
  }
  return s;
}
void bad_starts_at_the_end() { sink = starts_at_the_end(); }

// case: good right_limits run
int right_limits(unsigned i, std::uint8_t b) {
  int s = 0;
  UNSAFE("every index is below 8") {
    s += table[i & 7U] + table[i % 8U] + table[b >> 5U] + table[i < 8 ? i : 0];
    s += (b >> 3U == 0 ? table[b] : 0) + (b / 8 >= 1 ? 0 : table[b]);
    for (unsigned x = 0; x < 2; ++x) {
      for (unsigned y = 0; y < 4; ++y) {
        s += table[x * 4 + y];
      }
    }
    for (int n = 7; n >= 0; --n) {
      s += table[n];
    }
    for (int n = 0; n <= 8; ++n) {
      if (n == 8) {
        break;
      }
      s += table[n];
    }
  }
  return s;
}
void good_right_limits() { sink = right_limits(1234, 255); }

// The check was about another value: nothing is known of this one.
// case: good changed_since run
int changed_since(unsigned i) {
  if (i > 12) {
    return 0;
  }
  i /= 2;
  UNSAFE("half of at most 12") { return table[i]; }
}
void good_changed_since() { sink = changed_since(12); }

// ---- a product that is widened too late

// case: bad widened_product
std::size_t widened_product(const header &h) {
  return h.width * h.height; // expect: reloco-index
}

// case: bad widened_index
int widened_index(const int *p, unsigned row, unsigned columns, std::size_t column) {
  UNSAFE("the caller passes a row and a column of p") {
    return p[row * columns + column]; // expect: reloco-index
  }
}

// case: bad widened_check
bool widened_check(const header &h, std::size_t room) {
  return h.width * 4U <= room; // expect: reloco-index
}

// Two 16-bit numbers are multiplied as int.
// case: bad widened_shorts
std::size_t widened_shorts(std::uint16_t a, std::uint16_t b) {
  return a * b; // expect: reloco-index
}

// case: bad checked_too_little
std::size_t checked_too_little(std::uint32_t w, std::uint32_t h) {
  if (w > 65536 || h > 65536) {
    return 0;
  }
  return w * h; // expect: reloco-index
}

// case: bad changed_after_check
std::size_t changed_after_check(std::uint32_t w, std::uint32_t more) {
  if (w > 100) {
    return 0;
  }
  w += more;
  return w * 100U; // expect: reloco-index
}

// case: good widened_first
std::size_t widened_first(const header &h) { return std::size_t{h.width} * h.height; }

// case: good written_out
std::size_t written_out(std::uint32_t a, std::uint32_t b) { return static_cast<std::size_t>(a * b); }

// case: good fits_by_type
std::size_t fits_by_type(const header &h) { return 2U * h.count + h.kind * 4U; }

// case: good fits_by_check
std::size_t fits_by_check(std::uint32_t w, std::uint32_t h) {
  if (w > 65535 || h > 65535) {
    return 0;
  }
  return w * h;
}
std::size_t fits_by_assertion(std::uint32_t w) {
  ASSERT(w <= 1000);
  return w * 4U;
}

// Modulo a power of two, a product that has wrapped is as good as the whole one.
// case: good only_low_bits
int only_low_bits(unsigned y, unsigned h, std::size_t i) {
  UNSAFE("below 8") { return table[(y / 8 * h + i / 8) % 8]; }
}

// case: good constants
template <unsigned N> std::size_t constants() { return 2U * N; }
std::size_t uses_constants() { return constants<21>() + sizeof(int) * 3; }

// case: good limits_of_instantiations
template <std::uint32_t N> std::size_t limits_of_instantiations(std::uint32_t n) {
  std::size_t s = 0;
  for (std::uint32_t i = 0; i < N; ++i) {
    s += i * 24U;
  }
  return n < 2 * N ? s + n * N : s;
}
template <typename T> std::size_t last_digits(T value) { return static_cast<unsigned>(value % 100) * 2; }
std::size_t uses_instantiations() {
  return limits_of_instantiations<16>(3) + last_digits(~static_cast<unsigned __int128>(0));
}
