// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of values whose destructor keeps a borrow alive to the end of their scope, and of a reborrow kept
// while its source is assigned (rust-lang/rust, tests/ui/nll and tests/ui/borrowck; MIT or Apache-2.0). Each case
// names the upstream test it comes from. A type with `impl Drop` is a class with a destructor; without
// `#[may_dangle]` its destructor may use every borrow it holds, so they last until it runs. `&mut T` is `T &`
// written through (rule B1), `String` is `toy::str`.
//
// Not ported:
// - `vecvec[0] += { vecvec = vec![]; 0 }` (issue-27868.rs): C++17 evaluates the right operand of a compound
//   assignment first, so the index is taken after the assignment.
// - a temporary given where a caller's named lifetime is required (issue-17545.rs): a C++ signature cannot name a
//   caller's lifetime.
//
// Rust:      E0506.
// Prevents:  a write to a value whose borrow a destructor still uses when the scope ends.
// Derived:   see rules B2 and O1.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace dk {
// `struct WrapMayNotDangle<T> { value: T }` with `impl Drop`.
struct wrap_ref {
  const int &value;
  ~wrap_ref() { sink(1); }
};
// `struct Wrap<'p> { p: &'p mut i32 }` whose destructor writes through `p`.
struct wrap_mut {
  int &p;
  ~wrap_mut() { p += 1; }
};
// `struct Foo<'p> { a: String, b: Wrap<'p> }`
struct foo {
  toy::str a;
  wrap_mut b;
};
inline void drop_str(toy::str s) { sink(s.size()); }
} // namespace dk

// case: bad write_while_destructor_holds_borrow
// nll/drop-no-may-dangle.rs: `p` borrows `v[0]` and has a destructor, so `v[0] += 1` before `p`'s scope ends
// conflicts on either branch and after it (E0506).
void bad_write_while_destructor_holds_borrow(bool c) {
  toy::vec<int> v;
  v.push(1);
  dk::wrap_ref p{v[0]}; // expect: reloco-borrow @a
  if (c)
    sink(p.value);
  else
    v[0] += 1; // expect: reloco-borrow @a
}

// case: good write_after_destructor_ran
// nll/drop-no-may-dangle.rs with `p` in a scope that ends before the write.
void good_write_after_destructor_ran() {
  toy::vec<int> v;
  v.push(1);
  {
    dk::wrap_ref p{v[0]};
    sink(p.value);
  }
  v[0] += 1;
}

// case: bad write_while_moved_out_part_still_destroyed
// nll/maybe-initialized-drop-with-uninitialized-fragments.rs: both fields of `foo` moved out, then `x = 1` while the
// `Wrap` holding `&mut x` is still to be destroyed. In C++ the moved-from `foo.b` still holds the reference and its
// destructor writes through it at the end of the scope.
void bad_write_while_moved_out_part_still_destroyed() {
  int x = 0;
  dk::foo foo{toy::str(3), dk::wrap_mut{x}}; // expect: reloco-borrow @a
  dk::drop_str(std::move(foo.a));
  x = 1; // expect: reloco-borrow @a
}

// case: bad assign_while_static_alias_reborrowed
// borrowck/borrowck-loan-of-static-data-issue-27616.rs: `let alias = s; let inner = &alias; *s = String::new();`
// while `inner` is used (E0506).
void bad_assign_while_static_alias_reborrowed(toy::str &s) {
  toy::str &alias = s;
  const toy::str &inner = alias; // expect: reloco-borrow @a
  s = toy::str(1);               // expect: reloco-borrow @a
  sink(inner.size());            // expect: reloco-borrow @a
}
