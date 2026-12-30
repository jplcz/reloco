// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P5: a condition can be true and false, an order puts one before the other, and a step has the other that it needs.
//
//  * One answer: `x != 1 || x != 2`, `x == 1 && x == 2`, `x == 1 || 2`, `if (flags | 4)`, `(flags & 3) == 4`,
//    `a == ~b` of two bytes, the same question twice in a chain, clamp with its limits the wrong way round.
//  * Undefined where it matters: `a + b < a` with signed numbers, `x >> (32 - n)` with an n of 0, -x and abs(x) of the
//    least number. `x % 2 == 1` with a negative x. A counter that is too small for its limit. `part / total * 100`.
//  * No order: `a.x < b.x || a.y < b.y`, and with &&. A sort by it may read outside of the range.
//  * Owners: an array in a unique_ptr<T>, shared_ptr<T>(this), two owners of one pointer, emplace_back(new T).
//  * Threads: a flag asked without the lock, the last reference dropped with relaxed, compare_exchange that is not
//    repeated, or that expects what it has just found, a mutex that is locked twice.
//  * Memory: `v[i]` after reserve, and memset of a secret that nobody reads again, which the compiler leaves out.
//
// Rust:      overflow checks, `Ord` by derive, `Box<[T]>`, `Arc`, `OnceLock`, `fetch_update`, `zeroize`; clippy's
//            `overly_complex_bool_expr`, `bad_bit_mask`, `ifs_same_cond`, `modulo_one`.
// Prevents:  CWE-14, CWE-190, CWE-369, CWE-415, CWE-570, CWE-571, CWE-609, CWE-667, CWE-758, CWE-762, CWE-835.
// Derived:   from the ranges of the numbers, equal expressions, and the statements before the one reported.
// Optional:  `reloco-surprise.Strict: true` also reports a divisor that may be 0, every shift by `width - n`, and
//            counters of 32 bits with a limit of 64.
// checks: reloco-surprise
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace p5 {
void use(int);

// case: bad one_answer
bool always(int x) {
  return x != 1 || x != 2; // expect: reloco-surprise
}
bool never(int x) {
  return x == 1 && x == 2; // expect: reloco-surprise
}
bool number_as_condition(int x) {
  return x == 1 || 2; // expect: reloco-surprise
}
bool bit_always_set(unsigned flags) {
  if (flags | 4U) // expect: reloco-surprise
    return true;
  return false;
}
bool masked_away(unsigned flags) {
  return (flags & 3U) == 4U; // expect: reloco-surprise
}
bool inverted_as_int(std::uint8_t sum, std::uint8_t other) {
  return sum == ~other; // expect: reloco-surprise
}
int asked_twice(int x) {
  if (x == 1)
    return 1;
  else if (x == 1) // expect: reloco-surprise
    return 2;
  return 3;
}
int limits_swapped(int x) {
  return std::clamp(x, 10, 0); // expect: reloco-surprise
}
// case: good two_answers
bool neither(int x) { return x != 1 && x != 2; }
bool either(int x) { return x == 1 || x == 2; }
bool bit_set(unsigned flags) { return (flags & 4U) == 4U; }
bool inverted(std::uint8_t sum, std::uint8_t other) { return sum == static_cast<std::uint8_t>(~other); }
int within(int x) { return std::clamp(x, 0, 10); }

// case: bad asked_after_the_overflow
bool asked_after_the_overflow(int a, int b) {
  return a + b < a; // expect: reloco-surprise
}
bool pointer_over_the_end(const char *p, std::size_t n) {
  return p + n < p; // expect: reloco-surprise
}
// case: good unsigned_wraps
bool unsigned_wraps(unsigned a, unsigned b) { return a + b < a; }
// case: bad all_bits
std::uint32_t turned(std::uint32_t x, unsigned n) {
  return (x << n) | (x >> (32 - n)); // expect: reloco-surprise
}
std::uint32_t mask_of(unsigned n) {
  return 0xFFFFFFFFU >> (32 - n); // expect: reloco-surprise
}
// case: good some_bits
std::uint32_t turned_by(std::uint32_t x, unsigned n) { return n == 0 ? x : (x << n) | (x >> (32 - n)); }
std::uint32_t upper(std::uint32_t x, unsigned n) { return n == 0 ? 0 : x >> (32 - n); }
// case: bad least_number
unsigned positive(int x) {
  return x < 0 ? static_cast<unsigned>(-x) : static_cast<unsigned>(x); // expect: reloco-surprise
}
unsigned absolute(int x) {
  return static_cast<unsigned>(std::abs(x)); // expect: reloco-surprise
}
// case: good converted_first
unsigned converted_first(int x) { return x < 0 ? 0U - static_cast<unsigned>(x) : static_cast<unsigned>(x); }
// case: bad odd_and_negative
bool odd_and_negative(int x) {
  return x % 2 == 1; // expect: reloco-surprise
}
// case: good odd
bool odd(int x) { return x % 2 != 0; }
bool odd_unsigned(unsigned x) { return x % 2 == 1; }
// case: bad small_counter
void small_counter(std::size_t n) {
  for (std::uint8_t i = 0; i < n; ++i) // expect: reloco-surprise
    use(i);
}
// case: good counter
void counter(std::uint8_t n) {
  for (std::uint8_t i = 0; i < n; ++i)
    use(i);
}
// case: bad per_cent
int per_cent(int part, int total) {
  return part / total * 100; // expect: reloco-surprise
}

// case: bad no_order
struct either_member {
  int a, b;
  bool operator<(const either_member &o) const {
    return a < o.a || b < o.b; // expect: reloco-surprise
  }
};
struct both_members {
  int a, b;
};
void sort_by_both(std::vector<both_members> &v) {
  std::sort(v.begin(), v.end(), [](const both_members &x, const both_members &y) {
    return x.a < y.a && x.b < y.b; // expect: reloco-surprise
  });
}
// case: good an_order
struct ordered {
  int a, b;
  bool operator<(const ordered &o) const { return a < o.a || (a == o.a && b < o.b); }
};

// case: bad owners
void array_as_one() {
  const std::unique_ptr<int> p(new int[4]); // expect: reloco-surprise
}
struct shares_itself {
  std::shared_ptr<shares_itself> self() {
    return std::shared_ptr<shares_itself>(this); // expect: reloco-surprise
  }
};
void two_owners() {
  int *p = new int;
  const std::shared_ptr<int> a(p);
  const std::shared_ptr<int> b(p); // expect: reloco-surprise
}
void nobody_owns_it(std::vector<std::unique_ptr<int>> &v) {
  v.emplace_back(new int(3)); // expect: reloco-surprise
}
// case: good one_owner
void one_owner(std::vector<std::unique_ptr<int>> &v) {
  const std::unique_ptr<int[]> p(new int[4]);
  const std::shared_ptr<int> a(new int);
  const std::shared_ptr<int> b(a);
  v.push_back(std::make_unique<int>(3));
}

// case: bad threads
struct lazy {
  int *made = nullptr;
  std::mutex m;
  int *get() {
    if (made == nullptr) { // expect: reloco-surprise
      const std::lock_guard<std::mutex> lock(m);
      if (made == nullptr)
        made = new int;
    }
    return made;
  }
};
struct counted {
  std::atomic<int> owners{1};
  void drop() {
    if (owners.fetch_sub(1, std::memory_order_relaxed) == 1) // expect: reloco-surprise
      delete this;
  }
};
bool fails_without_a_reason(std::atomic<int> &a) {
  int free = 0;
  return a.compare_exchange_weak(free, 1); // expect: reloco-surprise
}
void expects_what_it_found(std::atomic<int> &a) {
  int free = 0;
  while (!a.compare_exchange_strong(free, 1)) { // expect: reloco-surprise
  }
}
void locked_twice(std::mutex &m) {
  const std::lock_guard<std::mutex> a(m);
  const std::lock_guard<std::mutex> b(m); // expect: reloco-surprise
}
// case: good threads_that_work
struct lazy_atomic {
  std::atomic<int *> made{nullptr};
  std::mutex m;
  int *get() {
    if (made.load(std::memory_order_acquire) == nullptr) {
      const std::lock_guard<std::mutex> lock(m);
      if (made.load(std::memory_order_acquire) == nullptr)
        made.store(new int, std::memory_order_release);
    }
    return made.load(std::memory_order_acquire);
  }
};
void expects_it_free(std::atomic<int> &a) {
  int free = 0;
  while (!a.compare_exchange_weak(free, 1))
    free = 0;
}
void adds(std::atomic<int> &a) {
  int was = 0;
  while (!a.compare_exchange_weak(was, was + 1)) {
  }
}
void one_after_the_other(std::mutex &m) {
  {
    const std::lock_guard<std::mutex> a(m);
  }
  const std::lock_guard<std::mutex> b(m);
}

// case: bad memory
void only_room() {
  std::vector<int> v;
  v.reserve(8);
  v[0] = 1; // expect: reloco-surprise
}
void secret_stays() {
  char key[32];
  if (std::fgets(key, 32, stdin) != nullptr)
    use(key[0]);
  std::memset(key, 0, sizeof(key)); // expect: reloco-surprise
}
// case: good memory_that_is_there
void elements() {
  std::vector<int> v;
  v.reserve(8);
  v.push_back(1);
  v[0] = 2;
}
void cleared_and_used() {
  char key[32];
  std::memset(key, 0, sizeof(key));
  if (std::fgets(key, 32, stdin) != nullptr)
    use(key[0]);
}
} // namespace p5
