// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's tests of moving out of borrowed content (E0507), out of a value with a destructor (E0509) and of
// borrows a destructor may still use (E0713) (rust-lang/rust, tests/ui/borrowck, nll, moves; MIT or Apache-2.0).
// Each case names the upstream test it comes from.
//
// C++ leaves the source of a move valid and empty, as Rust's mem::take; Rust still rejects the move where the
// function does not own the source, and so does reloco-tidy (rule B5). std::exchange (mem::replace) takes a value
// out explicitly. Unsafe code may move out through a pointer: that is how C++ spells Rust's ptr::read, which a
// container's relocation needs. A deliberate divergence: Rust rejects `*p` even in unsafe code and asks for
// ptr::read.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  whatever those tests guard against.
// Derived:   see rule B5.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <optional>
#include <string>
#include <utility>

using rules::sink;

namespace mob {
struct with_dtor {
  int a = 0;
  toy::box<int> b = toy::box<int>::make(1);
  ~with_dtor() { sink(a); }
};
struct plain {
  int a = 0;
  toy::box<int> b = toy::box<int>::make(1);
};
inline void consume(toy::box<int> b) { sink(*b); }
} // namespace mob

// case: bad move_out_of_reference
// nll/cannot-move-block-spans.rs (deref)
void bad_move_out_of_reference(toy::box<int> &r) {
  toy::box<int> x = std::move(r); // expect: reloco-borrow
  sink(*x);
}

// case: bad move_out_of_returned_reference
// borrowck/issue-20801.rs (`*mut_ref()`): a move out of what a returned `&'static mut T` refers to (E0507).
namespace mob {
inline toy::box<int> &mut_ref() {
  RULES_UNSAFE("one thread calls it, and each caller ends its use before the next call") {
    static toy::box<int> global = toy::box<int>::make(0);
    return *&global; // edition 2024: `&mut *&raw mut GLOBAL`, as `&mut GLOBAL` is denied (static_mut_refs)
  }
}
} // namespace mob
void bad_move_out_of_returned_reference() {
  toy::box<int> a = std::move(mob::mut_ref()); // expect: reloco-borrow
  sink(*a);
}

// case: bad move_out_of_reference_in_closure
// borrowck/cannot-move-out-of-borrowed-ref-closure.rs: `|| *v` moves out of what the captured reference refers to.
void bad_move_out_of_reference_in_closure(toy::box<int> &v) {
  auto f = [&v] { return toy::box<int>(std::move(v)); }; // expect: reloco-borrow
  sink(*f());
}

// case: good take_out_of_reference
// nll/cannot-move-block-spans.rs, with mem::replace
void good_take_out_of_reference(toy::box<int> &r) {
  toy::box<int> x = std::exchange(r, toy::box<int>::make(0));
  sink(*x);
}

// case: good move_out_of_rvalue_reference
// a by-value parameter in Rust: the function owns it
void good_move_out_of_rvalue_reference(toy::box<int> &&r) {
  toy::box<int> x = std::move(r);
  sink(*x);
}

// case: bad move_out_of_pointer
// borrowck/borrowck-move-from-unsafe-ptr.rs, outside unsafe code
void bad_move_out_of_pointer(toy::box<int> *p) {
  RULES_UNSAFE("p points to a live box") { sink(**p); }
  toy::box<int> x = std::move(*p); // expect: reloco-borrow, reloco-unsafe
  sink(*x);
}

// case: good move_out_of_pointer_in_unsafe_code
// borrowck/borrowck-move-from-unsafe-ptr.rs: Rust rejects `*x` here too and asks for ptr::read, which C++ spells
// as this move. A deliberate divergence.
toy::box<int> good_move_out_of_pointer_in_unsafe_code(toy::box<int> *p) {
  RULES_UNSAFE("p points to a live box the caller gives up") { return std::move(*p); }
}

// case: bad move_out_of_vector_element
// borrowck/borrowck-overloaded-index-move-from-vec.rs, nll/cannot-move-block-spans.rs (index)
void bad_move_out_of_vector_element() {
  toy::vec<toy::box<int>> v;
  v.push(toy::box<int>::make(1));
  const toy::box<int> &good = v[0];
  sink(*good);
  toy::box<int> bad = std::move(v[0]); // expect: reloco-borrow
  sink(*bad);
}

// case: good move_out_of_owned_box
// borrowck/borrowck-move-out-of-overloaded-deref.rs, for a Box, which Rust lets a move consume
void good_move_out_of_owned_box() {
  auto b = toy::box<std::string>::make("hi");
  std::string x = std::move(*b);
  sink(static_cast<long>(x.size()));
}

// case: bad move_field_out_of_self
// moves/move-field-out-of-shared-self.rs
namespace mob {
struct parser {
  toy::vec<int> tokens;
  toy::vec<int> parse() { return std::move(tokens); } // expect: reloco-borrow
  toy::vec<int> take() { return std::exchange(tokens, toy::vec<int>()); }
};
} // namespace mob
void bad_move_field_out_of_self() {
  mob::parser p;
  sink(static_cast<long>(p.parse().size() + p.take().size()));
}

// case: bad move_out_of_closure_capture
// moves/moves-based-on-type-move-out-of-closure-env-issue-1965.rs, borrowck/borrowck-move-by-capture.rs,
// borrowck/issue-87456-point-to-closure.rs: a closure may be called again (Rust's Fn and FnMut), so it cannot give
// its capture away.
void bad_move_out_of_closure_capture() {
  auto i = toy::box<int>::make(3);
  auto f = [i = std::move(i)]() mutable { mob::consume(std::move(i)); }; // expect: reloco-borrow
  f();
}

// case: good take_out_of_closure_capture
// the same with mem::replace: the closure keeps a valid capture
void good_take_out_of_closure_capture() {
  auto i = toy::box<int>::make(3);
  auto f = [i = std::move(i)]() mutable { mob::consume(std::exchange(i, toy::box<int>::make(0))); };
  f();
}

// case: bad move_member_out_of_value_with_destructor
// borrowck/borrowck-struct-update-with-dtor.rs (E0509)
void bad_move_member_out_of_value_with_destructor() {
  mob::with_dtor s;
  toy::box<int> b = std::move(s.b); // expect: reloco-borrow
  sink(*b);
}

// case: good move_member_out_of_plain_value
// borrowck/borrowck-struct-update-with-dtor.rs, for a struct without Drop
void good_move_member_out_of_plain_value() {
  mob::plain s;
  toy::box<int> b = std::move(s.b);
  sink(*b + s.a);
}

// case: good copy_member_of_value_with_destructor
// borrowck/borrowck-struct-update-with-dtor.rs: Copy fields may be taken
void good_copy_member_of_value_with_destructor() {
  mob::with_dtor s;
  const int a = std::move(s.a);
  sink(a);
}

// case: bad borrow_through_value_whose_destructor_writes_it
// nll/issue-31567.rs, nll/issue-52059-report-when-borrow-and-drop-conflict.rs (E0713): the wrapper's destructor
// writes what the returned reference points into, after the reference is made.
namespace mob {
struct inner {
  toy::box<int> b = toy::box<int>::make(11);
};
struct wrapper_with_drop {
  inner &r;
  ~wrapper_with_drop() { r.b = toy::box<int>::make(0); }
};
struct wrapper {
  inner &r;
};
inline const int &get_dangling(wrapper_with_drop v) {
  return *v.r.b; // expect: reloco-borrow @a
} // expect: reloco-borrow @a
inline const int &get_through(wrapper v) { return *v.r.b; }
} // namespace mob
void bad_borrow_through_value_whose_destructor_writes_it() {
  mob::inner s;
  sink(mob::get_dangling(mob::wrapper_with_drop{s}));
}

// case: good borrow_through_value_without_destructor
// nll/issue-31567.rs without the Drop impl
void good_borrow_through_value_without_destructor() {
  mob::inner s;
  sink(mob::get_through(mob::wrapper{s}));
}

// case: bad move_element_out_through_reference
// nll/cannot-move-block-spans.rs (deref), through a container no code here owns: the element type's vector is only
// ever reached through a reference, so its destructor is seen only in the class template.
void bad_move_element_out_through_reference(toy::vec<toy::vec<short>> &v) {
  toy::vec<short> x = std::move(v[0]); // expect: reloco-borrow
  sink(static_cast<long>(x.size()));
}
