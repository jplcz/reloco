// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of user type annotations that require `'static` (rust-lang/rust, tests/ui/nll/user-annotations and
// tests/ui/nll; MIT or Apache-2.0). Each case names the upstream test it comes from. `SomeStruct::<&'static u32>`,
// `a.method::<&'static u32>(..)` and `let x: &'static u32 = ..` all require what they are given to live for the
// whole program; a parameter annotated `reloco_require_static` requires the same of its argument and of whatever
// the argument borrows. A struct or enum variant carrying `&'a u32` is a class with a `toy::ref<unsigned>` member.
//
// Not ported:
// - the variants naming a caller's lifetime (`SomeStruct::<&'a u32>` with `'a` a parameter's lifetime): a C++ type
//   argument cannot name a lifetime; RELOCO_LT names a signature's borrows, which closure_upvar and
//   does_not_live_long_enough cover.
// - temporaries of a block's tail expression dropped after the block's locals (issue-54556-used-vs-unused-tails.rs)
//   and `if let` blocks that yield a reference (let_underscore_temporary.rs): C++ destroys a temporary at the end
//   of its full-expression, and a block yields no value.
// - a reborrow of a `&'static mut` parameter captured by a closure (issue-42574-diagnostic-in-nested-closure.rs): a
//   C++ lambda capturing a reference by reference captures its referent.
// - invariance of `Cell<(A, A)>` (var-appears-twice.rs) and opaque `impl Fn` types capturing their argument's
//   lifetime (rpit-fn-argument-drop-liveness.rs): C++ types carry no lifetimes to unify.
//
// Rust:      E0597.
// Prevents:  a borrow of a local given where the program may keep it after the local's scope ends.
// Derived:   see rule O1 and the `'static` parameters of rule D4.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace ua {
template <typename T> void require_static(T v [[clang::annotate("reloco_require_static")]]) { (void)v; }
// `struct SomeStruct<T>(T)` at `T = &'static u32`: built only from a value that lives for the whole program.
struct some_struct {
  toy::ref<unsigned> t;
};
inline some_struct make_static(const unsigned &t [[clang::annotate("reloco_require_static")]]) {
  return some_struct{toy::ref<unsigned>(t)};
}
inline some_struct make_any(const unsigned &t [[clang::lifetimebound]]) { return some_struct{toy::ref<unsigned>(t)}; }
// `enum SomeEnum<T> { SomeVariant(T), SomeOtherVariant }`
struct some_enum {
  bool has = false;
  toy::ref<unsigned> v;
};
// `trait Bazoom<T> { fn method<U>(&self, arg: T, arg2: U) }` with `U = &'static u32`.
struct bazoom {
  int a = 22;
  void method_static(int b, const unsigned &arg2 [[clang::annotate("reloco_require_static")]]) const {
    sink(a + b + static_cast<int>(arg2));
  }
  void method(int b, const unsigned &arg2) const { sink(a + b + static_cast<int>(arg2)); }
};
inline const unsigned forever = 66;
} // namespace ua

// case: good tuple_struct_call_any_lifetime
// nll/user-annotations/adt-tuple-struct-calls.rs (no_annot, annot_underscore, annot_reference_any_lifetime)
void good_tuple_struct_call_any_lifetime() {
  const unsigned c = 66;
  ua::some_struct f = ua::make_any(c);
  sink(static_cast<int>(f.t.get()));
}

// case: bad tuple_struct_call_static_lifetime
// nll/user-annotations/adt-tuple-struct-calls.rs, adt-tuple-struct.rs (annot_reference_static_lifetime):
// `SomeStruct::<&'static u32>(&c)`.
void bad_tuple_struct_call_static_lifetime() {
  const unsigned c = 66;
  ua::some_struct f = ua::make_static(c); // expect: reloco-borrow
  sink(static_cast<int>(f.t.get()));
}

// case: good tuple_struct_call_static_value
// nll/user-annotations/adt-tuple-struct-calls.rs, given a value that lives for the whole program.
void good_tuple_struct_call_static_value() {
  ua::some_struct f = ua::make_static(ua::forever);
  sink(static_cast<int>(f.t.get()));
}

// case: bad brace_struct_ascribed_static
// nll/user-annotations/adt-brace-structs.rs, adt-brace-enums.rs, adt-tuple-enums.rs (annot_reference_static_lifetime):
// `SomeEnum::SomeVariant::<&'static u32> { t: &c }`.
void bad_brace_struct_ascribed_static() {
  const unsigned c = 66;
  ua::some_enum e{true, toy::ref<unsigned>(c)}; // expect: reloco-borrow @a
  ua::require_static(e.v);                      // expect: reloco-borrow @a
}

// case: good nullary_variant_ascribed_static
// nll/user-annotations/adt-nullary-enums.rs: `SomeEnum::SomeOtherVariant::<&'static u32>` borrows nothing, while
// `SomeVariant(&c)` beside it still must be `'static`.
void good_nullary_variant_ascribed_static() {
  ua::some_enum e;
  ua::require_static(e.v);
}

// case: bad nullary_enum_other_variant_static
// nll/user-annotations/adt-nullary-enums.rs (assignment_to_other): `let x = SomeOtherVariant::<&'static u32>;
// x = SomeVariant(&c)` (E0597).
void bad_nullary_enum_other_variant_static() {
  const unsigned c = 66;
  ua::some_enum x;
  x = ua::some_enum{true, toy::ref<unsigned>(c)}; // expect: reloco-borrow @a
  ua::require_static(x);                          // expect: reloco-borrow @a
}

// case: good method_call_any_lifetime
// nll/user-annotations/method-call.rs (no_annot, annot_reference_any_lifetime)
void good_method_call_any_lifetime() {
  ua::bazoom a;
  const int b = 44;
  const unsigned c = 66;
  a.method(b, c);
}

// case: bad method_call_static_lifetime
// nll/user-annotations/method-call.rs, method-ufcs-1.rs, method-ufcs-2.rs, method-ufcs-3.rs,
// method-ufcs-inherent-2.rs ... -inherent-4.rs (annot_reference_static_lifetime): `a.method::<&'static u32>(b, &c)`
// and `<_ as Bazoom<_>>::method::<&'static u32>(&a, b, &c)`.
void bad_method_call_static_lifetime() {
  ua::bazoom a;
  const int b = 44;
  const unsigned c = 66;
  a.method_static(b, c); // expect: reloco-borrow
}

// case: bad method_call_static_lifetime_in_closure
// nll/user-annotations/method-call.rs (annot_reference_named_lifetime_in_closure), at `'static`: the local is the
// closure's own.
void bad_method_call_static_lifetime_in_closure() {
  ua::bazoom a;
  const int b = 44;
  auto closure = [&a, b] {
    const unsigned c = 66;
    a.method_static(b, c); // expect: reloco-borrow
  };
  closure();
}

// case: bad tuple_struct_pattern_static
// nll/user-annotations/pattern_substs_on_tuple_struct.rs, pattern_substs_on_tuple_enum_variant.rs,
// pattern_substs_on_brace_enum_variant.rs: `let Foo::<'static>(..) = foo` with `foo` borrowing a local.
void bad_tuple_struct_pattern_static() {
  const unsigned y = 22;
  const ua::some_struct foo{toy::ref<unsigned>(y)}; // expect: reloco-borrow @a
  ua::require_static(foo);                          // expect: reloco-borrow @a
}

// case: bad nested_closure_local_ascribed_static
// nll/nested-bodies-in-dead-code.rs: `let p: &'static u32 = &temp;` in a closure inside a closure, never called.
void bad_nested_closure_local_ascribed_static() {
  auto outer = [] {
    auto inner = [] {
      const unsigned temp = 1;
      ua::require_static(toy::ref<unsigned>(temp)); // expect: reloco-borrow
    };
    (void)inner;
  };
  (void)outer;
}
