// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of writes through a `&mut` reached through a shared reference (rust-lang/rust, tests/ui/borrowck;
// MIT or Apache-2.0). Each case names the upstream test it comes from. A C++ reference member does not take on the
// constness of the object it is in: `s.pointer += 1` compiles for a `const S &s`. Rust rejects it: everyone who
// shares `&S` reaches the same `&mut isize`, so writing through it would let aliased references write the same value
// (E0594, E0596). `&'a mut isize` is a reference member `int &`.
//
// Not ported:
// - writes through a reference that is itself `&T` (borrowck-closures-mut-of-imm.rs): `const` rejects them at
//   compile time.
//
// Rust:      E0594, E0596.
// Prevents:  two holders of shared access writing one value through a `&mut` they both reach.
// Derived:   see rules B1 and A4.

// checks: reloco-borrow

#include "rules.hpp"

#include <utility>

using rules::sink;

namespace ws {
// borrowck/borrowck-assign-to-andmut-in-aliasable-loc.rs: `struct S<'a> { pointer: &'a mut isize }`
struct s {
  int &pointer;
};
inline void f1(int &x) { x += 1; }
} // namespace ws

// case: bad write_through_mutable_reference_behind_shared
// borrowck/borrowck-assign-to-andmut-in-aliasable-loc.rs (a): `fn a(s: &S) { *s.pointer += 1; }` (E0594).
void bad_write_through_mutable_reference_behind_shared(const ws::s &s) {
  s.pointer += 1; // expect: reloco-borrow
}

// case: good write_through_mutable_reference_behind_mutable
// borrowck/borrowck-assign-to-andmut-in-aliasable-loc.rs (b): `fn b(s: &mut S) { *s.pointer += 1; }`
void good_write_through_mutable_reference_behind_mutable(ws::s &s) { s.pointer += 1; }

// case: bad write_through_mutable_reference_behind_shared_twice
// borrowck/borrowck-assign-to-andmut-in-aliasable-loc.rs (c): `fn c(s: & &mut S)`: the outer reference is shared.
namespace ws {
// `&mut S` as a value: a holder of the reference.
struct s_mut {
  s &inner;
};
} // namespace ws
void bad_write_through_mutable_reference_behind_shared_twice(const ws::s_mut &h) {
  h.inner.pointer += 1; // expect: reloco-borrow
}

// case: bad lend_mutable_reference_behind_shared
// borrowck/mutable-borrow-behind-reference-61623.rs: `f1(x.1)` with `x: &((), &mut ())` (E0596).
void bad_lend_mutable_reference_behind_shared(const std::pair<int, int &> &x) {
  ws::f1(x.second); // expect: reloco-borrow
}
