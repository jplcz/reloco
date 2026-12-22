// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// More of rustc's borrow-conflict tests: through virtual calls, of tuple fields, inside closure bodies, in branch
// conditions, and of a guard kept by a loop or `if` condition (rust-lang/rust, tests/ui/borrowck and tests/ui/nll;
// MIT or Apache-2.0). Each case names the upstream test it comes from. A `dyn Trait` method is a virtual member
// function: `&self` is `const`, `&mut self` is not, and its unseen body is taken at its signature. A tuple is
// `std::pair`. `&mut T` is `T &` written through (rule B1).
//
// Not ported:
// - enum variants matched twice (borrowck-anon-fields-variant.rs): C++ has no pattern matching; std::variant's
//   `get` is a call that borrows the whole variant, as same_tuple_field_lent_twice.
// - `impl Iterator + 'a` results whose captured lifetimes decide liveness (rpit-iterator-item-lifetime-liveness.rs):
//   C++ return types carry no lifetimes; a lifetimebound accessor borrows the object, as RELOCO_LT names otherwise.
//
// Rust:      E0499, E0502, E0503.
// Prevents:  a write to an object while a borrow it handed out is still in use.
// Derived:   see rules B1 and B2.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace cm {
inline void use_mut(int &x) { x += 1; }
inline void use_ref(const int &x) { sink(x); }
} // namespace cm

// case: bad shared_borrow_while_lent
// borrowck/borrowck-report-with-custom-diagnostic.rs (main)
void bad_shared_borrow_while_lent() {
  int x = 1;
  int &y = x;       // expect: reloco-borrow @a
  const int &z = x; // expect: reloco-borrow @a
  cm::use_ref(z);
  cm::use_mut(y); // expect: reloco-borrow @a
}

// case: bad lent_while_shared_in_branch
// borrowck/borrowck-report-with-custom-diagnostic.rs (foo)
void bad_lent_while_shared_in_branch(bool c) {
  if (c) {
    int x = 1;
    const int &y = x; // expect: reloco-borrow @a
    int &z = x;       // expect: reloco-borrow @a
    cm::use_mut(z);   // expect: reloco-borrow @a
    cm::use_ref(y);   // expect: reloco-borrow @a
  }
}

// case: bad lent_twice_in_closure_body
// borrowck/borrowck-report-with-custom-diagnostic.rs (bar): inside a closure that is never called.
void bad_lent_twice_in_closure_body() {
  auto c = [] {
    int x = 1;
    int &y = x;     // expect: reloco-borrow @a
    int &z = x;     // expect: reloco-borrow @a
    cm::use_mut(z); // expect: reloco-borrow @a
    cm::use_mut(y); // expect: reloco-borrow @a
  };
  (void)c;
}

namespace cm_obj {
// borrowck/borrowck-object-lifetime.rs: `trait Foo { fn borrowed(&self) -> &(); fn mut_borrowed(&mut self) -> &(); }`
struct foo {
  virtual ~foo() = default;
  virtual const int &borrowed() const [[clang::lifetimebound]] = 0;
  virtual const int &mut_borrowed() [[clang::lifetimebound]] = 0;
};
} // namespace cm_obj

// case: good virtual_shared_receiver_twice
// borrowck/borrowck-object-lifetime.rs (borrowed_receiver, imm_owned_receiver)
void good_virtual_shared_receiver_twice(const cm_obj::foo &x) {
  const int &y = x.borrowed();
  const int &z = x.borrowed();
  cm::use_ref(z);
  cm::use_ref(y);
}

// case: bad virtual_mutable_receiver_while_borrowed
// borrowck/borrowck-object-lifetime.rs (mut_borrowed_receiver): `x.mut_borrowed()` takes `&mut self` while `y`
// from `x.borrowed()` is used (E0502).
void bad_virtual_mutable_receiver_while_borrowed(cm_obj::foo &x) {
  const int &y = x.borrowed();     // expect: reloco-borrow @a
  const int &z = x.mut_borrowed(); // expect: reloco-borrow @a
  cm::use_ref(z);
  cm::use_ref(y); // expect: reloco-borrow @a
}

// case: bad box_lent_while_object_borrowed
// borrowck/borrowck-object-lifetime.rs (mut_owned_receiver): `&mut x` of the box while `y` from `x.borrowed()` is
// used (E0502).
void bad_box_lent_while_object_borrowed(toy::box<cm_obj::foo> x) {
  const int &y = (*x).borrowed(); // expect: reloco-borrow @a
  toy::box<cm_obj::foo> &z = x;   // expect: reloco-borrow @a
  z.reset();                      // expect: reloco-borrow @a
  cm::use_ref(y);                 // expect: reloco-borrow @a
}

// case: bad same_tuple_field_lent_twice
// borrowck/borrowck-anon-fields-tuple.rs (same_variant)
void bad_same_tuple_field_lent_twice() {
  std::pair<int, int> y{1, 2};
  int &a = y.first; // expect: reloco-borrow @a
  int &b = y.first; // expect: reloco-borrow @a
  cm::use_mut(b);   // expect: reloco-borrow @a
  cm::use_mut(a);   // expect: reloco-borrow @a
}

// case: good distinct_tuple_fields_lent
// borrowck/borrowck-anon-fields-tuple.rs (distinct_variant)
void good_distinct_tuple_fields_lent() {
  std::pair<int, int> y{1, 2};
  int &a = y.first;
  int &b = y.second;
  cm::use_mut(a);
  cm::use_mut(b);
}

namespace cm_guard {
// borrowck/already-borrowed-as-mutable-if-let-133941.rs: `fn f(&mut self) -> Option<Bar<'_>>`, `Bar` with `Drop`.
struct foo;
struct bar {
  foo &owner;
  ~bar() { sink(1); }
  explicit operator bool() const { return false; }
};
struct foo {
  int n = 0;
  bar f() [[clang::lifetimebound]] {
    n += 1;
    return bar{*this};
  }
  void g() { n += 1; }
};
} // namespace cm_guard

// case: bad loop_condition_guard_kept_in_body
// borrowck/already-borrowed-as-mutable-if-let-133941.rs: `while let Some(_x) = foo.f() { foo.g(); }`: the guard
// the condition binds lives through the body (E0499).
void bad_loop_condition_guard_kept_in_body() {
  cm_guard::foo foo;
  while (cm_guard::bar x = foo.f()) // expect: reloco-borrow @a
    foo.g();                        // expect: reloco-borrow @a
}

// case: bad if_condition_guard_kept_in_body
// borrowck/already-borrowed-as-mutable-if-let-133941.rs: `if let Some(_x) = foo.f() { foo.g(); }`
void bad_if_condition_guard_kept_in_body() {
  cm_guard::foo foo;
  if (cm_guard::bar x = foo.f()) // expect: reloco-borrow @a
    foo.g();                     // expect: reloco-borrow @a
}

// case: good if_condition_temporary_ends_before_body
// borrowck/already-borrowed-as-mutable-if-let-133941.rs: `if let Some(_) = foo.f()` binds nothing. Its C++ form,
// a condition that tests a temporary, destroys the temporary at the end of the condition, before the body runs, so
// nothing is kept (Rust's suggested `matches!`).
void good_if_condition_temporary_ends_before_body() {
  cm_guard::foo foo;
  if (foo.f())
    foo.g();
  while (foo.f())
    foo.g();
}

// case: bad read_lent_field_in_condition
// nll/match-cfg-fake-edges2.rs: `let r = &mut y.1; match y { (false, true) => {} (true, _) => drop(r), .. }`:
// testing `y.1` while `r`, used on a later branch, is alive (E0503).
void bad_read_lent_field_in_condition(std::pair<bool, bool> &y) {
  bool &r = y.second;         // expect: reloco-borrow @a
  if (!y.first && y.second) { // expect: reloco-borrow @a
  } else if (y.first) {
    r = false; // expect: reloco-borrow @a
  }
}

// case: good read_lent_field_after_its_last_use
// nll/match-cfg-fake-edges2.rs, with the arm that uses `r` tested first.
void good_read_lent_field_after_its_last_use(std::pair<bool, bool> &y) {
  bool &r = y.second;
  if (y.first) {
    r = false;
  } else if (y.second) {
    sink(true);
  }
}

namespace cm_dl {
// borrowck/borrowck-describe-lvalue.rs: `impl Foo { fn x(&mut self) -> &mut u32 { &mut self.x } }`
struct foo {
  int x_ = 22;
  int &x() [[clang::lifetimebound]] { return x_; }
};
struct f2 {
  int x = 1;
  int y = 2;
};
struct s {
  f2 x;
  std::pair<int, int> y{999, 998};
};
} // namespace cm_dl

// case: bad field_read_while_accessor_lent_it
// borrowck/borrowck-describe-lvalue.rs: `let x = f.x(); f.x;` while `x` is used (E0503): the accessor borrowed all
// of `f`.
void bad_field_read_while_accessor_lent_it() {
  cm_dl::foo f;
  int &x = f.x(); // expect: reloco-borrow @a
  sink(f.x_);     // expect: reloco-borrow @a
  cm::use_mut(x); // expect: reloco-borrow @a
}

// case: bad boxed_field_read_while_accessor_lent_it
// borrowck/borrowck-describe-lvalue.rs: the same with `f: Box<Foo>`.
void bad_boxed_field_read_while_accessor_lent_it() {
  auto f = toy::box<cm_dl::foo>::make();
  int &x = (*f).x(); // expect: reloco-borrow @a
  sink((*f).x_);     // expect: reloco-borrow @a
  cm::use_mut(x);    // expect: reloco-borrow @a
}

// case: bad nested_field_read_while_struct_lent
// borrowck/borrowck-describe-lvalue.rs: `let x = &mut s; match s { S { y: (ref y0, _), .. } => .. }` and
// `S { x: F { y: ref x0, .. }, .. }` (E0502).
void bad_nested_field_read_while_struct_lent() {
  cm_dl::s s;
  cm_dl::s &x = s;           // expect: reloco-borrow @a
  const int &y0 = s.y.first; // expect: reloco-borrow @a
  const int &x0 = s.x.y;     // expect: reloco-borrow @a
  sink(y0 + x0);
  x.x.x = 3; // expect: reloco-borrow @a
}

// case: bad element_field_read_while_vector_lent
// borrowck/borrowck-describe-lvalue.rs: `let x = &mut v; v[0].y;` (E0503).
void bad_element_field_read_while_vector_lent() {
  toy::vec<cm_dl::f2> v;
  v.push(cm_dl::f2{});
  toy::vec<cm_dl::f2> &x = v; // expect: reloco-borrow @a
  sink(v[0].y);               // expect: reloco-borrow @a
  x.push(cm_dl::f2{});        // expect: reloco-borrow @a
}

// case: bad capture_lent_twice_in_closure_body
// borrowck/borrowck-describe-lvalue.rs: `|| { let y = &mut x; &mut x; *y = 1; }` on a capture (E0499).
void bad_capture_lent_twice_in_closure_body() {
  int x = 0;
  auto c = [&x] {
    int &y = x;     // expect: reloco-borrow @a
    int &z = x;     // expect: reloco-borrow @a
    cm::use_mut(z); // expect: reloco-borrow @a
    y = 1;          // expect: reloco-borrow @a
  };
  c();
}

// case: bad read_member_while_object_lent
// borrowck/two-phase-surprise-no-conflict.rs (demo): `let _mut_borrow = &mut *self; let _access = self.cx;` (E0503).
namespace cm_tp {
// borrowck/two-phase-surprise-no-conflict.rs: `struct SpanlessHash<'a> { cx: &'a Map, cx_mut: &'a mut Map }`.
struct body {
  int value = 0;
};
struct map {
  body b;
  const body &get(int) const [[clang::lifetimebound]] { return b; }
  void touch() { b.value += 1; }
};
struct spanless_hash {
  const map &cx;
  map &cx_mut;
  int n = 0;
  void touch_cx_mut() { cx_mut.touch(); }
  void hash_expr(const body &e) { n += e.value; }
  void demo() {
    spanless_hash &mut_borrow = *this; // expect: reloco-borrow @a
    const map &access = cx;            // expect: reloco-borrow @a
    mut_borrow.n += 1;                 // expect: reloco-borrow @a
    sink(access.b.value);
  }
  void hash_through_shared_member();
  void hash_through_mutable_member();
};
} // namespace cm_tp

void bad_read_member_while_object_lent() {
  cm_tp::map m;
  cm_tp::spanless_hash h{m, m};
  h.demo();
}

// case: good argument_reborrows_shared_reference_member
// borrowck/two-phase-surprise-no-conflict.rs (hash_expr): `self.hash_expr(&self.cx.body(eid).value)`: `self.cx`
// is a `&Map`, copied out, so the argument borrows the map, not `self`.
void cm_tp::spanless_hash::hash_through_shared_member() { hash_expr(cx.get(0)); }
void good_argument_reborrows_shared_reference_member() {
  cm_tp::map m;
  cm_tp::spanless_hash h{m, m};
  h.hash_through_shared_member();
}

// case: bad argument_reborrows_mutable_reference_member
// borrowck/two-phase-surprise-no-conflict.rs (hash_expr_mut): `self.hash_expr(&self.cx_mut.body(eid).value)`:
// `self.cx_mut` is a `&mut Map`, reborrowed through `self`, which the receiver lends mutably (E0502).
void cm_tp::spanless_hash::hash_through_mutable_member() {
  hash_expr(cx_mut.get(0)); // expect: reloco-borrow
}
void bad_argument_reborrows_mutable_reference_member() {
  cm_tp::map m;
  cm_tp::spanless_hash h{m, m};
  h.touch_cx_mut();
  h.hash_through_mutable_member();
}
