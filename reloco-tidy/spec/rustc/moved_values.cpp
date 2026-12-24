// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// More of rustc's use-of-moved-value tests, E0382 (rust-lang/rust, tests/ui/borrowck and tests/ui/nll; MIT or
// Apache-2.0). A Rust move of a non-`Copy` value is a C++ `std::move` into a by-value parameter or variable; the
// moved-from object may only be assigned or destroyed. `Vec<T>` is `toy::vec<T>`, `Box<T>` is `toy::box<T>`,
// `Option<T>` is `std::optional<T>`.
//
// Not ported: `&mut T` arguments moved by passing them (mut-borrow-in-loop-2.rs, move-in-pattern-mut-in-loop.rs):
// a C++ reference is copied, not moved; threads and channels (moved-value-in-thread-loop-12041.rs); `?`
// (moved-into-question-mark.rs).
//
// Rust:      E0382; a moved value is not used again until reassigned.
// Prevents:  reading an object whose resources were handed to another owner.
// Derived:   see the B rules.

#include "../core/toy.hpp"
#include "rules.hpp"

#include <memory>
#include <optional>
#include <utility>
#include <vector>

using rules::sink;

namespace mv {
inline void consume(toy::vec<int> v) { sink(static_cast<long>(v.size())); }
struct Range {
  toy::vec<int> start;
  long end = 0;
};
struct S {
  toy::vec<int> v;
};
struct Spair {
  S x;
  long y = 0;
};
inline void drop_pair(Spair p) { sink(p.y); }
// Empties itself, but does not say so: to the analyzer a method like any other.
struct Unmarked {
  toy::vec<int> v;
  void reset() { v = toy::vec<int>(); }
};
} // namespace mv

// case: bad issue_51512
// nll/issue-51512.rs: `let r = range; let x = range.start;`
void bad_issue_51512() {
  mv::Range range;
  const mv::Range r = std::move(range);
  sink(static_cast<long>(range.start.size())); // expect: reloco-borrow
  sink(r.end);
}

// case: bad borrowck_consume_unsize_vec
// borrowck/borrowck-consume-unsize-vec.rs: `consume(b); consume(b);`
void bad_borrowck_consume_unsize_vec() {
  toy::vec<int> b;
  mv::consume(std::move(b));
  mv::consume(std::move(b)); // expect: reloco-borrow
}

// case: bad issue_41962
// borrowck/issue-41962.rs and nll/issue-53807.rs: `if let Some(thing) = maybe {}` in a loop moves `maybe` in the
// first iteration and uses it in the next.
void bad_issue_41962() {
  std::optional<toy::vec<int>> maybe = toy::vec<int>();
  for (int i = 0; i < 2; ++i) {
    if (maybe.has_value()) {                                // expect: reloco-borrow @a
      const toy::vec<int> thing = std::move(maybe).value(); // expect: reloco-borrow @a
      sink(static_cast<long>(thing.size()));
    }
  }
}

// case: bad ref_suggestion
// nll/ref-suggestion.rs: `let y = x; x;`
void bad_ref_suggestion() {
  toy::vec<int> x;
  const toy::vec<int> y = std::move(x);
  sink(static_cast<long>(x.size())); // expect: reloco-borrow
  sink(static_cast<long>(y.size()));
}

// case: bad ref_suggestion_partial
// nll/ref-suggestion.rs: a field moved out by a pattern, then the whole used.
void bad_ref_suggestion_partial() {
  mv::Spair x;
  const mv::S y = std::move(x.x);
  sink(static_cast<long>(y.v.size()));
  mv::drop_pair(std::move(x)); // expect: reloco-borrow
}

// case: bad issue_54499_field_mutation_of_moved_out
// borrowck/issue-54499-field-mutation-of-moved-out.rs: `drop(v); v.x = S(1);` assigns to part of a moved
// value (E0382). rustc reports one E0382 per move: `v.y = 2` and the read after say nothing more (its stderr has
// only E0594 there, for the binding not declared `mut`, which a non-const C++ local has no counterpart of).
void bad_issue_54499_field_mutation_of_moved_out() {
  mv::Spair v;
  mv::drop_pair(std::move(v));
  v.x = mv::S{}; // expect: reloco-borrow
  v.y = 2;
  sink(v.y);
}

// case: good reassigned_after_move
// The fix: assign the whole value again before using it.
void good_reassigned_after_move() {
  toy::vec<int> x;
  mv::consume(std::move(x));
  x = toy::vec<int>();
  sink(static_cast<long>(x.size()));
}

// case: good reset_after_move
// A member declared [[clang::reinitializes]] (`box::reset`) assigns the empty value (Rust: `x = None`), which a moved
// value may take.
void good_reset_after_move() {
  toy::box<int> a = toy::box<int>::make(1);
  toy::box<int> b = std::move(a);
  a.reset();
  sink(*b);
}

// case: bad clear_after_move
// `let w = v; v.clear();`: a method call on a moved value (Rust: E0382, borrow of moved value).
void bad_clear_after_move() {
  toy::vec<int> v;
  mv::consume(std::move(v));
  v.clear(); // expect: reloco-borrow
}

// case: bad use_after_move_out_of_box
// borrowck/borrowck-move-from-subpath-of-borrowed-path.rs (move part): `let z = *a;` moves out of the Box, which is
// not used again until reassigned.
void bad_use_after_move_out_of_box() {
  toy::box<toy::vec<int>> a = toy::box<toy::vec<int>>::make();
  const toy::vec<int> z = std::move(*a);
  sink(static_cast<long>(z.size() + a->size())); // expect: reloco-borrow
}

// case: good move_out_of_box_then_reassign
// The box takes a new value before its next use.
void good_move_out_of_box_then_reassign() {
  toy::box<toy::vec<int>> a = toy::box<toy::vec<int>>::make();
  const toy::vec<int> z = std::move(*a);
  a = toy::box<toy::vec<int>>::make();
  sink(static_cast<long>(z.size() + a->size()));
}

// case: bad unmarked_reset_after_move
// A `reset` not declared [[clang::reinitializes]] is a method call on a moved value (Rust: E0382).
void bad_unmarked_reset_after_move() {
  mv::Unmarked u;
  const mv::Unmarked w = std::move(u);
  u.reset(); // expect: reloco-borrow
  sink(static_cast<long>(w.v.size()));
}

// case: good std_container_clear_after_move
// The standard containers cannot be marked: their `clear` is known to reinitialise.
void good_std_container_clear_after_move() {
  std::vector<int> v(1);
  const std::vector<int> w = std::move(v);
  v.clear();
  v.push_back(static_cast<int>(w.size()));
  sink(static_cast<long>(v.size()));
}

// case: good std_shared_pointer_reset_after_move
// A shared pointer's `reset` reinitialises it too, where libstdc++ declares it (in the __shared_ptr base).
void good_std_shared_pointer_reset_after_move() {
  std::shared_ptr<int> p = std::make_shared<int>(1);
  const std::shared_ptr<int> q = std::move(p);
  p.reset();
  sink(static_cast<long>(p.use_count() + q.use_count()));
}
