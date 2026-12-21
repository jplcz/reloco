// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's E0597 UI tests ("`x` does not live long enough"; rust-lang/rust, tests/ui/borrowck and
// tests/ui/nll; MIT or Apache-2.0): a borrow of a local kept, through a variable, a struct, a container or a closure,
// past the scope that drops the local. A type ascription `: &'static T` (or `T: 'static`) is a parameter declared
// RELOCO_REQUIRE_STATIC, as `std::thread::spawn` declares one. `&'a T` as a value is `toy::ref<T>`, `Vec<T>` is
// `toy::vec<T>`, `&[T]` is `toy::span<T>`.
//
// Not ported, as C++ has no counterpart:
// - temporaries of a block's tail expression, dropped after the block's locals (Rust 2021 only;
//   issue-54556-*.rs, issue-54382-use-span-of-tail-of-block.rs, span-semicolon-issue-139049.rs): a C++ temporary
//   dies at the end of its full-expression.
// - lifetimes named by a generic parameter of the caller (`SomeStruct::<&'a u32>`, `A::<'a>::new`), and bounds
//   on trait impls or consts (do-not-ignore-lifetime-bounds-in-copy*.rs, issue-55511.rs, issue-68550.rs).
// - closures whose signature elides a lifetime (`impl Fn(&u32) -> &u32`; issue-52534.rs,
//   borrow-of-local-returned-from-closure-body-kinds.rs).
//
// Rust:      E0597; a borrow lives no longer than what it borrows.
// Prevents:  reading a local through a reference after its scope ended.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

using rules::sink;

namespace e597 {
// `x: &'static T`, `T: 'static`
template <typename T> void require_static(T v [[clang::annotate("reloco_require_static")]]) { (void)v; }
// `struct Foo { x: &'static u32 }`
struct static_holder {
  toy::ref<unsigned> x;
  explicit static_holder(toy::ref<unsigned> v [[clang::annotate("reloco_require_static")]]) : x(v) {}
};
// `fn shorten_lifetime<'a, 'b, 'min>(a: &'a i32, b: &'b i32) -> &'min i32 where 'a: 'min, 'b: 'min`
inline const int &shorten(const int &a [[clang::lifetimebound]], const int &b [[clang::lifetimebound]]) {
  return a < b ? a : b;
}
// `struct D<'a>(&'a ()); impl Drop for D<'_>`
struct dropping {
  toy::ref<int> r;
  ~dropping() { sink(0); }
};
// `struct SomeStruct<'a, 'b: 'a> { p: &'a mut &'b i32, y: &'b i32 }` with `fn invoke(self) { *self.p = self.y; }`
struct some_struct {
  toy::ref<int> &p;
  toy::ref<int> y;
  void invoke() { p = y; }
};
} // namespace e597

// case: bad cast_static_lifetime
// nll/user-annotations/cast_static_lifetime.rs: `let y: &u32 = (&x) as &'static u32;`
void bad_cast_static_lifetime() {
  const unsigned x = 22;
  e597::require_static(toy::ref<unsigned>(x)); // expect: reloco-borrow
}

// case: good static_annotation_of_a_static
// The fix: a value that lives as long as the program.
namespace e597 {
inline const unsigned forever = 22;
}
void good_static_annotation_of_a_static() { e597::require_static(toy::ref<unsigned>(e597::forever)); }

// case: bad issue_46036
// nll/issue-46036.rs: `struct Foo { x: &'static u32 }` built from a local: `Foo { x: &a }`.
void bad_issue_46036() {
  const unsigned a = 3;
  const e597::static_holder foo(a); // expect: reloco-borrow
  sink(static_cast<long>(foo.x.get()));
}

// case: bad user_annotations_fns_static
// nll/user-annotations/fns.rs and adt-brace-structs.rs: `some_fn::<&'static u32>(&c)`.
void bad_user_annotations_fns_static() {
  const unsigned c = 66;
  e597::require_static(toy::ref<unsigned>(c)); // expect: reloco-borrow
}

// case: good user_annotations_fns_no_annot
// nll/user-annotations/fns.rs: `some_fn(&c)` without an annotation is fine.
namespace e597 {
template <typename T> void some_fn(T arg) { (void)arg; }
} // namespace e597
void good_user_annotations_fns_no_annot() {
  const unsigned c = 66;
  e597::some_fn(toy::ref<unsigned>(c));
}

// case: bad const_fn_ptr_borrow_annotation
// borrowck/const-fn-ptr-borrow-annotation.rs: `{ let s = [0; 10]; &s }` escapes the block that drops `s`.
void bad_const_fn_ptr_borrow_annotation() {
  toy::ref<int> p;
  {
    const int s = 0;
    p = s; // expect: reloco-borrow @a
  }
  sink(p.get()); // expect: reloco-borrow @a
}

// case: bad promoted_bounds
// nll/promoted-bounds.rs: the shorter of two borrows, one of a block's local, kept past the block.
void bad_promoted_bounds() {
  const int a = 5;
  toy::ref<int> ptr;
  {
    const int l = 3;
    ptr = e597::shorten(a, l); // expect: reloco-borrow @a
  }
  sink(ptr.get()); // expect: reloco-borrow @a
}

// case: bad dont_print_desugared_for_loop_dropck
// nll/dont-print-desugared.rs: `for ref mut d in v { let y = (); *d = D(&y); }`, with `v` dropped (running D's
// destructor) after each `y`.
void bad_dont_print_desugared_for_loop_dropck() {
  toy::vec<e597::dropping> v;
  v.push(e597::dropping{});
  for (e597::dropping &d : v) {
    const int y = 0;
    d.r = y; // expect: reloco-borrow
  }
}

// case: bad capture_ref_in_struct
// nll/capture-ref-in-struct.rs: a struct holding `&mut p` and `&y` writes `y` into `p`; `p` is read after `y`'s scope.
void bad_capture_ref_in_struct() {
  const int x = 44;
  toy::ref<int> p = x;
  {
    const int y = 22;
    e597::some_struct closure{p, y}; // expect: reloco-borrow @a
    closure.invoke();
  }
  sink(p.get()); // expect: reloco-borrow @a
}

// case: bad escape_argument
// nll/closure-requirements/escape-argument.rs: a closure `|p, y| *p = y` called with a block's local.
void bad_escape_argument() {
  const int x = 44;
  toy::ref<int> p = x;
  {
    const int y = 22;
    auto closure = [](toy::ref<int> &q, const int &v [[clang::lifetime_capture_by(q)]]) { q = v; };
    closure(p, y); // expect: reloco-borrow @a
  }
  sink(p.get()); // expect: reloco-borrow @a
}

// case: bad escape_upvar_ref
// nll/closure-requirements/escape-upvar-ref.rs: `let mut closure = || p = &y; closure();`
void bad_escape_upvar_ref() {
  const int x = 44;
  toy::ref<int> p = x;
  {
    const int y = 22;
    auto closure = [&] { p = y; }; // expect: reloco-borrow @a
    closure();
  }
  sink(p.get()); // expect: reloco-borrow @a
}

// case: good escape_upvar_ref_in_scope
// The same closure, with `p` read only while `y` lives.
void good_escape_upvar_ref_in_scope() {
  const int x = 44;
  toy::ref<int> p = x;
  const int y = 22;
  {
    auto closure = [&] { p = y; };
    closure();
  }
  sink(p.get());
}

// case: bad buffer_reuse_cleared_after_use
// borrowck/buffer-reuse-pattern-issue-147694.rs: views of each iteration's `data` pushed into a buffer that outlives
// the loop; clearing it does not end the borrow (Rust: "buffer reuse with borrowed references requires unsafe code
// or restructuring").
void bad_buffer_reuse_cleared_after_use() {
  toy::vec<toy::span<unsigned char>> buffer;
  for (int i = 0; i < 2; ++i) {
    toy::vec<unsigned char> data;
    data.push(static_cast<unsigned char>(i));
    buffer.push(toy::span<unsigned char>(data)); // expect: reloco-borrow @a
    sink(static_cast<long>(buffer.size()));
    buffer.clear(); // expect: reloco-borrow @a
  }
}

// case: bad buffer_reuse_cleared_at_start
// borrowck/buffer-reuse-pattern-issue-147694.rs: cleared before the push, in the next iteration.
void bad_buffer_reuse_cleared_at_start() {
  toy::vec<toy::span<unsigned char>> buffer;
  for (int i = 0; i < 2; ++i) {
    buffer.clear(); // expect: reloco-borrow @a
    toy::vec<unsigned char> data;
    data.push(static_cast<unsigned char>(i));
    buffer.push(toy::span<unsigned char>(data)); // expect: reloco-borrow @a
    sink(static_cast<long>(buffer.size()));
  }
}

// case: bad buffer_reuse_no_explicit_clear
// borrowck/buffer-reuse-pattern-issue-147694.rs: never cleared.
void bad_buffer_reuse_no_explicit_clear() {
  toy::vec<toy::span<unsigned char>> buffer;
  for (int i = 0; i < 2; ++i) {
    toy::vec<unsigned char> data;
    data.push(static_cast<unsigned char>(i));
    buffer.push(toy::span<unsigned char>(data)); // expect: reloco-borrow @a
    sink(static_cast<long>(buffer.size()));      // expect: reloco-borrow @a
  }
}

// case: good buffer_declared_in_the_loop
// The restructuring Rust suggests: the buffer lives inside the iteration, with the data it views.
void good_buffer_declared_in_the_loop() {
  for (int i = 0; i < 2; ++i) {
    toy::vec<unsigned char> data;
    data.push(static_cast<unsigned char>(i));
    toy::vec<toy::span<unsigned char>> buffer;
    buffer.push(toy::span<unsigned char>(data));
    sink(static_cast<long>(buffer.size()));
  }
}
