// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's borrow-conflict tests with field paths, control flow and closures (rust-lang/rust,
// tests/ui/borrowck; MIT or Apache-2.0). Each case names the upstream test it comes from.
//
// Rust types a borrow mutable where it is declared `&mut`; reloco-tidy derives it (rule B1): a borrow that is written
// through is mutable and exclusive from its creation, one that is only read through is shared. A C++ reference to
// non-const that nothing writes through is therefore a shared borrow. Where a Rust test relies on its declared
// `&mut` alone, the case is good and says so, and a variant that writes is the bad case.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  whatever those tests guard against.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace cf {
inline void read(const int &x) { sink(x); }
inline void write(int &x) { x += 1; }
inline bool cond() { return rules::zero_int() != 0; }
struct bar {
  int int1 = 0;
  int int2 = 0;
};
struct foo {
  bar bar1;
  bar bar2;
};
} // namespace cf

// case: bad closure_writes_receiver_of_const_method
// borrowck/borrowck-loan-rcvr.rs (a): `p.blockm(|| p.x = 10)` with `blockm(&self, f)`.
namespace cf {
struct point {
  int x = 3;
  int y = 4;
  template <typename F> int blockm(F f) const {
    const int before = x;
    f();
    return before + x;
  }
};
} // namespace cf
void bad_closure_writes_receiver_of_const_method() {
  cf::point p;
  sink(p.blockm([&p] { p.x = 10; })); // expect: reloco-borrow
}

// case: bad const_method_while_mutably_borrowed
// borrowck/borrowck-loan-rcvr.rs (b): `p.impurem()` while `l = &mut p` is alive.
void bad_const_method_while_mutably_borrowed() {
  cf::point p;
  cf::point &l = p;
  sink(p.blockm([] {})); // expect: reloco-borrow
  l.x += 1;
}

// case: bad two_closures_write_one_capture
// borrowck/borrowck-closures-two-mut.rs (a, b, c): two closures that mutate `x` alive together (E0499).
void bad_two_closures_write_one_capture() {
  int x = 3;
  auto c1 = [&x] { x = 4; };
  auto c2 = [&x] { cf::write(x); }; // expect: reloco-borrow @a
  c1();                             // expect: reloco-borrow @a
  c2();
  sink(x);
}

// case: good closures_writing_one_capture_one_after_another
// borrowck/borrowck-closures-two-mut.rs, with the first closure's last use before the second is made.
void good_closures_writing_one_capture_one_after_another() {
  int x = 3;
  auto c1 = [&x] { x = 4; };
  c1();
  auto c2 = [&x] { cf::write(x); };
  c2();
  sink(x);
}

// case: bad write_through_box_while_shared
// borrowck/borrowck-lend-flow.rs (pre_freeze)
void bad_write_through_box_while_shared() {
  auto v = toy::box<int>::make(3);
  const toy::box<int> &w = v;
  cf::write(*v); // expect: reloco-borrow @a
  sink(*w);      // expect: reloco-borrow @a
}

// case: good write_through_box_before_shared
// borrowck/borrowck-lend-flow.rs (post_freeze)
void good_write_through_box_before_shared() {
  auto v = toy::box<int>::make(3);
  cf::write(*v);
  const toy::box<int> &w = v;
  sink(*w);
}

// case: bad borrow_on_one_branch_then_write
// borrowck/borrowck-lend-flow-if.rs (pre_freeze_cond)
void bad_borrow_on_one_branch_then_write() {
  auto u = toy::box<int>::make(0);
  auto v = toy::box<int>::make(3);
  const toy::box<int> *w = &u;
  if (cf::cond())
    w = &v;
  cf::write(*v);                                                // expect: reloco-borrow @a
  RULES_UNSAFE("w points to u or v, alive here") { sink(**w); } // expect: reloco-borrow @a
}

// case: good write_on_the_other_branch
// borrowck/borrowck-lend-flow-if.rs (pre_freeze_else)
void good_write_on_the_other_branch() {
  auto u = toy::box<int>::make(0);
  auto v = toy::box<int>::make(3);
  const toy::box<int> *w = &u;
  if (cf::cond())
    w = &v;
  else
    cf::write(*v);
  RULES_UNSAFE("w points to u or v, alive here") { sink(**w); }
}

// case: bad mutable_pointers_collected_then_written
// borrowck/borrowck-mut-borrow-linear-errors.rs: Rust rejects collecting `&mut x` again in each iteration (E0499).
// The port writes through one of them while the vector still holds the others.
void bad_mutable_pointers_collected_then_written() {
  int x = 1;
  toy::vec<int *> addr;
  for (int i = 0; i < 3; ++i)
    addr.push(&x);
  int &y = x;                                                                  // expect: reloco-borrow @a
  y = 2;                                                                       // expect: reloco-borrow @a
  RULES_UNSAFE("reads through a pointer the vector holds") { sink(*addr[0]); } // expect: reloco-borrow @a
}

// case: good same_field_borrowed_twice_only_read
// borrowck/borrowck-reborrow-from-mut.rs, borrowck/borrowck-borrow-from-stack-variable.rs (twice_mut_imm,
// twice_imm_mut, mut_and_base_imm): Rust rejects the second borrow of a `&mut`; nothing here writes through any of
// them, so all three are shared borrows (rule B1 derives mutability from writes).
void good_same_field_borrowed_twice_only_read(cf::foo &foo) {
  cf::bar &bar1 = foo.bar1;
  const cf::bar &bar2 = foo.bar1;
  const cf::foo &whole = foo;
  sink(bar1.int1 + bar2.int1 + whole.bar2.int2);
}

// case: bad same_field_written_through_one_read_through_other
// borrowck/borrowck-reborrow-from-mut.rs (borrow_same_field_twice_imm_mut), with the write it implies.
void bad_same_field_written_through_one_read_through_other(cf::foo &foo) {
  const cf::bar &bar1 = foo.bar1;
  cf::bar &bar2 = foo.bar1; // expect: reloco-borrow @a
  bar2.int1 = 5;            // expect: reloco-borrow @a
  sink(bar1.int1);          // expect: reloco-borrow @a
}

// case: bad field_written_while_base_borrowed
// borrowck/borrowck-reborrow-from-mut.rs (borrow_mut_and_base_imm), with the write.
void bad_field_written_while_base_borrowed(cf::foo &foo) {
  int &int1 = foo.bar1.int1;
  const cf::bar &base = foo.bar1; // expect: reloco-borrow @a
  int1 = 7;                       // expect: reloco-borrow @a
  sink(base.int2);                // expect: reloco-borrow @a
}

// case: good different_fields_borrowed_mutably
// borrowck/borrowck-reborrow-from-mut.rs (borrow_both_mut), borrowck/borrowck-borrow-from-stack-variable.rs
void good_different_fields_borrowed_mutably(cf::foo &foo) {
  cf::bar &bar1 = foo.bar1;
  cf::bar &bar2 = foo.bar2;
  bar1.int1 = 1;
  bar2.int1 = 2;
  sink(bar1.int1 + bar2.int1);
}

// case: bad shared_argument_then_mutating_argument
// borrowck/borrowck-bad-nested-calls-free.rs
namespace cf {
inline int rewrite(toy::box<int> &v) {
  v = toy::box<int>::make(22);
  return *v;
}
inline int add(const int &v, int w) { return v + w; }
} // namespace cf
void bad_shared_argument_then_mutating_argument() {
  auto a = toy::box<int>::make(1);
  sink(cf::add(*a, cf::rewrite(a))); // expect: reloco-borrow
}

// case: good borrow_through_nested_fields
// borrowck/borrowck-uniq-via-lend.rs (local, local_rec, local_recs, aliased_imm, aliased_other)
namespace cf {
struct h {
  toy::box<int> h = toy::box<int>::make(3);
};
struct g {
  h g;
};
struct f {
  g f;
};
} // namespace cf
void good_borrow_through_nested_fields() {
  cf::f v;
  cf::read(*v.f.g.h);
  auto w = toy::box<int>::make(4);
  toy::box<int> &x = w;
  cf::read(*v.f.g.h);
  cf::write(*x);
}

// case: bad reassigned_mutable_borrow_then_write
// borrowck/borrowck-uniq-via-lend.rs (aliased_other_reassign), with the write.
void bad_reassigned_mutable_borrow_then_write() {
  auto v = toy::box<int>::make(3);
  auto w = toy::box<int>::make(4);
  toy::box<int> *x = &w;
  x = &v;
  const int &r = *v;                                     // expect: reloco-borrow @a
  RULES_UNSAFE("x points to v, alive here") { **x = 5; } // expect: reloco-borrow @a
  cf::read(r);                                           // expect: reloco-borrow @a
}

// case: good field_reborrowed_through_a_reference_then_sibling_written
// NLL: `let a = &(*r).a; (*r).b = 1; use(a)`: the loan is of (*r).a, which writing (*r).b does not touch.
void good_field_reborrowed_through_a_reference_then_sibling_written(cf::bar &p) {
  cf::bar &whole = p;
  const int &a = whole.int1;
  whole.int2 = 1;
  sink(a);
}

// case: bad whole_reborrowed_through_a_reference_then_field_written
void bad_whole_reborrowed_through_a_reference_then_field_written(cf::bar &p) {
  cf::bar &whole = p;
  const cf::bar &again = whole; // expect: reloco-borrow @a
  whole.int2 = 1;               // expect: reloco-borrow @a
  sink(again.int1);             // expect: reloco-borrow @a
}

// case: good object_keeping_a_shared_field_reborrow_written_while_a_sibling_is_borrowed
// `let c = &(*state).a; let mut k = Keeper { c }; let b = &(*state).b; k.bump(); use(b)`: the keeper holds
// (*state).a shared, so writing through the keeper writes neither (*state).a nor (*state).b.
namespace cf {
struct keeper {
  explicit keeper(const int &c [[clang::lifetimebound]]) : c_(&c) {}
  int bump() { return ++n_; }

private:
  const int *c_;
  int n_ = 0;
};
inline keeper &keep(keeper &room [[clang::lifetimebound]], const int &c [[clang::lifetimebound]]) {
  room = keeper(c);
  return room;
}
} // namespace cf
void good_object_keeping_a_shared_field_reborrow_written_while_a_sibling_is_borrowed(cf::bar &p, cf::keeper &room) {
  cf::bar &state = p;
  const int &context = state.int1;
  cf::keeper &k = cf::keep(room, context);
  const int &b = state.int2;
  sink(k.bump());
  sink(b);
}
