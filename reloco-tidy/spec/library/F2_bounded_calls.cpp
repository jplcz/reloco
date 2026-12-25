// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule F2: a C function a facts entry declares safe over raw pointers is safe to call where each pointer argument
// shows what its parameter's form promises: a pointer and count from one bounded object (`&[T; n]`), a
// NUL-terminated string (`&CStr`), an object the code names (`&T`, `Out<T>`), or null (`Option<&T>`), and a handle
// the code holds (`Owned<T>`), which the call takes. Any other call is unsafe, with what the arguments fail to show.
//
// Rust:      `slice::from_raw_parts(p, n)`, `CStr::from_ptr(s)` and `&*p` are what a safe wrapper proves once; here
//            each call site shows it, and a released handle is moved (`fn conn_close(c: Owned<conn>)`).
// Prevents:  reads and writes past an object, an unterminated string, a dangling or null pointer, a use or a double
//            close of a released handle, in code calling a C library without wrappers.
// Stated:    F2_bounded_calls.rfacts (docs/reloco-tidy-facts.md, "Bounded pointers").

// facts: F2_bounded_calls.rfacts

#include "rules.hpp"

#include "F2_clib.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <reloco/lifetime.hpp>

using rules::sink;

// --- &[T; n]: the pointer and its count from one bounded object ---

// case: good bytes_of_one_vector run
void good_bytes_of_one_vector() {
  const std::vector<unsigned char> v(16, 1);
  sink(sum_bytes(v.data(), v.size()));
}

// case: good bytes_of_a_subspan run
void good_bytes_of_a_subspan() {
  const std::array<unsigned char, 16> a{};
  const std::span<const unsigned char> s(a);
  sink(sum_bytes(s.subspan(4, 8).data(), 8));
}

// case: good bytes_of_a_c_array run
void good_bytes_of_a_c_array() {
  RELOCO_UNSAFE("a C array, which the case is about") {
    unsigned char raw[8] = {};
    sink(sum_bytes(raw, std::size(raw)));
    sink(sum_bytes(raw, 4));
  }
}

// case: good fill_an_object_by_its_size run
void good_fill_an_object_by_its_size() {
  std::uint64_t x = 0;
  fill_bytes(&x, sizeof x, 0xff);
  sink(static_cast<long>(x & 1U));
}

// case: bad count_of_another_vector run
void bad_count_of_another_vector() {
  const std::vector<unsigned char> small(4, 1);
  const std::vector<unsigned char> big(64, 1);
  sink(sum_bytes(small.data(), big.size())); // expect: reloco-unsafe
}

// case: bad count_not_from_the_object run
void bad_count_not_from_the_object() {
  const std::vector<unsigned char> v(16, 1);
  const std::size_t n = v.size() * 4;
  sink(sum_bytes(v.data(), n)); // expect: reloco-unsafe
}

// case: bad fill_more_than_the_object run
void bad_fill_more_than_the_object() {
  std::uint32_t x = 0;
  fill_bytes(&x, 16, 0); // expect: reloco-unsafe
  sink(static_cast<long>(x));
}

// The parameter's elements are bytes: a vector of ints counted by its size() is a quarter of it here, and past it
// wherever the elements are smaller than the parameter's.
// case: bad elements_counted_as_bytes
void bad_elements_counted_as_bytes() {
  std::vector<int> v(4, 0);
  fill_bytes(v.data(), v.size(), 0); // expect: reloco-unsafe
  sink(v.at(0));
}

// --- &CStr: NUL-terminated ---

// case: good literal_and_c_str run
void good_literal_and_c_str() {
  const std::string s(40, 'z');
  sink(static_cast<long>(name_len("abc") + name_len(s.c_str())));
}

// case: bad unterminated_buffer run
void bad_unterminated_buffer() {
  const std::vector<char> v(8, 'a');
  sink(static_cast<long>(name_len(v.data()))); // expect: reloco-unsafe
}

// --- &mut T, Option<&T>, Out<T> ---

// case: good address_of_a_local run
void good_address_of_a_local() {
  int x = 1;
  bump(&x);
  sink(x + value_or(&x, 0) + value_or(nullptr, 3));
}

// case: bad pointer_from_elsewhere run
void bad_pointer_from_elsewhere() {
  int *p = nullptr;
  bump(p); // expect: reloco-unsafe
}

// case: bad null_for_a_reference run
void bad_null_for_a_reference() {
  bump(nullptr); // expect: reloco-unsafe
}

// case: good out_initializes run
void good_out_initializes() {
  int x;
  get_answer(&x);
  sink(x);
}

// --- Owned<T>: a handle the code holds, which its release takes ---

// case: good handle_tested_used_closed run
void good_handle_tested_used_closed() {
  conn *c = conn_open("db");
  if (!c)
    return;
  sink(conn_send(c, 2));
  conn_close(c);
}

// case: bad handle_used_untested run
void bad_handle_used_untested() {
  conn *c = conn_open("");
  sink(conn_send(c, 2)); // expect: reloco-unsafe
  if (c)
    conn_close(c);
}

// case: bad handle_used_after_close run
void bad_handle_used_after_close() {
  conn *c = conn_open("db");
  if (c) {
    conn_close(c);
    sink(conn_send(c, 2)); // expect: reloco-borrow
  }
}

// case: bad handle_closed_twice run
void bad_handle_closed_twice() {
  conn *c = conn_open("db");
  if (c) {
    conn_close(c);
    conn_close(c); // expect: reloco-borrow
  }
}

// case: bad handle_reassigned run
void bad_handle_reassigned() {
  conn *c = conn_open("db");
  conn *d = conn_open("other");
  if (c && d) {
    c = d;
    conn_close(c); // expect: reloco-unsafe
    conn_close(d);
  }
}

// --- &T and Option<&T>: an object the library lends, which only the library frees ---

// case: good lent_handle_tested_and_used run
// Rust: `let c = conn_shared(c"db")?; conn_send(c, 2);`, and `conn_send(conn_default(), 1)` through a local.
void good_lent_handle_tested_and_used() {
  conn *c = conn_shared("db");
  if (c == nullptr)
    return;
  sink(conn_send(c, 2));
  conn *d = conn_default();
  sink(conn_send(d, 1));
}

// case: bad lent_handle_used_untested
void bad_lent_handle_used_untested() {
  conn *c = conn_shared("");
  if (c != nullptr)
    sink(conn_send(c, 1));
  sink(value_or(nullptr, 0));
  conn *e = conn_shared("x");
  sink(conn_send(e, 2)); // expect: reloco-unsafe
}

// case: bad lent_handle_released
// What the library lends is not the caller's to release (`Owned<T>` takes only an owned handle).
void bad_lent_handle_released() {
  conn *d = conn_default();
  conn_close(d); // expect: reloco-unsafe
}
