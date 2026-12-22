// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of borrows through overloaded `Index`/`IndexMut` and call operators, and of assignments into a
// moved-from value (rust-lang/rust, tests/ui/borrowck; MIT or Apache-2.0). Each case names the upstream test it
// comes from. `Index::index` is a lifetimebound `operator[] const`, `IndexMut::index_mut` the non-const one,
// `Fn::call` an `operator() const`, `FnOnce::call_once` an `operator() &&`, and `Box<T>` is `toy::box<T>`.
//
// Not ported:
// - assigning through `Index` alone, calling an `FnMut` through an immutable binding, or `&mut` of an immutable
//   vector (borrowck-overloaded-index-ref-index.rs `s[2] = 20`, borrowck-overloaded-call.rs g,
//   cannot-borrow-index-output-mutably.rs, borrowck-mut-slice-of-imm-vec.rs): `const` rejects them at compile
//   time.
// - a field assigned in a tuple declared but never initialized (borrowck-partial-reinit-4.rs): C++ builds a class
//   member's value when the variable is declared.
//
// Rust:      E0382, E0499, E0502, E0506.
// Prevents:  a write to a container while a reference its index operator gave out is in use; a field written into
//            a value that was moved away.
// Derived:   see rules B1, B2 and M1.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace oo {
struct foo {
  int x = 1;
  int y = 2;
  const int &operator[](const int &z) const [[clang::lifetimebound]] { return z == 0 ? x : y; }
  int &operator[](const int &z) [[clang::lifetimebound]] { return z == 0 ? x : y; }
};
struct bar {
  foo f;
};
inline void use_mut(int &x) { x += 1; }
inline void use_ref(const int &x) { sink(x); }
} // namespace oo

// case: bad index_mut_then_index
// borrowck/borrowck-overloaded-index-autoderef.rs (test1): `&mut f[&s]` then `&f[&s]` (E0502).
void bad_index_mut_then_index(toy::box<oo::foo> f, int s) {
  int &p = (*f)[s];                                   // expect: reloco-borrow @a
  const int &q = static_cast<const oo::foo &>(*f)[s]; // expect: reloco-borrow @a
  oo::use_mut(p);                                     // expect: reloco-borrow @a
  oo::use_ref(q);
}

// case: bad index_mut_twice
// borrowck/borrowck-overloaded-index-autoderef.rs (test2, test3): `&mut f.foo[&s]` twice (E0499).
void bad_index_mut_twice(toy::box<oo::bar> f, int s) {
  int &p = (*f).f[s]; // expect: reloco-borrow @a
  int &q = (*f).f[s]; // expect: reloco-borrow @a
  oo::use_mut(q);     // expect: reloco-borrow @a
  oo::use_mut(p);     // expect: reloco-borrow @a
}

// case: good index_twice_shared
// borrowck/borrowck-overloaded-index-autoderef.rs (test4)
void good_index_twice_shared(toy::box<oo::bar> f, int s) {
  const oo::bar &b = *f;
  const int &p = b.f[s];
  const int &q = b.f[s];
  oo::use_ref(p);
  oo::use_ref(q);
}

// case: bad index_then_index_mut
// borrowck/borrowck-overloaded-index-autoderef.rs (test5): `&f.foo[&s]` then `&mut f.foo[&s]` (E0502).
void bad_index_then_index_mut(toy::box<oo::bar> f, int s) {
  const int &p = static_cast<const oo::foo &>((*f).f)[s]; // expect: reloco-borrow @a
  oo::use_mut((*f).f[s]);                                 // expect: reloco-borrow @a
  oo::use_ref(p);                                         // expect: reloco-borrow @a
}

// case: bad field_assigned_while_indexed
// borrowck/borrowck-overloaded-index-autoderef.rs (test6, test8): `f.foo = g` while `&f.foo[&s]` is used (E0506).
void bad_field_assigned_while_indexed(toy::box<oo::bar> f, oo::foo g, int s) {
  const int &p = static_cast<const oo::foo &>((*f).f)[s]; // expect: reloco-borrow @a
  (*f).f = g;                                             // expect: reloco-borrow @a
  oo::use_ref(p);                                         // expect: reloco-borrow @a
}

// case: bad box_assigned_while_indexed
// borrowck/borrowck-overloaded-index-autoderef.rs (test7, test9): `*f = g` while `&mut f.foo[&s]` is used (E0506).
void bad_box_assigned_while_indexed(toy::box<oo::bar> f, oo::bar g, int s) {
  int &p = (*f).f[s]; // expect: reloco-borrow @a
  *f = g;             // expect: reloco-borrow @a
  oo::use_mut(p);     // expect: reloco-borrow @a
}

// case: bad index_argument_lent
// borrowck/borrowck-overloaded-index-ref-index.rs: `f[&s] = 10` while `rs = &mut s` is still used (E0502).
void bad_index_argument_lent() {
  oo::foo f;
  int s = 0;
  int &rs = s; // expect: reloco-borrow @a
  f[s] = 10;   // expect: reloco-borrow @a
  rs = 1;      // expect: reloco-borrow @a
}

namespace oo_call {
// borrowck/borrowck-overloaded-call.rs: `impl Fn<(isize,)> for SFn`
struct sfn {
  int x = 1;
  int y = 2;
  int operator()(int z) const { return x * y * z; }
};
// `impl FnOnce<(String,)> for SFnOnce`
struct sfn_once {
  toy::box<int> x = toy::box<int>::make(5);
  int operator()(int z) && { return *x + z; }
};
inline void use_mut(sfn &s) { s.x += 1; }
} // namespace oo_call

// case: bad call_while_lent
// borrowck/borrowck-overloaded-call.rs (f): `s(3)` while `sp = &mut s` is still used (E0502).
void bad_call_while_lent() {
  oo_call::sfn s;
  oo_call::sfn &sp = s; // expect: reloco-borrow @a
  sink(s(3));           // expect: reloco-borrow @a
  oo_call::use_mut(sp); // expect: reloco-borrow @a
}

// case: bad call_once_twice
// borrowck/borrowck-overloaded-call.rs (h): an `FnOnce` called twice (E0382).
void bad_call_once_twice() {
  oo_call::sfn_once s;
  sink(std::move(s)(1));
  sink(std::move(s)(2)); // expect: reloco-borrow
}

namespace oo_reinit {
// borrowck/borrowck-partial-reinit-1.rs: `Test2 { b: Option<Test> }` with a destructor.
struct test2 {
  toy::box<int> b;
  test2() = default;
  explicit test2(toy::box<int> v) : b(std::move(v)) {}
  test2(test2 &&) = default;
  test2 &operator=(test2 &&) = default;
  ~test2() { sink(b.get() != nullptr); }
};
inline void drop(test2 t) { sink(t.b.get() != nullptr); }
} // namespace oo_reinit

// case: bad field_assigned_into_moved_value
// borrowck/borrowck-partial-reinit-1.rs, borrowck-partial-reinit-2.rs, nll/issue-21232-partial-init-and-use.rs:
// `t.b = Some(u)` after `t` moved (E0382).
void bad_field_assigned_into_moved_value() {
  oo_reinit::test2 t;
  auto u = toy::box<int>::make(1);
  oo_reinit::drop(std::move(t));
  t.b = std::move(u); // expect: reloco-borrow
}

// case: good whole_value_assigned_after_move
// borrowck/borrowck-partial-reinit-1.rs, assigning the whole value instead: a moved-from variable may be given a new
// value.
void good_whole_value_assigned_after_move() {
  oo_reinit::test2 t;
  oo_reinit::drop(std::move(t));
  t = oo_reinit::test2(toy::box<int>::make(1));
  sink(*t.b);
}
