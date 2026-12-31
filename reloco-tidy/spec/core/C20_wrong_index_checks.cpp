// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C20: a check of an index has to be right. Safe code needs no rule for that: `array` and `span` check every
// index when the program runs. In unsafe code nothing does. An index without any check is what the reason given there
// vouches for, but one whose own check is wrong is a mistake: a signed index compared with its upper limit and never
// with 0, or a limit past the end of the array. And everywhere, a product or a sum that is computed in 32 bits and
// then widened may have wrapped before: a check that uses it checks the wrong number, and a loop that adds it may never
// end. So does a check of a value that is then read again from memory that others write, a size of an allocation that
// has wrapped, and a cast to a type that the limit just checked does not fit. A constant
// index, or a part of constant size, that a range of constant size does not have is wrong in safe code, too: the
// program stops each time it comes there. The same goes for an index whose own limit is too large (`i <= 8 ? a[i] :
// 0`).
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

// The next entry of a list by its own length: 0xFFFFFFFC and 4 are 0, and the walk never ends.
// case: bad widened_step
std::uint64_t widened_step(std::uint64_t at, std::uint32_t length) {
  at += 4 + length; // expect: reloco-index
  return at;
}
// The same in a template that nothing here uses.
// case: bad widened_in_a_template
template <typename T> struct walker {
  static std::uint64_t next(std::uint64_t at, std::uint32_t length) {
    return at + (4 + length); // expect: reloco-index
  }
};
// case: good widened_sum_first
std::uint64_t widened_sum_first(std::uint64_t at, std::uint32_t length) { return at + (std::uint64_t{4} + length); }
// case: good widened_small
std::uint64_t widened_small(std::uint8_t length) { return 4U + length; }

// Rounded up to a multiple: near the greatest number the result is 0, and the block that is allocated is empty.
// case: bad rounded_up
std::size_t rounded_up(std::size_t n, std::size_t alignment) {
  return (n + alignment - 1) & ~(alignment - 1); // expect: reloco-index
}
// case: bad rounded_up_by_division
std::size_t rounded_up_by_division(std::size_t n) {
  return (n + 15) / 16 * 16; // expect: reloco-index
}
// case: good rounded_up_checked
std::size_t rounded_up_checked(std::size_t n) { return n > 4096 ? 0 : (n + 15) & ~std::size_t{15}; }
// case: good rounded_down
std::size_t rounded_down(std::size_t n, std::size_t alignment) { return n & ~(alignment - 1); }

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

extern "C" void *malloc(std::size_t) noexcept;
extern "C" void *memcpy(void *, const void *, std::size_t) noexcept;
struct item {
  int a[4];
};
// case: bad allocation_that_may_wrap
void *allocation_that_may_wrap(std::size_t n) {
  UNSAFE("the caller frees it") { return malloc(n * sizeof(item)); } // expect: reloco-index
}
// case: good allocation_that_fits
void *allocation_that_fits(std::size_t n, std::uint32_t small) {
  UNSAFE("the caller frees it") {
    if (n > SIZE_MAX / sizeof(item))
      return malloc(small * sizeof(item));
    return malloc(n * sizeof(item));
  }
}

struct mailbox {
  volatile std::uint32_t length;
  char data[64];
};
// case: bad read_twice
void read_twice(mailbox *m, char *to) {
  UNSAFE("both have 64 bytes") {
    if (m->length <= 64)
      memcpy(to, m->data, m->length); // expect: reloco-index
  }
}
// case: good read_once
void read_once(mailbox *m, char *to) {
  UNSAFE("both have 64 bytes") {
    const std::uint32_t length = m->length;
    if (length <= 64)
      memcpy(to, m->data, length);
  }
}

// case: bad cast_after_a_wider_limit
std::uint8_t cast_after_a_wider_limit(std::size_t n) {
  if (n > 1024)
    return 0;
  return static_cast<std::uint8_t>(n); // expect: reloco-index
}
// case: good cast_after_a_limit
std::uint8_t cast_after_a_limit(std::size_t n) {
  const auto low = static_cast<std::uint8_t>(n); // all that is wanted
  return n > 255 ? low : static_cast<std::uint8_t>(n);
}
// case: good taken_apart
void taken_apart(std::size_t n, std::uint8_t (&to)[2]) {
  if (n > 0xFFFF)
    return;
  to[0] = static_cast<std::uint8_t>(n >> 8);
  to[1] = static_cast<std::uint8_t>(n);
}

// case: bad sum_in_a_check
bool sum_in_a_check(std::size_t at, std::size_t n, std::size_t size) {
  return at + n <= size; // expect: reloco-index
}
// case: good sum_that_fits
struct bytes {
  std::size_t size_;
  std::size_t size() const noexcept { return size_; }
};
bool sum_that_fits(const bytes &a, const bytes &b, std::size_t n, std::uint8_t few) {
  if (n > a.size() - few)
    return false;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (i + 1 < a.size() && few + n < 9)
      return true;
  return a.size() + b.size() < 100;
}
// case: good sum_of_what_functions_return
struct text {
  static constexpr std::size_t npos = static_cast<std::size_t>(-1);
  std::size_t size_;
  std::size_t find(char c) const noexcept { return c == '=' && size_ != 0 ? size_ - 1 : npos; }
  text substr(std::size_t at) const noexcept { return {at < size_ ? size_ - at : 0}; }
};
std::size_t pixel_size(int format) noexcept {
  switch (format) {
  case 0:
    return 1;
  default:
    return format > 7 ? 4 : 3;
  }
}
text sum_of_what_functions_return(const text &t, int format) {
  const std::size_t at = t.find('=');
  return at == text::npos ? t.substr(pixel_size(format) + 1) : t.substr(at + 1);
}
// case: bad sum_with_npos
text sum_with_npos(const text &t) {
  const std::size_t at = t.find('=');
  return t.substr(at + 1); // expect: reloco-index
}
// case: good checked_for_wrapping_by_hand
bool checked_for_wrapping_by_hand(std::uint64_t at, std::uint64_t size, std::uint64_t limit) {
  if (at + size < at)
    return false;
  return at + size <= limit;
}
// case: good as_many_as_there_is_room_for
std::size_t as_many_as_there_is_room_for(std::size_t wanted, std::size_t room, std::size_t block, std::size_t at) {
  if (block == 0 || at > room)
    return 0;
  const std::size_t most = room / block;
  const std::size_t n = wanted < most ? wanted : most;
  const std::size_t left = room - at;
  const std::size_t k = left < wanted ? left : wanted;
  return n * block <= room && at + k <= room ? n : 0;
}
// case: bad as_many_of_another_size
std::size_t as_many_of_another_size(std::size_t wanted, std::size_t room, std::size_t block, std::size_t other) {
  const std::size_t most = room / (block | 1);
  const std::size_t n = wanted < most ? wanted : most;
  return n * other <= room ? n : 0; // expect: reloco-index
}
// case: bad sum_that_has_a_name
bool sum_that_has_a_name(std::uint32_t offset, std::uint32_t i, std::uint32_t bits, std::size_t room) {
  const std::uint32_t at = offset + i * bits; // expect: reloco-index
  return at <= room;
}
// case: good named_sum_checked_by_hand
bool named_sum_checked_by_hand(std::size_t at, std::size_t n, std::size_t room) {
  const std::size_t end = at + n;
  if (end < at)
    return false;
  return end <= room;
}
// case: good each_side_has_its_condition
std::size_t as_size(int v) { return v > 0 ? static_cast<std::size_t>(v) : std::size_t{0}; }
bool each_side_has_its_condition(int width, int height, std::size_t room) {
  return as_size(width) * as_size(height) <= room;
}

// ---- constants that do not fit a constant size

template <typename T> struct span {
  constexpr span(T *data, std::size_t size) noexcept : data_(data), size_(size) {}
  template <std::size_t N> constexpr span(T (&data)[N]) noexcept : data_(data), size_(N) {}
  constexpr std::size_t size() const noexcept { return size_; }
  T &operator[](std::size_t i) const noexcept {
    ASSERT(i < size_);
    UNSAFE("checked") { return data_[i]; }
  }
  span first(std::size_t n) const noexcept { return subspan(0, n); }
  span last(std::size_t n) const noexcept {
    ASSERT(n <= size_);
    return subspan(size_ - n, n);
  }
  span subspan(std::size_t offset, std::size_t n = static_cast<std::size_t>(-1)) const noexcept {
    ASSERT(offset <= size_);
    const std::size_t rest = size_ - offset;
    ASSERT(n == static_cast<std::size_t>(-1) || n <= rest);
    UNSAFE("checked") { return span(data_ + offset, n < rest ? n : rest); }
  }

private:
  T *data_;
  std::size_t size_;
};
int numbers[8] = {};

// case: bad part_too_long
void bad_part_too_long() {
  sink = static_cast<int>(span<int>(numbers).subspan(4, 5).size()); // expect: reloco-index
}
// case: bad part_from_behind_the_end
void bad_part_from_behind_the_end() {
  sink = static_cast<int>(span<int>(numbers).subspan(9).size()); // expect: reloco-index
}
// case: bad too_many_first
void bad_too_many_first() {
  const span<int> all(numbers);
  sink = static_cast<int>(all.first(9).size()); // expect: reloco-index
}
// case: bad too_many_last_of_a_part
void bad_too_many_last_of_a_part() {
  sink = static_cast<int>(span<int>(numbers).first(4).last(5).size()); // expect: reloco-index
}
// case: bad constant_index
void bad_constant_index() {
  const span<int> all(numbers);
  sink = all[8]; // expect: reloco-index
}
// case: bad count_too_large_wherever_it_begins
std::size_t count_too_large_wherever_it_begins(std::size_t at) {
  return span<int>(numbers).subspan(at, 9).size(); // expect: reloco-index
}
// case: good parts_that_fit run
template <std::size_t N> std::size_t second_half(int (&a)[N]) {
  const span<int> all(a);
  if (N > 8) {
    return all.subspan(8, 1).size();
  }
  return all.subspan(N / 2, N - N / 2).size();
}
void good_parts_that_fit() {
  const span<int> all(numbers);
  sink = all[7] + static_cast<int>(all.first(8).size() + all.last(0).size() + all.subspan(8).size());
  sink = static_cast<int>(all.subspan(4, static_cast<std::size_t>(-1)).size() + second_half(numbers));
}
// case: good size_only_known_when_it_runs
std::size_t size_only_known_when_it_runs(span<int> some, bool more) {
  span<int> any(numbers);
  if (more) {
    any = some;
  }
  return some.subspan(100, 5).size() + any.first(9).size();
}
