// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of closures that borrow their captures, and of borrows kept across loops (rust-lang/rust,
// tests/ui/borrowck; MIT or Apache-2.0). Each case names the upstream test it comes from. A Rust closure borrows
// what it captures from its creation until its last use; a C++ lambda capturing by reference does the same. It
// borrows a capture mutably when its body writes it (rule B1), `&mut T` is `T &` written through, and `Box<T>` is
// `toy::box<T>`.
//
// Not ported:
// - assigning a captured `&'static mut` that is not declared `mut` (borrowck-closures-unique.rs e, f): a C++
//   reference cannot be rebound, and a pointer capture is a copy.
//
// Rust:      E0499, E0500, E0501, E0502, E0506, E0524.
// Prevents:  a closure that writes a capture while another borrow of it, or another closure, still reads it.
// Derived:   see rules B1, B7 and B13.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace cc {
inline int get(const int &x) { return x; }
inline void set(int &x) { x = 4; }
inline bool cond() { return rules::zero_int() != 0; }
struct foo {
  toy::box<int> f;
};
} // namespace cc

// case: bad closure_writes_then_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (a): a closure that assigns `x`, alive while another reads it (E0502).
void bad_closure_writes_then_closure_reads() {
  int x = 3;
  auto c1 = [&x] { x = 4; };
  auto c2 = [&x] { return x * 5; }; // expect: reloco-borrow @a
  c1();                             // expect: reloco-borrow @a
  sink(c2());
}

// case: bad closure_lends_mutably_then_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (b, c)
void bad_closure_lends_mutably_then_closure_reads() {
  int x = 3;
  auto c1 = [&x] { cc::set(x); };
  auto c2 = [&x] { return cc::get(x); }; // expect: reloco-borrow @a
  c1();                                  // expect: reloco-borrow @a
  sink(c2());
}

// case: bad assign_while_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (d, e): `x = 5` while a closure that reads `x` is still used (E0506).
void bad_assign_while_closure_reads() {
  int x = 3;
  auto c2 = [&x] { return x * 5; }; // expect: reloco-borrow @a
  x = 5;                            // expect: reloco-borrow @a
  sink(c2());
}

// case: good assign_after_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (d), with the closure's last use before the assignment.
void good_assign_after_closure_reads() {
  int x = 3;
  auto c2 = [&x] { return x * 5; };
  sink(c2());
  x = 5;
  sink(x);
}

// case: bad assign_through_box_while_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (f): `*x = 5` while a closure reads `*x`.
void bad_assign_through_box_while_closure_reads() {
  auto x = toy::box<int>::make(3);
  auto c1 = [&x] { return cc::get(*x); }; // expect: reloco-borrow @a
  *x = 5;                                 // expect: reloco-borrow @a
  sink(c1());
}

// case: bad assign_through_field_box_while_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (g): `*x.f = 5` while a closure reads `*x.f`.
void bad_assign_through_field_box_while_closure_reads() {
  auto x = toy::box<cc::foo>::make(cc::foo{toy::box<int>::make(3)});
  auto c1 = [&x] { return cc::get(*x->f); }; // expect: reloco-borrow @a
  *x->f = 5;                                 // expect: reloco-borrow @a
  sink(c1());
}

// case: bad closure_writes_field_box_while_closure_reads
// borrowck/borrowck-closures-mut-and-imm.rs (h): a second closure that writes `*x.f` while the first reads it.
void bad_closure_writes_field_box_while_closure_reads() {
  auto x = toy::box<cc::foo>::make(cc::foo{toy::box<int>::make(3)});
  auto c1 = [&x] { return cc::get(*x->f); };
  auto c2 = [&x] { *x->f = 5; }; // expect: reloco-borrow @a
  sink(c1());                    // expect: reloco-borrow @a
  c2();
}

// case: bad nested_closure_writes_capture
// borrowck/borrowck-closures-two-mut-fail.rs (d): the second closure's inner closure writes `x` while the first
// closure still writes it (E0499).
void bad_nested_closure_writes_capture() {
  int x = 3;
  auto c1 = [&x] { x = 5; };
  auto c2 = [&x] { // expect: reloco-borrow @a
    auto y = [&x] { cc::set(x); };
    y();
  };
  c1(); // expect: reloco-borrow @a
  c2();
}

// case: bad two_closures_lend_field_box
// borrowck/borrowck-closures-two-mut-fail.rs (g)
void bad_two_closures_lend_field_box() {
  auto x = toy::box<cc::foo>::make(cc::foo{toy::box<int>::make(3)});
  auto c1 = [&x] { cc::set(*x->f); };
  auto c2 = [&x] { cc::set(*x->f); }; // expect: reloco-borrow @a
  c1();                               // expect: reloco-borrow @a
  c2();
}

// case: good two_closures_read_through_mutable_reference
// borrowck/borrowck-closures-unique.rs (a): two closures that only read through `x: &mut isize`.
void good_two_closures_read_through_mutable_reference(int &x) {
  auto c1 = [&x] { return cc::get(x); };
  auto c2 = [&x] { return cc::get(x); };
  sink(c1());
  sink(c2());
}

// case: bad closure_lends_parameter_while_closure_reads
// borrowck/borrowck-closures-unique.rs (b, c): the second closure needs unique access to `x` (E0500).
void bad_closure_lends_parameter_while_closure_reads(int &x) {
  auto c1 = [&x] { return cc::get(x); };
  auto c2 = [&x] { // expect: reloco-borrow @a
    sink(cc::get(x));
    cc::set(x);
  };
  sink(c1()); // expect: reloco-borrow @a
  c2();
}

// case: bad two_closures_lend_parameter
// borrowck/borrowck-closures-unique.rs (d), borrowck-closures-mut-of-mut.rs: two closures that need unique access to
// `x` at the same time (E0524).
void bad_two_closures_lend_parameter(int &x) {
  auto c1 = [&x] { cc::set(x); };
  auto c2 = [&x] { cc::set(x); }; // expect: reloco-borrow @a
  c1();                           // expect: reloco-borrow @a
  c2();
}

// case: bad closure_replaces_box_its_argument_points_into
// borrowck/borrowck-closures-use-after-free.rs: the closure replaces `ptr` while its argument borrows `*ptr`, so
// the argument would dangle (E0502).
void bad_closure_replaces_box_its_argument_points_into() {
  auto ptr = toy::box<int>::make(0);
  auto test = [&ptr](const int &old) { ptr = toy::box<int>::make(old + 1); };
  test(*ptr); // expect: reloco-borrow
}

namespace cc_each {
// borrowck/borrowck-insert-during-each.rs: `Foo::foo(&mut self, fun)` walks `self.n` and calls `fun` on each item.
struct foo {
  toy::vec<int> n;
  template <typename F> void each(F fun) {
    for (int &f : n)
      fun(f);
  }
};
} // namespace cc_each

// case: bad closure_inserts_while_method_walks
// borrowck/borrowck-insert-during-each.rs: the closure pushes into `f.n` while `f.each` walks it (E0499, E0500).
void bad_closure_inserts_while_method_walks(cc_each::foo &f) {
  f.each([&f](const int &a) { f.n.push(a); }); // expect: reloco-borrow
}

// case: good closure_reads_while_method_walks
// borrowck/borrowck-insert-during-each.rs, with a closure that only reads `f`.
void good_closure_reads_while_method_walks(const cc_each::foo &f, cc_each::foo &g) {
  g.each([&f](const int &a) { sink(a + static_cast<int>(f.n.size())); });
}

// case: good alias_unused_in_loop
// borrowck/borrowck-lend-flow-loop.rs (loop_overarching_alias_mut): the `&mut v` is last used before the loop.
void good_alias_unused_in_loop() {
  auto v = toy::box<int>::make(3);
  toy::box<int> &x = v;
  *x += 1;
  for (int i = 0; i < 3; ++i)
    sink(*v);
}

// case: bad alias_used_after_loop
// borrowck/borrowck-lend-flow-loop.rs (block_overarching_alias_mut): the `&mut v` is written after the loop that
// reads `v`.
void bad_alias_used_after_loop() {
  auto v = toy::box<int>::make(3);
  toy::box<int> &x = v; // expect: reloco-borrow @a
  for (int i = 0; i < 3; ++i)
    sink(*v);                 // expect: reloco-borrow @a
  x = toy::box<int>::make(5); // expect: reloco-borrow @a
}

// case: good shared_alias_reassigned_in_loop
// borrowck/borrowck-lend-flow-loop.rs (loop_aliased_mut, while_aliased_mut): `_x = &v` is never read, so the
// write to `*v` on the next iteration conflicts with nothing.
void good_shared_alias_reassigned_in_loop() {
  auto v = toy::box<int>::make(3);
  auto w = toy::box<int>::make(4);
  toy::ref<toy::box<int>> x(w);
  while (cc::cond()) {
    cc::set(*v);
    x = toy::ref<toy::box<int>>(v);
  }
}

// case: good shared_alias_reassigned_then_break
// borrowck/borrowck-lend-flow-loop.rs (loop_aliased_mut_break, while_aliased_mut_break)
void good_shared_alias_reassigned_then_break() {
  auto v = toy::box<int>::make(3);
  auto w = toy::box<int>::make(4);
  toy::ref<toy::box<int>> x(w);
  while (cc::cond()) {
    cc::set(*v);
    x = toy::ref<toy::box<int>>(v);
    break;
  }
  cc::set(*v);
}

// case: bad mutable_alias_from_previous_iteration
// borrowck/borrowck-lend-flow-loop.rs (while_aliased_mut_cond): on a later iteration `x` may point to `v`, written
// through while `v` is read.
void bad_mutable_alias_from_previous_iteration(bool cond, bool cond2) {
  auto v = toy::box<int>::make(3);
  auto w = toy::box<int>::make(4);
  toy::box<int> *x = &w;
  while (cond) {
    RULES_UNSAFE("x points to v or w, both alive here") { **x += 1; } // expect: reloco-borrow @a
    sink(*v);                                                         // expect: reloco-borrow @a
    if (cond2)
      x = &v; // expect: reloco-borrow @a
  }
}

namespace cc_point {
// borrowck/borrowck-loan-rcvr-overloaded-op.rs: `Add` takes the point by value, `times` takes `&self`.
struct point {
  int x = 3;
  int y = 4;
  int operator+(int z) const { return x + y + z; }
  int times(int z) const { return x * y * z; }
};
} // namespace cc_point

// case: good point_used_by_value_and_by_reference
// borrowck/borrowck-loan-rcvr-overloaded-op.rs (a)
void good_point_used_by_value_and_by_reference() {
  cc_point::point p;
  sink(p + 3);
  sink(p.times(3));
}

// case: bad point_used_while_mutably_borrowed
// borrowck/borrowck-loan-rcvr-overloaded-op.rs (b): `p + 3` and `p.times(3)` while `q = &mut p` is still used
// (E0503, E0502).
void bad_point_used_while_mutably_borrowed() {
  cc_point::point p;
  cc_point::point &q = p;
  sink(p + 3);      // expect: reloco-borrow
  sink(p.times(3)); // expect: reloco-borrow
  sink(q + 3);
  q.x += 1;
}

// case: good closure_reads_two_fields_while_a_third_is_written run
// tests/ui/closures/2229_closure_analysis/run_pass/disjoint-capture-in-same-closure.rs: since edition 2021 a closure
// captures the places it uses (`self.a`, `self.b`), not `self` whole, so `self.out` may be written meanwhile.
namespace cc_disjoint {
struct areas {
  int a = 1;
  int b = 1;
  int out = 0;
  void write_while_compared() {
    const auto same = [this]() { return a == b; };
    out = 2;
    sink(same() ? out : 0);
  }
  // case: bad closure_reads_a_field_that_is_then_assigned
  // tests/ui/closures/2229_closure_analysis/diagnostics/borrowck/borrowck-4.rs: the closure still reads `self.a`
  // when `self.a` is assigned (E0506).
  void assign_while_compared() {
    const auto same = [this]() { return a == b; };
    a = 2; // expect: reloco-borrow
    sink(same() ? 1 : 0);
  }
};
} // namespace cc_disjoint
void good_closure_reads_two_fields_while_a_third_is_written() {
  cc_disjoint::areas x;
  x.write_while_compared();
}
void bad_closure_reads_a_field_that_is_then_assigned() {
  cc_disjoint::areas x;
  x.assign_while_compared();
}

// case: good closure_indexes_one_field_by_another_it_bumps
// tests/ui/closures/2229_closure_analysis/run_pass/disjoint-capture-in-same-closure.rs: inside a closure that
// captures `self`, `self.unit[{ self.len += 1; .. }]` borrows `self.unit` while writing `self.len`, two disjoint
// places, as in a method.
namespace cc_disjoint_body {
struct buffer {
  toy::vec<char> unit;
  std::size_t len = 0;
  void put_all() {
    auto put = [this](char c) { unit[len++] = c; };
    put('a');
  }
};
// case: bad closure_writes_a_field_it_holds_a_borrow_of
// tests/ui/closures/2229_closure_analysis/diagnostics/borrowck/borrowck-4.rs: the closure's body keeps
// `&self.len` while assigning `self.len` (E0506).
struct counter {
  int len = 0;
  void bump() {
    auto step = [this]() {
      const int &held = len;
      len = 2; // expect: reloco-borrow
      sink(held);
    };
    step();
  }
};
} // namespace cc_disjoint_body
void good_closure_indexes_one_field_by_another_it_bumps() {
  cc_disjoint_body::buffer b;
  b.put_all();
}
void bad_closure_writes_a_field_it_holds_a_borrow_of() {
  cc_disjoint_body::counter c;
  c.bump();
}

// case: good closure_by_reference_indexes_one_field_by_another
// tests/ui/closures/2229_closure_analysis/run_pass/disjoint-capture-in-same-closure.rs: a closure capturing `b` by
// reference reaches `b.unit` and `b.len` apart.
void good_closure_by_reference_indexes_one_field_by_another() {
  cc_disjoint_body::buffer b;
  auto put = [&b](char c) { b.unit[b.len++] = c; };
  put('a');
}
