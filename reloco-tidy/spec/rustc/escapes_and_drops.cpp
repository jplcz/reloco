// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's tests of borrows escaping closures (E0521), of `'static` type ascriptions (E0597), of borrows a
// destructor may still use (E0713) and of moves in and around closures (E0382, E0505) (rust-lang/rust,
// tests/ui/borrowck and tests/ui/nll; MIT or Apache-2.0). Each case names the upstream test it comes from. `&'a T`
// as a value is `toy::ref<T>`, `Box<T>` is `toy::box<T>`; a `'static` bound or ascription is a parameter marked
// RELOCO_REQUIRE_STATIC.
//
// Not ported:
// - temporaries of a block's tail expression, which Rust drops after the block's locals
//   (issue-54556-temps-in-tail-diagnostic.rs, issue-54556-stephaneyfx.rs): C++ drops a temporary at the end of its
//   full expression.
// - closures whose own signature names `'static` or `'a` (closure-substs.rs foo, foo1, bar): a lambda's signature
//   carries no lifetimes.
// - threads (borrowck-multiple-captures.rs): the same moves into a closure, ported without `thread::spawn`.
//
// Rust:      E0521, E0597, E0713, E0382, E0505.
// Prevents:  a reference that outlives what it refers to, through a closure, a static or a destructor.
// Derived:   see the B rules.

// checks: reloco-borrow,reloco-annotation

#include "../core/toy.hpp"
#include "rules.hpp"

#include <reloco/optional.hpp>
#include <reloco/optional_ref.hpp>
#include <string_view>
#include <utility>

using rules::sink;

namespace ed {
template <typename T> void require_static(T v [[clang::annotate("reloco_require_static")]]) { (void)v; }
inline void keep_static(const int &x [[clang::annotate("reloco_require_static")]]) { sink(x); }
// `struct Foo<'a> { field: &'a u32 }`
struct Foo {
  toy::ref<unsigned> field;
};
// `struct Scribble<'a>(&'a mut u32)` with a destructor writing through it.
struct Scribble {
  unsigned &p;
  ~Scribble() { p = 42; }
};
struct Plain {
  unsigned &p;
};
inline void drop_box(toy::box<int> b) { sink(*b); }
} // namespace ed

// case: bad regions_escape_bound_fn
// borrowck/regions-escape-bound-fn.rs, regions-escape-bound-fn-2.rs, regions-escape-unboxed-closure.rs,
// issue-45983.rs: `with_int(|y| x = Some(y))` keeps the closure's argument,
// which borrows a local of `with_int`, in `x`. reloco-tidy reports it where `with_int` hands the closure its local.
namespace ed {
// `fn with_int<F: FnOnce(&isize)>(f: F)`
template <typename F> void with_int(F f) {
  const int x = 3;
  f(x); // expect: reloco-borrow
}
} // namespace ed
void bad_regions_escape_bound_fn() {
  toy::ref<int> x;
  ed::with_int([&](const int &y) { x = y; });
  sink(x.get());
}

// case: good regions_escape_bound_fn_copied
// The fix: keep a copy of the value.
void good_regions_escape_bound_fn_copied() {
  int x = 0;
  ed::with_int([&](const int &y) { x = y; });
  sink(x);
}

// case: bad borrowed_data_escapes_closure
// borrowck/borrowed-data-escapes-closure-148392.rs: `move || { b = Some(&a); }` keeps a borrow of the closure's
// own copy of `a` outside the closure.
void bad_borrowed_data_escapes_closure() {
  const int a = 0;
  toy::ref<int> b;
  {
    auto c = [a, &b] { b = a; }; // expect: reloco-borrow @a
    c();                         // expect: reloco-borrow @a
  } // expect: reloco-borrow @a
  sink(b.get()); // expect: reloco-borrow @a
}

// case: bad closure_substs_bar1
// nll/user-annotations/closure-substs.rs (bar1): `|x: &i32, b: fn(&'static i32)| b(x)`: the closure's signature is
// not inferred to need `'static`; it must say so.
void bad_closure_substs_bar1() {
  auto c = [](const int &x) { ed::keep_static(x); }; // expect: reloco-annotation
  static const int v = 1;
  c(v);
}

// case: good closure_hands_a_copied_field_to_a_static_bound
// `|r: &Rows| keep(r.key)` with `fn keep<T: 'static>(v: T)`: the `u64` is copied out and carries no borrow, so the
// closure's parameter needs no `'static` bound.
namespace ed_fields {
struct rows {
  unsigned long key = 3;
  std::string_view name;
};
template <typename T> long keep(T &&v [[clang::annotate("reloco_require_static")]]) noexcept {
  return static_cast<long>(sizeof(v));
}
} // namespace ed_fields
void good_closure_hands_a_copied_field_to_a_static_bound() {
  const ed_fields::rows r;
  const auto f = [](const ed_fields::rows &x) noexcept { return ed_fields::keep(x.key); };
  sink(static_cast<int>(f(r)));
}

// case: bad closure_hands_a_borrowing_field_to_a_static_bound
// `|r: &Rows<'a>| keep(r.name)` with `name: &'a str`: the view carries the caller's borrow, which the closure's
// signature must bound by `'static` (E0521).
void bad_closure_hands_a_borrowing_field_to_a_static_bound() {
  const ed_fields::rows r;
  const auto f = [](const ed_fields::rows &x) noexcept { return ed_fields::keep(x.name); }; // expect: reloco-annotation
  sink(static_cast<int>(f(r)));
}

// case: bad closure_with_static_parameter_given_a_local
// The same closure, its parameter marked `'static`: a local handed to it does not live long enough (E0597).
void bad_closure_with_static_parameter_given_a_local() {
  auto c = [](const int &x [[clang::annotate("reloco_require_static")]]) { ed::keep_static(x); };
  const int v = 1;
  c(v); // expect: reloco-borrow
}

// case: good closure_with_static_parameter_given_a_static
void good_closure_with_static_parameter_given_a_static() {
  auto c = [](const int &x [[clang::annotate("reloco_require_static")]]) { ed::keep_static(x); };
  static const int v = 1;
  c(v);
}

// case: bad static_reference_parameter_given_a_local
// `fn keep_static(x: &'static i32)` given `&v` with `v` a local (E0597).
void bad_static_reference_parameter_given_a_local() {
  int v = 1;
  ed::keep_static(v); // expect: reloco-borrow
}

// case: bad pattern_substs_on_brace_struct
// nll/user-annotations/pattern_substs_on_brace_struct.rs, method-ufcs-inherent-1.rs: `let Foo::<'static> { .. } =
// foo` with `foo` borrowing a local.
void bad_pattern_substs_on_brace_struct() {
  const unsigned y = 22;
  const ed::Foo foo{y};    // expect: reloco-borrow @a
  ed::require_static(foo); // expect: reloco-borrow @a
}

// case: good pattern_substs_static_value
// A Foo that borrows a static satisfies `Foo<'static>`.
void good_pattern_substs_static_value() {
  static const unsigned y = 22;
  const ed::Foo foo{y};
  ed::require_static(foo);
}

// case: bad scribbled
// nll/issue-45696-scribble-on-boxed-borrow.rs (scribbled): `&mut *s.0` returned while `s`'s destructor writes it.
namespace ed {
inline unsigned &scribbled(Scribble s [[clang::lifetimebound]]) {
  return s.p; // expect: reloco-borrow @a
} // expect: reloco-borrow @a
} // namespace ed
void bad_scribbled() {
  unsigned x = 1;
  ed::scribbled(ed::Scribble{x}) += 10;
}

// case: bad boxed_scribbled
// nll/issue-45696-scribble-on-boxed-borrow.rs (boxed_scribbled): the same through a Box.
namespace ed {
inline unsigned &boxed_scribbled(toy::box<Scribble> s) {
  return (*s).p; // expect: reloco-borrow @a
} // expect: reloco-borrow @a
} // namespace ed
void bad_boxed_scribbled() {
  unsigned x = 1;
  ed::boxed_scribbled(toy::box<ed::Scribble>::make(ed::Scribble{x})) += 10;
}

// case: good borrowed_scribble
// nll/issue-45696-scribble-on-boxed-borrow.rs (borrowed_scribble): through a borrow of the Scribble, which outlives
// the result.
namespace ed {
inline unsigned &borrowed_scribble(Scribble &s [[clang::lifetimebound]]) { return s.p; }
} // namespace ed
void good_borrowed_scribble() {
  unsigned x = 1;
  {
    ed::Scribble long_lived{x};
    ed::borrowed_scribble(long_lived) += 10;
  }
  sink(x);
}

// case: good optional_tuple_without_destructor
// nll/enum-drop-access.rs (optional_tuple): a value without a destructor hands on the borrow it carries. The mark
// is Rust's elided lifetime of `Plain<'_>`, which the result takes.
namespace ed {
inline unsigned &plain_through(Plain s [[clang::lifetimebound]]) { return s.p; }
} // namespace ed
void good_optional_tuple_without_destructor() {
  unsigned x = 1;
  ed::plain_through(ed::Plain{x}) += 10;
  sink(x);
}

// case: bad different_vars_after_moves
// borrowck/borrowck-multiple-captures.rs (different_vars_after_moves): moved, then moved again into a closure.
void bad_different_vars_after_moves() {
  toy::box<int> x1 = toy::box<int>::make(1);
  ed::drop_box(std::move(x1));
  auto c = [x1 = std::move(x1)]() mutable { ed::drop_box(std::move(x1)); }; // expect: reloco-borrow
  c();
}

// case: bad same_var_after_borrow
// borrowck/borrowck-multiple-captures.rs (same_var_after_borrow): moved into a closure while borrowed.
void bad_same_var_after_borrow() {
  toy::box<int> x = toy::box<int>::make(1);
  const toy::box<int> &p = x;                                            // expect: reloco-borrow @a
  auto c = [x = std::move(x)]() mutable { ed::drop_box(std::move(x)); }; // expect: reloco-borrow @a
  sink(*p);                                                              // expect: reloco-borrow @a
  c();
}

// case: bad same_var_after_move_in_closure
// borrowck/borrowck-multiple-captures.rs (same_var_after_move), borrowck-describe-lvalue.rs: `drop(x); drop(x);`
// in the closure body.
void bad_same_var_after_move_in_closure() {
  toy::box<int> x = toy::box<int>::make(1);
  auto c = [x = std::move(x)]() mutable {
    ed::drop_box(std::move(x)); // expect: reloco-borrow @a
    ed::drop_box(std::move(x)); // expect: reloco-borrow @a
  };
  c();
}

// case: bad walk_hands_out_kept_mutable_references
// A walk handing each node `&mut` to a closure that keeps it: every call reborrows through the cursor for as long
// as the closure keeps the node, so the walk's next step conflicts with it (Rust: E0499; `IterMut` needs unsafe code).
// The closure writes the node: a `&mut` never written through is a shared borrow (rule B1).
namespace ed {
struct Node {
  int value = 0;
  reloco::optional<Node &> next;
};
struct Chain {
  Node first;
  template <typename F> void each_kept(F &&f) {
    reloco::optional<Node &> v = first;
    while (v) {
      f(*v); // expect: reloco-borrow
      v = v->next;
    }
  }
};
} // namespace ed
void bad_walk_hands_out_kept_mutable_references() {
  ed::Chain c;
  toy::ref<ed::Node> last;
  c.each_kept([&](ed::Node &n) {
    n.value = 1; // written through: an exclusive borrow (rule B1)
    last = n;
  });
}

// case: good walk_hands_out_in_unsafe_code
// The same walk, as `IterMut` does it: the hand-off is unsafe code whose reason says the nodes are distinct.
namespace ed {
template <typename F> void each_kept_unsafe(Node &first, F &&f) {
  reloco::optional<Node &> v = first;
  while (v) {
    RULES_UNSAFE("each node is handed out once and the walk does not change the chain (Rust's IterMut)") { f(*v); }
    v = v->next;
  }
}
} // namespace ed
void good_walk_hands_out_in_unsafe_code() {
  ed::Node a;
  toy::ref<ed::Node> last;
  ed::each_kept_unsafe(a, [&](ed::Node &n) {
    n.value = 1;
    last = n;
  });
}
