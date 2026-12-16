// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B5: an object that was moved from may not be used again until it is assigned; a borrow of it taken before
// the move may not be used after it either.
//
// Rust:      "borrow of moved value", "cannot move out of `x` because it is borrowed".
// Prevents:  dereferencing the empty state a move leaves behind; reading through a borrow of contents that moved.
// Derived:   moves from std::move / std::forward and from passing to by-value or rvalue-reference parameters.

#include "rules.hpp"
#include "toy.hpp"

#include <utility>

using rules::sink;

// case: bad use_after_move run
void bad_use_after_move() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  toy::box<toy::str> b = std::move(a);
  sink(static_cast<long>(a->size())); // expect: reloco-borrow
}

// case: good reassigned_after_move run
void good_reassigned_after_move() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  toy::box<toy::str> b = std::move(a);
  a = toy::box<toy::str>::make(10);
  sink(static_cast<long>(a->size() + b->size()));
}

// case: bad borrow_used_after_move_and_drop run
void bad_borrow_used_after_move_and_drop() {
  toy::vec<int> v;
  v.push(1);
  int &r = v[0];
  {
    toy::vec<int> w = std::move(v); // expect: reloco-borrow
  }
  sink(r);
}

// case: bad moved_on_one_branch run
void bad_moved_on_one_branch() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  toy::box<toy::str> b;
  if (rules::zero_int() == 0)
    b = std::move(a);
  sink(static_cast<long>(a->size())); // expect: reloco-borrow
}

// case: bad moved_into_by_value_parameter run
namespace b5_take {
inline long take(toy::box<toy::str> b) { return static_cast<long>(b->size()); }
} // namespace b5_take
void bad_moved_into_by_value_parameter() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  sink(b5_take::take(std::move(a)));
  sink(static_cast<long>(a->size())); // expect: reloco-borrow
}

// case: good moved_in_loop_with_reassignment run
void good_moved_in_loop_with_reassignment() {
  toy::box<toy::str> a = toy::box<toy::str>::make(40);
  for (int i = 0; i < 3; ++i) {
    toy::box<toy::str> b = std::move(a);
    a = toy::box<toy::str>::make(10);
    sink(static_cast<long>(b->size()));
  }
}
