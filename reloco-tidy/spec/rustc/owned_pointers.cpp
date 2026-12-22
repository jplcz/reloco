// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of borrows through an owning pointer (`Box<T>`), of a `&mut` kept inside a box, and of closures
// handed to a method of what they capture (rust-lang/rust, tests/ui/borrowck and tests/ui/nll; MIT or Apache-2.0).
// Each case names the upstream test it comes from. `Box<T>` is `toy::box<T>`, whose `->` reaches the boxed value as
// Rust's auto-deref does; `&mut T` is `T &` written through (rule B1).
//
// Not ported:
// - `{x} + x.clone()` (borrowck-loan-in-overloaded-op.rs): the operands of an overloaded `+` are unsequenced in C++,
//   so the move and the clone have no order to check.
// - `let Foo { bar1: ref mut a, .. } = *foo` (borrowck-borrow-from-owned-ptr.rs borrow_var_and_pattern): the same
//   borrow as same_box_field_lent_twice.
//
// Rust:      E0499, E0502, E0505, E0506.
// Prevents:  two borrows of one part of a boxed value where one writes; a write through a stored `&mut` while a
//            reborrow of it reads; a method that changes an object while its closure argument reads it.
// Derived:   see rules B1, B2 and B7.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace op {
struct bar {
  int int1 = 0;
  int int2 = 0;
};
struct foo {
  bar bar1;
  bar bar2;
};
inline toy::box<foo> make_foo() { return toy::box<foo>::make(); }
inline void use_mut(bar &b) { b.int1 += 1; }
inline void use_mut(int &i) { i += 1; }
inline void use_ref(const bar &b) { sink(b.int1); }
} // namespace op

// case: bad same_box_field_lent_twice
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_same_field_twice_mut_mut, borrow_var_and_pattern)
void bad_same_box_field_lent_twice() {
  auto foo = op::make_foo();
  op::bar &bar1 = foo->bar1; // expect: reloco-borrow @a
  op::bar &bar2 = foo->bar1; // expect: reloco-borrow @a
  op::use_mut(bar2);         // expect: reloco-borrow @a
  op::use_mut(bar1);         // expect: reloco-borrow @a
}

// case: bad box_field_read_while_lent
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_same_field_twice_mut_imm)
void bad_box_field_read_while_lent() {
  auto foo = op::make_foo();
  op::bar &bar1 = foo->bar1;       // expect: reloco-borrow @a
  const op::bar &bar2 = foo->bar1; // expect: reloco-borrow @a
  op::use_ref(bar2);
  op::use_mut(bar1); // expect: reloco-borrow @a
}

// case: bad box_field_lent_while_read
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_same_field_twice_imm_mut)
void bad_box_field_lent_while_read() {
  auto foo = op::make_foo();
  const op::bar &bar1 = foo->bar1; // expect: reloco-borrow @a
  op::use_mut(foo->bar1);          // expect: reloco-borrow @a
  op::use_ref(bar1);               // expect: reloco-borrow @a
}

// case: good box_field_read_twice
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_same_field_twice_imm_imm)
void good_box_field_read_twice() {
  auto foo = op::make_foo();
  const op::bar &bar1 = foo->bar1;
  const op::bar &bar2 = foo->bar1;
  op::use_ref(bar2);
  op::use_ref(bar1);
}

// case: good both_box_fields_lent
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_both_fields_mut, borrow_both_mut_pattern)
void good_both_box_fields_lent() {
  auto foo = op::make_foo();
  op::bar &bar1 = foo->bar1;
  op::bar &bar2 = foo->bar2;
  op::use_mut(bar2);
  op::use_mut(bar1);
}

// case: bad box_base_read_while_field_lent
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_mut_and_base_imm): `&foo.bar1` and `&*foo` while
// `&mut foo.bar1.int1` is used.
void bad_box_base_read_while_field_lent() {
  auto foo = op::make_foo();
  int &bar1 = foo->bar1.int1;      // expect: reloco-borrow @a
  const op::bar &foo1 = foo->bar1; // expect: reloco-borrow @a
  const op::foo &foo2 = *foo;      // expect: reloco-borrow @a
  op::use_ref(foo1);
  sink(foo2.bar2.int1);
  op::use_mut(bar1); // expect: reloco-borrow @a
}

// case: bad box_base_lent_while_field_lent
// borrowck/borrowck-borrow-from-owned-ptr.rs (borrow_mut_and_base_mut)
void bad_box_base_lent_while_field_lent() {
  auto foo = op::make_foo();
  int &bar1 = foo->bar1.int1; // expect: reloco-borrow @a
  op::bar &foo1 = foo->bar1;  // expect: reloco-borrow @a
  op::use_mut(foo1);          // expect: reloco-borrow @a
  op::use_mut(bar1);          // expect: reloco-borrow @a
}

namespace op_14498 {
// borrowck/borrowck-issue-14498.rs: `Box<&mut isize>`, here a box of a struct holding the `&mut`.
struct ref_mut {
  int &r;
};
struct A {
  int a = 1;
};
// `struct B<'a> { a: Box<&'a mut isize> }`
struct B {
  toy::box<ref_mut> a;
};
} // namespace op_14498

// case: bad write_through_boxed_reference_while_reborrowed
// borrowck/borrowck-issue-14498.rs (borrow_in_var_from_var, borrow_in_var_from_var_via_imm_box): `p = &y;
// q = &***p; **y = 2;` while `q` is used (E0506).
void bad_write_through_boxed_reference_while_reborrowed() {
  int x = 1;
  auto y = toy::box<op_14498::ref_mut>::make(op_14498::ref_mut{x});
  const toy::box<op_14498::ref_mut> &p = y;
  const int &q = (*p).r; // expect: reloco-borrow @a
  (*y).r = 2;            // expect: reloco-borrow @a
  sink(q);               // expect: reloco-borrow @a
}

// case: bad write_through_boxed_field_reference_while_reborrowed
// borrowck/borrowck-issue-14498.rs (borrow_in_var_from_field, borrow_in_field_from_field): the `&mut` is of
// `x.a`, and the box sits in a field of `y`.
void bad_write_through_boxed_field_reference_while_reborrowed() {
  op_14498::A x;
  op_14498::B y{toy::box<op_14498::ref_mut>::make(op_14498::ref_mut{x.a})};
  const toy::box<op_14498::ref_mut> &p = y.a;
  const int &q = (*p).r; // expect: reloco-borrow @a
  (*y.a).r = 2;          // expect: reloco-borrow @a
  sink(q);               // expect: reloco-borrow @a
}

// case: good write_through_boxed_reference_after_reborrow
// borrowck/borrowck-issue-14498.rs with the reborrow's last use before the write.
void good_write_through_boxed_reference_after_reborrow() {
  int x = 1;
  auto y = toy::box<op_14498::ref_mut>::make(op_14498::ref_mut{x});
  const toy::box<op_14498::ref_mut> &p = y;
  const int &q = (*p).r;
  sink(q);
  (*y).r = 2;
}

namespace op_109271 {
// borrowck/issue-109271-pass-self-into-closure.rs: `fn call(&mut self, f: impl FnOnce((), &mut Self))`.
struct s {
  int n = 0;
  template <typename F> void call(F f) { f(*this); }
  int get() const { return n; }
  void set() { n += 1; }
};
} // namespace op_109271

// case: bad closure_reads_receiver_of_mutating_call
// borrowck/issue-109271-pass-self-into-closure.rs: `v.call(|(), this| v.get())` (E0502).
void bad_closure_reads_receiver_of_mutating_call() {
  op_109271::s v;
  v.call([&v](op_109271::s &self) { sink(v.get() + self.n); }); // expect: reloco-borrow
}

// case: bad closure_writes_receiver_of_mutating_call
// borrowck/issue-109271-pass-self-into-closure.rs: `v.call(|(), this| v.set())` (E0499).
void bad_closure_writes_receiver_of_mutating_call() {
  op_109271::s v;
  v.call([&v](op_109271::s &self) { // expect: reloco-borrow
    v.set();
    self.set();
  });
}

// case: good closure_uses_only_its_argument
// borrowck/issue-109271-pass-self-into-closure.rs, the fix: use the `this` the method passes.
void good_closure_uses_only_its_argument() {
  op_109271::s v;
  v.call([](op_109271::s &self) {
    self.set();
    sink(self.get());
  });
}

// case: good closure_captures_only_the_field_it_reads run
// nll/issue-51268.rs under edition 2021 (RFC 2229, tests/ui/closures/2229_closure_analysis): the closure captures
// `self.number`, the place it reads, not `self` whole, so lending `self.thing` to the call is no conflict. (The
// upstream test runs as edition 2015, where it is E0502.)
namespace op_51268 {
// nll/issue-51268.rs: `fn bar(&mut self, _: impl Fn())` called on `self.thing` with a closure reading `self.number`.
struct bar {
  int n = 0;
  template <typename F> void call(F f) {
    n += 1;
    f();
  }
};
struct foo {
  bar thing;
  int number = 0;
  void run() {
    thing.call([this] { sink(number); });
  }
  // case: bad closure_reads_the_lent_field
  // The same under edition 2021 with the closure reading `self.thing.n`: it captures part of the place lent
  // mutably to the call (E0502).
  void run_reading_thing() {
    thing.call([this] { sink(thing.n); }); // expect: reloco-borrow
  }
};
} // namespace op_51268

void good_closure_captures_only_the_field_it_reads() {
  op_51268::foo f;
  f.run();
}
void bad_closure_reads_the_lent_field() {
  op_51268::foo f;
  f.run_reading_thing();
}

// case: good closure_captures_other_field
// nll/issue-51268.rs, capturing only the field the closure reads: `thing` and `number` are distinct fields.
void good_closure_captures_other_field() {
  op_51268::foo f;
  const int &number_ref = f.number;
  f.thing.call([&number_ref] { sink(number_ref); });
}

namespace op_move_index {
// borrowck/borrowck-overloaded-index-move-index.rs: `impl IndexMut<String> for Foo`, the index taken by value.
struct foo {
  int x = 1;
  int y = 2;
  int &operator[](toy::str z) [[clang::lifetimebound]] { return z.size() == 1 ? x : y; }
};
inline void use_mut(toy::str &s) { sink(s.size()); }
} // namespace op_move_index

// case: bad index_moved_while_lent
// borrowck/borrowck-overloaded-index-move-index.rs: `f[s] = 10` moves `s` while `rs = &mut s` is used (E0505).
void bad_index_moved_while_lent() {
  op_move_index::foo f;
  toy::str s(5);
  toy::str &rs = s;           // expect: reloco-borrow @a
  f[std::move(s)] = 10;       // expect: reloco-borrow @a
  op_move_index::use_mut(rs); // expect: reloco-borrow @a
}
