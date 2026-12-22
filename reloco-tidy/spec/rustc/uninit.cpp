// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Port of rustc's use-of-uninitialized tests, E0381 (rust-lang/rust, tests/ui/borrowck; MIT or Apache-2.0). Each
// case names the upstream test it comes from.
//
// Rust:      the borrow checker's own test suite.
// Prevents:  whatever those tests guard against.
// Derived:   see rule C15.

// checks: reloco-uninit,reloco-unsafe

#include "rules.hpp"

using rules::sink;

namespace ui {
inline bool cond() { return rules::zero_int() != 0; }
struct point {
  int x;
  int y;
};
template <typename F> void force(F f) { f(); }
} // namespace ui

// case: bad loop_condition_uninitialized
// borrowck/borrowck-while-cond.rs
void bad_loop_condition_uninitialized() {
  bool x;
  while (x) // expect: reloco-uninit
    sink(1);
}

// case: bad assigned_only_if_and_continues
// borrowck/borrowck-and-init.rs
void bad_assigned_only_if_and_continues() {
  int i;
  sink(ui::cond() && ((i = 5), true) ? 1 : 0);
  sink(i); // expect: reloco-uninit
}

// case: bad assigned_only_if_or_stops
// borrowck/borrowck-or-init.rs
void bad_assigned_only_if_or_stops() {
  int i;
  sink(ui::cond() || ((i = 5), true) ? 1 : 0);
  sink(i); // expect: reloco-uninit
}

// case: bad assigned_in_if_without_else
// borrowck/borrowck-if-no-else.rs
void bad_assigned_in_if_without_else() {
  int x;
  if (ui::cond())
    x = 10;
  sink(x); // expect: reloco-uninit
}

// case: bad returned_uninitialized
// borrowck/borrowck-return.rs
int bad_returned_uninitialized() {
  int x;
  return x; // expect: reloco-uninit
}

// case: bad read_in_closure_body
// borrowck/borrowck-init-in-fn-expr.rs
void bad_read_in_closure_body() {
  auto f = []() -> int {
    int i;
    return i; // expect: reloco-uninit
  };
  sink(f());
}

// case: bad assigned_in_loop_that_may_not_run
// borrowck/borrowck-while.rs
int bad_assigned_in_loop_that_may_not_run() {
  int x;
  while (ui::cond())
    x = 10;
  return x; // expect: reloco-uninit
}

// case: bad compound_assignment
// borrowck/borrowck-init-op-equal.rs, borrowck/borrowck-uninit-in-assignop.rs
void bad_compound_assignment() {
  int a;
  a += 1; // expect: reloco-uninit
  int b;
  b -= 1; // expect: reloco-uninit
  int c;
  c *= 2; // expect: reloco-uninit
  int d;
  d <<= 1; // expect: reloco-uninit
  int e;
  e |= 1; // expect: reloco-uninit
  sink(a + b + c + d + e);
}

// case: bad pointer_indexed_uninitialized
// borrowck/borrowck-use-in-index-lvalue.rs: reading the pointer is the error, unsafe code or not.
void bad_pointer_indexed_uninitialized() {
  int *w;
  RULES_UNSAFE("indexes through a pointer that was never set") { w[5] = 0; } // expect: reloco-uninit
}

// case: bad read_on_the_branch_that_does_not_assign
// borrowck/borrowck-if-else-uninitialized.rs, borrowck/borrowck-if-elseif-else-uninitialezed.rs
void bad_read_on_the_branch_that_does_not_assign(int level) {
  int code;
  if (level == 1)
    code = 101;
  else if (level == 2)
    sink(code); // expect: reloco-uninit
  else
    code = 103;
}

// case: bad assigned_before_break_in_loop_that_may_not_run
// borrowck/borrowck-while-break.rs
void bad_assigned_before_break_in_loop_that_may_not_run() {
  int v;
  while (ui::cond()) {
    v = 3;
    break;
  }
  sink(v); // expect: reloco-uninit
}

// case: bad assigned_after_break
// borrowck/borrowck-break-uninit-2.rs, borrowck/issue-24267-flow-exit.rs
void bad_assigned_after_break() {
  int x;
  for (int k = 0; k < 10; ++k) {
    if (k >= 0)
      break;
    x = 0;
  }
  sink(x); // expect: reloco-uninit
}

// case: bad assigned_after_continue
// borrowck/issue-24267-flow-exit.rs (foo2)
void bad_assigned_after_continue() {
  int x;
  for (int k = 0; k < 10; ++k) {
    if (k >= 0)
      continue;
    x = 1;
  }
  sink(x); // expect: reloco-uninit
}

// case: bad fields_assigned_one_by_one
// borrowck/disallow-possibly-uninitialized.rs, assign_mutable_fields.rs, issue-54499-field-mutation-of-never-init.rs:
// Rust rejects assigning a field of an uninitialized struct, even when every field ends up assigned.
void bad_fields_assigned_one_by_one() {
  ui::point t;
  t.x = 1; // expect: reloco-uninit
  t.y = 1;
  sink(t.x + t.y);
}

// case: bad field_read_of_uninitialized
// borrowck/borrowck-uninit-field-access.rs, borrowck/borrowck-uninit-ref-chain.rs
void bad_field_read_of_uninitialized() {
  ui::point a;
  sink(a.x + 1); // expect: reloco-uninit
}

// case: bad borrow_through_uninitialized_pointers
// borrowck/borrowck-uninit-ref-chain.rs: `&**x` of an uninitialized `&&i32`.
void bad_borrow_through_uninitialized_pointers() {
  const int *const *x;
  RULES_UNSAFE("dereferences pointers that were never set") {
    const int &y = **x; // expect: reloco-uninit
    sink(y);
  }
}

// case: bad captured_by_closure_that_reads_it
// borrowck/borrowck-block-uninit.rs
void bad_captured_by_closure_that_reads_it() {
  int x;
  ui::force([&x] { sink(x); }); // expect: reloco-uninit
}

// case: good assigned_on_both_branches
// borrowck/borrowck-if-with-else.rs, borrowck/lazy-init.rs
void good_assigned_on_both_branches() {
  int x;
  if (ui::cond())
    x = 1;
  else
    x = 2;
  sink(x);
}

// case: good assigned_before_break_in_endless_loop
// the loop form of borrowck/borrowck-while-break.rs that Rust accepts (`loop { v = 3; break; }`)
void good_assigned_before_break_in_endless_loop() {
  int v;
  for (;;) {
    v = 3;
    break;
  }
  sink(v);
}

// case: good assigned_in_loop_that_runs_once
void good_assigned_in_loop_that_runs_once() {
  int x;
  do {
    x = 1;
  } while (ui::cond());
  sink(x);
}

// case: good whole_struct_assigned_then_fields
// borrowck/disallow-possibly-uninitialized.rs, with the struct assigned as a whole first.
void good_whole_struct_assigned_then_fields() {
  ui::point t;
  t = ui::point{0, 0};
  t.x = 1;
  sink(t.x + t.y);
}
