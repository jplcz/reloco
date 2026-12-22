// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's E0515 UI tests ("cannot return reference to local variable / temporary value"; rust-lang/rust,
// tests/ui/borrowck and tests/ui/nll; MIT or Apache-2.0): a function's result refers to a local or a temporary that
// the function drops before returning. `&'a T` as a value is `toy::ref<T>`, `Vec<T>` is `toy::vec<T>`, `&[T]` is
// `toy::span<T>`.
//
// Not ported, as C++ has no counterpart:
// - a closure whose signature Rust infers from its first call (issue-48697.rs: `let f = &|y| y; f(&z); f(x)`): a
//   C++ lambda's parameter types are written, and `f(x)` returns `x`.
// - `format_args!`, coroutines and iterator adaptors (cannot-return-ref-to-temporary-format-args.rs,
//   issue-55850.rs, cannot-return-ref-to-fn-param-in-filter-map.rs, return-local-binding-from-desugaring.rs).
//
// Rust:      E0515; a returned borrow must outlive the function.
// Prevents:  a caller reading a dead stack slot.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <cstddef>

using rules::sink;

namespace e515 {
struct one {
  unsigned a;
};
// `fn gimme(x: &(u32,)) -> &u32 { &x.0 }`
inline const unsigned &gimme(const one &x [[clang::lifetimebound]]) { return x.a; }
struct Foo {
  long x;
};
inline Foo id(Foo f) { return f; }
// `struct Test<'a> { s: &'a String }`
struct Test {
  toy::ref<int> s;
};
} // namespace e515

// case: bad issue_46471
// borrowck/issue-46471.rs (and promote-ref-mut-in-let-issue-46557.rs, issue-47470.rs): `let x = 0; &x`
namespace e515 {
inline const unsigned &local_ref() {
  const unsigned x = 0;
  return x; // expect: reloco-borrow
}
} // namespace e515
void bad_issue_46471() { sink(e515::local_ref()); }

// case: bad borrowed_universal_error_2
// nll/borrowed-universal-error-2.rs: a local returned where the signature promises the parameter's lifetime.
namespace e515 {
inline const unsigned &universal_2(const one &x [[clang::lifetimebound]]) {
  (void)x;
  const unsigned v = 22;
  return v; // expect: reloco-borrow
}
} // namespace e515
void bad_borrowed_universal_error_2() {
  const e515::one o{1};
  sink(e515::universal_2(o));
}

// case: bad local_returned_from_method_shadowing_parameter
// nll/issue-52534-1.rs (Test::bar, foo, foobar): `fn bar(&self, x: &u32) -> &u32 { let x = 22; &x }`, a local that
// shadows the parameter the result was elided to.
namespace e515 {
struct test52534 {
  const unsigned &bar(const unsigned &x [[clang::lifetimebound]]) const {
    (void)x;
    const unsigned y = 22;
    return y; // expect: reloco-borrow
  }
};
} // namespace e515
void bad_local_returned_from_method_shadowing_parameter() {
  const e515::test52534 t;
  const unsigned x = 1;
  sink(t.bar(x));
}

// case: bad reference_to_local_wrapped_and_returned
// nll/issue-52534-1.rs (baz): `&&x`, a reference to a temporary holding a reference to the local.
namespace e515 {
inline toy::ref<unsigned> wrapped_local(const unsigned &x) {
  (void)x;
  const unsigned y = 22;
  return toy::ref<unsigned>(y); // expect: reloco-borrow
}
} // namespace e515
void bad_reference_to_local_wrapped_and_returned() {
  const unsigned x = 1;
  sink(e515::wrapped_local(x).get());
}

// case: bad borrowed_universal_error
// nll/borrowed-universal-error.rs: `gimme(&(v,))` returns a reference into a temporary tuple.
namespace e515 {
inline const unsigned &universal(const one &x [[clang::lifetimebound]]) {
  (void)x;
  const unsigned v = 22;
  return gimme(one{v}); // expect: reloco-borrow
}
} // namespace e515
void bad_borrowed_universal_error() {
  const e515::one o{1};
  sink(e515::universal(o));
}

// case: good borrowed_universal_error_fixed
// The fix: return what the parameter refers to.
namespace e515 {
inline const unsigned &universal_fixed(const one &x [[clang::lifetimebound]]) { return gimme(x); }
} // namespace e515
void good_borrowed_universal_error_fixed() {
  const e515::one o{1};
  sink(e515::universal_fixed(o));
}

// case: bad borrowck_borrow_from_temporary
// borrowck/borrowck-borrow-from-temporary.rs: `let &Foo(ref x) = &id(Foo(3)); x`, a field of a temporary that the
// reference binding keeps alive only until the function returns.
namespace e515 {
inline const long &from_temporary() {
  const Foo &f = id(Foo{3}); // expect: reloco-borrow @a
  return f.x;                // expect: reloco-borrow @a
}
} // namespace e515
void bad_borrowck_borrow_from_temporary() { sink(e515::from_temporary()); }

// case: bad borrowck_vec_pattern_element_loan
// borrowck/borrowck-vec-pattern-element-loan.rs: a subslice of a local vector returned.
namespace e515 {
inline toy::span<int> tail_of_local() {
  toy::vec<int> vec;
  vec.push(1);
  vec.push(2);
  const toy::span<int> tail(vec); // expect: reloco-borrow @a
  return tail;                    // expect: reloco-borrow @a
}
} // namespace e515
void bad_borrowck_vec_pattern_element_loan() { sink(static_cast<long>(e515::tail_of_local().size())); }

// case: bad borrowck_vec_pattern_tail_element_loan
// borrowck/borrowck-vec-pattern-tail-element-loan.rs: an element of a local vector, reached through a slice of it.
namespace e515 {
inline int &element_of_local() {
  toy::vec<int> vec;
  vec.push(1);
  vec.push(2);
  const toy::span<int> tail(vec); // expect: reloco-borrow @a
  return tail[1];                 // expect: reloco-borrow @a
}
} // namespace e515
void bad_borrowck_vec_pattern_tail_element_loan() { sink(e515::element_of_local()); }

// case: bad issue_30438_a
// nll/issue-30438-a.rs and -b.rs: `Index::index` returning `&Test { s: &self.s }`, a reference to a temporary.
namespace e515 {
struct indexed {
  Test t;
  const Test &operator[](std::size_t) const {
    const Test made{t.s};
    return made; // expect: reloco-borrow
  }
};
} // namespace e515
void bad_issue_30438_a() {
  const int s = 1;
  const e515::indexed test{e515::Test{s}};
  sink(test[0].s.get());
}

// case: good issue_30438_a_fixed
// The fix: hand out the object's own field.
namespace e515 {
struct indexed_fixed {
  Test t;
  const Test &operator[](std::size_t) const [[clang::lifetimebound]] { return t; }
};
} // namespace e515
void good_issue_30438_a_fixed() {
  const int s = 1;
  const e515::indexed_fixed test{e515::Test{s}};
  sink(test[0].s.get());
}

// case: bad issue_30438_c
// nll/issue-30438-c.rs: `let x = Test { s: "this cannot last" }; &x`
namespace e515 {
inline const Test &silly(const Test &s [[clang::lifetimebound]]) {
  (void)s;
  static const int forever = 0;
  const Test x{forever};
  return x; // expect: reloco-borrow
}
} // namespace e515
void bad_issue_30438_c() {
  const int i = 1;
  const e515::Test orig{i};
  sink(e515::silly(orig).s.get());
}
