// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule P3: known traps of the library and the language. Each of them compiles, and mostly works in a test.
//
//  * Threads: `lock()` without a guard, a wait on a condition variable that is not repeated, `a = a + 1` on an atomic.
//  * Asked too late: a pointer or optional that is used, and only then compared with null.
//  * Calls: `isalpha` of a char, which may be negative; a sort by `<=`; `string('*', 50)`; `release()` that drops the
//    object; `sizeof` a container; a stream that prints a std::uint8_t as a character; std::move of a forwarding
//    reference; the result of snprintf added up, which counts what did not fit; `as_bytes()` of a struct with padding.
//  * Declarations: an exception caught by value, an override with another default argument, a signed field of one bit,
//    `auto x = {1, 2}`.
//
// Rust:      `Mutex<T>` hands out a guard, `wait_while`, `fetch_add`, `Option` has to be opened, `u8::is_ascii_*`,
//            `sort_by` takes an Ordering and never reads outside the slice, `#[must_use]`.
// Prevents:  CWE-667, CWE-362, CWE-476, CWE-401, reads outside of tables and ranges.
// Derived:   from the functions and types named, and the statements before the one reported.
// Optional:  `reloco-surprise.Strict: true` also reports `a.store(a.load() + 1)`, where the two steps are written out.
// checks: reloco-surprise
// exceptions
#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace p3 {
void use(std::size_t);

// case: bad lock_without_a_guard
void bad_lock_without_a_guard(std::mutex &m, bool early) {
  m.lock(); // expect: reloco-surprise
  if (early)
    return;
  m.unlock();
}
// case: bad one_wait
void bad_one_wait(std::condition_variable &c, std::unique_lock<std::mutex> &lock) {
  c.wait(lock); // expect: reloco-surprise
}
// case: good wait_until_it_is_so
void good_wait_until_it_is_so(std::condition_variable &c, std::unique_lock<std::mutex> &lock, const bool &ready) {
  while (!ready)
    c.wait(lock);
  c.wait(lock, [&] { return ready; });
}
// case: bad two_steps_on_an_atomic
void bad_two_steps_on_an_atomic(std::atomic<int> &a) { a = a + 1; } // expect: reloco-surprise
// case: good one_step_on_an_atomic
void good_one_step_on_an_atomic(std::atomic<int> &a, const std::atomic<int> &b) {
  a += 1;
  a.fetch_add(1);
  a = b + 1;
}

// case: bad asked_too_late
int bad_asked_too_late(std::optional<int> o) {
  const int x = *o;
  if (!o) // expect: reloco-surprise
    return 0;
  return x;
}
// case: good asked_first
int good_asked_first(std::optional<int> o) {
  const int x = o ? *o : 0;
  if (!o)
    return 0;
  const int y = *o;
  o = std::nullopt;
  if (!o)
    return y;
  return x;
}

// case: bad character_functions
char bad_character_functions(char c) { return static_cast<char>(std::toupper(c)); } // expect: reloco-surprise
// case: good character_functions
char good_character_functions(char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }

// case: bad order_that_is_none
void bad_order_that_is_none(std::vector<int> &v) {
  std::sort(v.begin(), v.end(), [](int a, int b) { return a <= b; }); // expect: reloco-surprise
}
// case: good order
void good_order(std::vector<int> &v) {
  std::sort(v.begin(), v.end(), [](int a, int b) { return a > b; });
}

// case: bad swapped
std::string bad_swapped() { return std::string('*', 50); } // expect: reloco-surprise
// case: bad given_up
void bad_given_up(std::unique_ptr<int> &p) { p.release(); } // expect: reloco-surprise
// case: bad size_of_the_wrong_thing
std::size_t bad_size_of_the_wrong_thing(const std::vector<int> &v) { return sizeof(v); } // expect: reloco-surprise
// case: bad number_printed_as_a_character
void bad_number_printed_as_a_character(std::uint8_t b) { std::cout << b; } // expect: reloco-surprise
// case: good right_calls
int *good_right_calls(std::unique_ptr<int> &p, const std::vector<int> &v, std::uint8_t b) {
  std::cout << int{b} << 'x' << std::string(50, '*');
  use(v.size() * sizeof(v[0]) + sizeof(std::vector<int>));
  return p.release();
}

// case: bad moved_from_the_caller
template <class T> std::string bad_moved_from_the_caller(T &&t) { return std::move(t); } // expect: reloco-surprise
// case: good forwarded
template <class T> std::string good_forwarded(T &&t) { return std::forward<T>(t); }
template <class T> void good_moved(std::vector<T> &to, T &&t) { to.push_back(std::move(t)); }

// case: bad caught_by_value
void bad_caught_by_value() {
  try {
    use(1);
  } catch (std::exception e) { // expect: reloco-surprise
  }
}
// case: good caught_by_reference
void good_caught_by_reference() {
  try {
    use(1);
  } catch (const std::exception &e) {
  }
}

// case: bad other_default
struct base {
  virtual ~base() = default;
  virtual void show(int depth = 1);
};
struct other : base {
  void show(int depth = 2) override; // expect: reloco-surprise
};
// case: good same_default
struct same : base {
  void show(int depth = 1) override;
};

// case: bad signed_bit
struct flags {
  int on : 1; // expect: reloco-surprise
};
// case: good unsigned_bit
struct bits {
  unsigned on : 1;
  int three : 3;
};

// case: bad braces_with_auto
void bad_braces_with_auto() {
  auto x = {1, 2}; // expect: reloco-surprise
  use(x.size());
}

// CVE-2018-1000140: the length that the text would have had moves the next write past the buffer.
// case: bad length_that_did_not_fit
std::size_t bad_length_that_did_not_fit(char (&to)[16], int n) {
  std::size_t at = 0;
  at += snprintf(to, sizeof(to), "%d,", n); // expect: reloco-surprise
  return at;
}
// case: good length_compared
std::size_t good_length_compared(char (&to)[16], int n) {
  const int length = snprintf(to, sizeof(to), "%d,", n);
  return length < 0 || length >= 16 ? 0 : static_cast<std::size_t>(length);
}

// CVE-2022-49788, CVE-2016-4569: the bytes between the members were never written, and go out with them.
template <typename T> struct view {
  const T *data;
  view<unsigned char> as_bytes() const;
};
struct message {
  char kind;
  int length;
};
struct packed {
  int kind;
  int length;
};
// case: bad padding_sent
view<unsigned char> bad_padding_sent(view<message> m) { return m.as_bytes(); } // expect: reloco-surprise
// case: good nothing_between
view<unsigned char> good_nothing_between(view<packed> m) { return m.as_bytes(); }
} // namespace p3
