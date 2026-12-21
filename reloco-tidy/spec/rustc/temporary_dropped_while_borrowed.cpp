// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's E0716 UI tests ("temporary value dropped while borrowed"; rust-lang/rust, tests/ui/borrowck and
// tests/ui/nll; MIT or Apache-2.0): a borrow of a temporary, kept past the statement that drops it. A borrow kept
// for the program's lifetime (`&'static T`) is a parameter declared RELOCO_REQUIRE_STATIC. `&'a T` as a value is
// `toy::ref<T>`, `Vec<T>` is `toy::vec<T>`. rustc reports the temporary; reloco-tidy may report the later use, so
// both lines form one group.
//
// Not ported, as C++ has no counterpart: opaque `impl Trait` captures (alias-liveness/*.rs), `RefCell` guards
// (issue-36082.rs), trait-object `'static` bounds (issue-57265-return-type-wf-check.rs), async traits, and
// associated-type normalization (normalization-infer.rs).
//
// Rust:      E0716; a temporary lives until the end of its statement.
// Prevents:  reading a temporary through a reference after its full-expression ended.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

using rules::sink;

namespace e716 {
template <typename T> void require_static(T v [[clang::annotate("reloco_require_static")]]) { (void)v; }
template <typename T> T unpromotable(T t) { return t; }
struct AddFlags {
  unsigned long bits;
  const AddFlags &get() const [[clang::lifetimebound]] { return *this; }
};
inline AddFlags add_flags(unsigned long bits) { return AddFlags{bits}; }
// `fn arg(x: &AddFlags) -> &AddFlags { x }`
inline const AddFlags &arg(const AddFlags &x [[clang::lifetimebound]]) { return x; }
template <typename T> struct StackBox {
  T f;
};
// `struct Defer<'a> { x: &'a [&'a str] }` with a destructor that reads it.
struct Defer {
  toy::ref<toy::vec<int>> x;
  ~Defer() { sink(static_cast<long>(x.get().size())); }
};
inline Defer defer(const toy::vec<int> &x [[clang::lifetimebound]]) { return Defer{x}; }
inline toy::vec<int> make_vec() {
  toy::vec<int> v;
  v.push(1);
  return v;
}
inline int make_int(int v) { return v; }
} // namespace e716

// case: bad non_promotable_static_ref
// borrowck/non-promotable-static-ref.rs: `foo(&unpromotable(5u32))` with `fn foo(_: &'static u32)`.
void bad_non_promotable_static_ref() {
  e716::require_static(toy::ref<unsigned>(e716::unpromotable(5u))); // expect: reloco-borrow
}

// case: bad rvalue_borrow_scope_error_arg
// borrowck/rvalue-borrow-scope-error.rs: `let x1 = arg(&AddFlags(1));`, used later.
void bad_rvalue_borrow_scope_error_arg() {
  const e716::AddFlags &x1 = e716::arg(e716::add_flags(1)); // expect: reloco-borrow @a
  sink(static_cast<long>(x1.bits));                          // expect: reloco-borrow @a
}

// case: bad rvalue_borrow_scope_error_method
// borrowck/rvalue-borrow-scope-error.rs: `let x2 = AddFlags(1).get();`, used later.
void bad_rvalue_borrow_scope_error_method() {
  const e716::AddFlags &x2 = e716::add_flags(1).get(); // expect: reloco-borrow @a
  sink(static_cast<long>(x2.bits));                     // expect: reloco-borrow @a
}

// case: bad rvalue_borrow_scope_error_struct
// borrowck/rvalue-borrow-scope-error.rs: `let StackBox { f: x7 } = StackBox { f: AddFlags(1).get() };`
void bad_rvalue_borrow_scope_error_struct() {
  const e716::StackBox<toy::ref<e716::AddFlags>> b{e716::add_flags(1).get()}; // expect: reloco-borrow @a
  sink(static_cast<long>(b.f.get().bits));                                    // expect: reloco-borrow @a
}

// case: good rvalue_borrow_scope_fixed
// The fix rustc suggests: a `let` binding gives the value a name that lives long enough.
void good_rvalue_borrow_scope_fixed() {
  const e716::AddFlags flags = e716::add_flags(1);
  const e716::AddFlags &x1 = e716::arg(flags);
  const e716::AddFlags &x2 = flags.get();
  sink(static_cast<long>(x1.bits + x2.bits));
}

// case: good temporary_used_within_its_statement
// A borrow of a temporary used before the statement ends is fine.
void good_temporary_used_within_its_statement() { sink(static_cast<long>(e716::arg(e716::add_flags(1)).bits)); }

// case: bad borrowck_borrowed_uniq_rvalue_2
// borrowck/borrowck-borrowed-uniq-rvalue-2.rs: `let x = defer(&vec![...]);`, whose destructor reads the vector.
void bad_borrowck_borrowed_uniq_rvalue_2() {
  const e716::Defer x = e716::defer(e716::make_vec()); // expect: reloco-borrow @a
  sink(static_cast<long>(x.x.get().size()));          // expect: reloco-borrow @a
}

// case: bad sugg_mut_for_binding
// nll/sugg-mut-for-binding-issue-137486.rs: `ref_s = &mut String::from("world");`, read after the statement.
void bad_sugg_mut_for_binding() {
  const int s = 1;
  toy::ref<int> ref_s = s;
  ref_s = toy::ref<int>(e716::make_int(2)); // expect: reloco-borrow @a
  sink(ref_s.get());                        // expect: reloco-borrow @a
}
