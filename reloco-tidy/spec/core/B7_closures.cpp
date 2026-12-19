// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B7: a closure refers to what it captures by reference for as long as the closure (or anything holding it)
// lives, so the captures must outlive it; calling it does what its body does to them, so a call that mutates a
// capture conflicts with borrows of it (B1). Between calls the closure touches nothing.
//
// Rust:      closures borrow their captures; calling an FnMut needs &mut access to what it captured.
// Prevents:  calling a closure after a captured local died; a call invalidating a reference into a capture.
// Derived:   captures and the closure body.

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

// case: bad closure_outlives_capture run
void bad_closure_outlives_capture() {
  toy::fn<long()> f;
  {
    toy::str s(40);
    f = [&s]() { return static_cast<long>(s.size()); }; // expect: reloco-borrow @dies
  }
  sink(f()); // expect: reloco-borrow @dies
}

// case: good closure_captures_copy run
void good_closure_captures_copy() {
  toy::fn<long()> f;
  {
    toy::str s(40);
    const long n = static_cast<long>(s.size());
    f = [n]() { return n; };
  }
  sink(f());
}

// case: bad call_invalidates_reference run
void bad_call_invalidates_reference() {
  toy::vec<int> v;
  v.push(7);
  auto grow = [&v]() {
    for (int i = 0; i < 64; ++i)
      v.push(i);
  };
  int &r = v[0];
  grow(); // expect: reloco-borrow
  sink(r);
}

// case: good call_before_reference run
void good_call_before_reference() {
  toy::vec<int> v;
  v.push(7);
  auto grow = [&v]() {
    for (int i = 0; i < 64; ++i)
      v.push(i);
  };
  grow();
  int &r = v[0];
  sink(r);
}

// case: good reading_closure_with_shared_reference run
void good_reading_closure_with_shared_reference() {
  toy::vec<int> v;
  v.push(7);
  auto size = [&v]() { return static_cast<long>(v.size()); };
  const int &r = static_cast<const toy::vec<int> &>(v)[0];
  sink(size() + r);
}

// case: good mutation_between_calls run
void good_mutation_between_calls() {
  toy::vec<int> v;
  v.push(7);
  auto first = [&v]() { return v[0]; };
  for (int i = 0; i < 64; ++i)
    v.push(i); // the closure reads `v` when it is called, not before
  sink(first());
}

// case: bad result_of_call_outlives_mutation run
void bad_result_of_call_outlives_mutation() {
  toy::vec<int> v;
  v.push(7);
  auto first = [&v]() -> int & { return v[0]; };
  int &r = first();
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(r);
}

// A cursor over a string: what it hands out borrows the string, not the cursor.
class cursor {
public:
  explicit cursor(const toy::str &s [[clang::lifetimebound]]) : s_(s) {}
  const toy::str &text() const { return s_; }

private:
  const toy::str &s_;
};

// A closure's result carries only what its body returns from a capture: here what the cursor borrows (the string),
// so the result outlives the cursor (Rust: `|| c.text()` returns `&'s Str`, not a borrow of `c`).
const toy::str &text_through_closure(const toy::str &s [[clang::lifetimebound]]) {
  cursor c{s};
  auto f = [&c]() -> const toy::str & { return c.text(); };
  return f();
}

// case: good closure_result_borrows_what_capture_borrows run
void good_closure_result_borrows_what_capture_borrows() {
  toy::str s(8);
  sink(static_cast<long>(text_through_closure(s).size()));
}

// case: bad closure_result_borrows_capture
const cursor &cursor_through_closure(const toy::str &s [[clang::lifetimebound]]) {
  cursor c{s};
  auto f = [&c]() -> const cursor & { return c; };
  return f(); // expect: reloco-borrow
}
