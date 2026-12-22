// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// More of rustc's use-of-uninitialized tests, E0381 (rust-lang/rust, tests/ui/borrowck; MIT or Apache-2.0). Each
// case names the upstream test it comes from. A Rust `let x: T;` is a C++ local declared without an initializer.
//
// Not ported: bindings declared by destructuring patterns without a value (`let (a, );`, `let A(c);` in
// borrowck-uninit.rs), which C++ cannot declare.
//
// Rust:      E0381; a variable is read only once every path to the read assigned it.
// Prevents:  reading indeterminate memory.
// Derived:   see rule C15.

// checks: reloco-uninit,reloco-unsafe

#include "rules.hpp"

using rules::sink;

namespace un {
inline bool cond() { return rules::zero_int() != 0; }
inline void baz(long x) { sink(x); }
struct Point {
  long x;
  long y;
};
} // namespace un

// case: bad borrowck_uninit_after_item
// borrowck/borrowck-uninit-after-item.rs: `let bar; fn baz(_x: isize) {} baz(bar);`
void bad_borrowck_uninit_after_item() {
  long bar;
  un::baz(bar); // expect: reloco-uninit
}

// case: bad borrowck_uninit
// borrowck/borrowck-uninit.rs, suggest-assign-rvalue.rs: `let x: isize; foo(x);`
void bad_borrowck_uninit() {
  long x;
  un::baz(x); // expect: reloco-uninit
}

// case: bad borrowck_for_loop_uninitialized_binding
// borrowck/borrowck-for-loop-uninitialized-binding.rs: assigned only in a loop that may run zero times.
namespace un {
inline long for_loop() {
  long x;
  for (int i = 0; i < rules::zero_int(); ++i)
    x = 10;
  return x; // expect: reloco-uninit
}
} // namespace un
void bad_borrowck_for_loop_uninitialized_binding() { sink(un::for_loop()); }

// case: bad borrowck_init_plus_equal
// borrowck/borrowck-init-plus-equal.rs: `v = v + 1;`
void bad_borrowck_init_plus_equal() {
  long v;
  v = v + 1; // expect: reloco-uninit
  sink(v);
}

// case: bad borrowck_break_uninit
// borrowck/borrowck-break-uninit.rs: the assignment after `break` never runs.
void bad_borrowck_break_uninit() {
  long x;
  for (;;) {
    break;
    x = 0;
  }
  sink(x); // expect: reloco-uninit
}

// case: bad borrowck_init_in_fru
// borrowck/borrowck-init-in-fru.rs: `origin = Point { x: 10, ..origin };`
void bad_borrowck_init_in_fru() {
  un::Point origin;
  origin = un::Point{10, origin.y}; // expect: reloco-uninit
  sink(origin.x);
}

// case: bad borrowck_if_elseif_else_uninitialized
// borrowck/borrowck-if-elseif-else-uninitialezed.rs: read on the one branch that does not assign.
void bad_borrowck_if_elseif_else_uninitialized() {
  unsigned internal_code;
  const bool is_admin = !un::cond();
  const int access_level = rules::zero_int() + 2;
  if (is_admin) {
    if (access_level == 1) {
      internal_code = 101;
    } else if (access_level == 2) {
      sink(static_cast<long>(internal_code)); // expect: reloco-uninit
    } else {
      internal_code = 103;
    }
  } else {
    internal_code = 404;
  }
}

// case: bad borrowck_storage_dead
// borrowck/borrowck-storage-dead.rs (fail): declared without a value in each iteration of a loop.
void bad_borrowck_storage_dead() {
  for (int i = 0; i < 2; ++i) {
    int x;
    sink(x + 1); // expect: reloco-uninit
  }
}

// case: good borrowck_storage_dead_ok
// borrowck/borrowck-storage-dead.rs (ok, also_ok): initialized in each iteration.
void good_borrowck_storage_dead_ok() {
  for (int i = 0; i < 2; ++i) {
    const int x = 1;
    sink(x);
  }
}

// case: bad borrowck_uninit_in_assignop
// borrowck/borrowck-uninit-in-assignop.rs: each compound assignment reads its uninitialized target.
void bad_borrowck_uninit_in_assignop() {
  long a;
  a -= 1; // expect: reloco-uninit
  long b;
  b *= 1; // expect: reloco-uninit
  long c;
  c ^= 1; // expect: reloco-uninit
  long d;
  d <<= 1; // expect: reloco-uninit
  sink(a + b + c + d);
}

// case: bad borrowck_init_in_called_fn_expr
// borrowck/borrowck-init-in-called-fn-expr.rs: a closure's own uninitialized local, returned.
void bad_borrowck_init_in_called_fn_expr() {
  auto j = []() -> long {
    long i;
    return i; // expect: reloco-uninit
  };
  sink(j());
}

// case: bad read_on_iteration_before_assignment
// borrowck/branch-condition-flow-issue-156494.rs: a loop alternates two branches; the second reads
// `following_token`, which the first assigns only when the iterator still has an element.
void bad_read_on_iteration_before_assignment() {
  bool first_encounter = true;
  long token = 0;
  long following_token;
  for (int i = 0; i < 4; ++i) {
    if (first_encounter) {
      if (un::cond()) {
        following_token = i;
        first_encounter = false;
      }
    } else {
      token = following_token; // expect: reloco-uninit
      first_encounter = true;
    }
  }
  sink(token);
}

// case: good read_after_assignment_on_every_path
// borrowck/branch-condition-flow-issue-156494.rs (guarded_match, every arm assigning)
void good_read_after_assignment_on_every_path(int value, bool condition) {
  long y;
  switch (value) {
  case 0:
    y = 1;
    break;
  default:
    y = condition ? 2 : 3;
    break;
  }
  sink(y);
}

// case: bad switch_arm_without_assignment
// borrowck/uninitalized-in-match-arm-issue-126133.rs: two arms return, one assigns, one does nothing.
void bad_switch_arm_without_assignment(int e) {
  long bar;
  switch (e) {
  case 0:
    return;
  case 1:
    break;
  default:
    bar = 5;
    break;
  }
  long baz = bar; // expect: reloco-uninit
  sink(baz);
}

// case: bad cast_of_uninitialized_pointer
// borrowck/borrowck-use-uninitialized-in-cast.rs, borrowck-use-uninitialized-in-cast-trait.rs:
// `let x: &i32; let y = x as *const i32;`
void bad_cast_of_uninitialized_pointer() {
  const long *x;
  RULES_UNSAFE("the pointer is only converted, never read through") {
    const void *y = static_cast<const void *>(x); // expect: reloco-uninit
    sink(y != nullptr);
  }
}
