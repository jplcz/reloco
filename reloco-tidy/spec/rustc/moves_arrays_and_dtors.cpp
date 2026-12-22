// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of moves out of array elements, of moves out of a value with a destructor, and of a borrow escaping
// through a nested closure (rust-lang/rust, tests/ui/borrowck and tests/ui/nll; MIT or Apache-2.0). Each case names
// the upstream test it comes from. A slice pattern binding by value is `std::move(a[i])` of a constant index; `ref`
// binds a reference. `String` is `toy::str`.
//
// Not ported:
// - subslice patterns (`[_y @ .., _, _]`): C++ has no binding of a run of elements; a span over them is a borrow,
//   and moving them is a loop of element moves, as move_same_element_twice.
// - moves out of a slice behind a reference (borrowck-move-out-of-vec-tail.rs): moves_out_of_borrows'
//   move_out_of_reference.
//
// Rust:      E0382, E0509, E0597.
// Prevents:  an element destroyed twice, or read after another owner took it; a field taken from a value whose
//            destructor still uses it; a reference kept past its referent's scope through a closure.
// Derived:   see rules B5, M1 and O1.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace ma {
struct two {
  toy::str a{1};
  toy::str b{1};
};
struct arr3 {
  two e[3];
};
inline void use(const toy::str &s) { sink(s.size()); }
inline void use(const two &t) { sink(t.a.size()); }
} // namespace ma

// case: bad move_same_element_twice
// borrowck/borrowck-move-out-from-array.rs (move_out_from_begin_and_end): `let [_, _, _x] = a; let [.., _y] = a;`
void bad_move_same_element_twice() {
  ma::arr3 a;
  ma::two x = std::move(a.e[2]);
  ma::two y = std::move(a.e[2]); // expect: reloco-borrow
  ma::use(x);
  ma::use(y);
}

// case: bad move_element_field_then_element
// borrowck/borrowck-move-out-from-array.rs (move_out_from_begin_field_and_end): `let [_, _, (_x, _)] = a;` then
// the whole third element.
void bad_move_element_field_then_element() {
  ma::arr3 a;
  toy::str x = std::move(a.e[2].a);
  ma::two y = std::move(a.e[2]); // expect: reloco-borrow
  ma::use(x);
  ma::use(y);
}

// case: bad borrow_moved_element
// borrowck/borrowck-move-out-from-array-use.rs (move_out_from_begin_and_end): `let [.., ref _y] = a;` after the
// element moved.
void bad_borrow_moved_element() {
  ma::arr3 a;
  ma::two x = std::move(a.e[2]);
  const ma::two &y = a.e[2]; // expect: reloco-borrow
  ma::use(x);
  ma::use(y);
}

// case: bad borrow_field_of_moved_element_field
// borrowck/borrowck-move-out-from-array-use.rs (move_out_from_begin_field_and_end_field)
void bad_borrow_field_of_moved_element_field() {
  ma::arr3 a;
  toy::str x = std::move(a.e[2].a);
  const toy::str &y = a.e[2].a; // expect: reloco-borrow
  ma::use(x);
  ma::use(y);
}

// case: good move_distinct_elements
// borrowck/borrowck-move-out-from-array.rs: moves of two distinct constant indices, `let [_x, _, _] = a;
// let [.., _y] = a;`
void good_move_distinct_elements() {
  ma::arr3 a;
  ma::two x = std::move(a.e[0]);
  ma::two y = std::move(a.e[2]);
  ma::use(x);
  ma::use(y);
  ma::use(a.e[1]);
}

// case: good move_distinct_fields_of_one_element
// borrowck/borrowck-move-out-from-array.rs, the other field of the element whose field moved.
void good_move_distinct_fields_of_one_element() {
  ma::arr3 a;
  toy::str x = std::move(a.e[2].a);
  toy::str y = std::move(a.e[2].b);
  ma::use(x);
  ma::use(y);
}

// case: bad assign_moved_element
// borrowck/borrowck-move-out-from-array-use.rs (move_out_and_assign_end): `a[2] = Default::default()` after the
// element moved out by a pattern (E0382: an index assigns into the array, which is partly moved).
void bad_assign_moved_element() {
  ma::arr3 a;
  ma::two x = std::move(a.e[2]);
  a.e[2] = ma::two{}; // expect: reloco-borrow
  ma::use(x);
}

namespace md {
// borrowck/borrowck-move-out-of-struct-with-dtor.rs: `struct S { f: String }` with `impl Drop`.
struct s {
  toy::str f{1};
  ~s() { sink(f.size()); }
};
inline s make() { return s{}; }
} // namespace md

// case: bad move_field_out_of_value_with_destructor
// borrowck/borrowck-move-out-of-struct-with-dtor.rs (move_in_let): `let S { f: _s } = S { .. };` (E0509).
void bad_move_field_out_of_value_with_destructor() {
  md::s v;
  toy::str f = std::move(v.f); // expect: reloco-borrow
  ma::use(f);
}

// case: bad move_field_out_of_temporary_with_destructor
// borrowck/borrowck-move-out-of-struct-with-dtor.rs (move_in_match)
void bad_move_field_out_of_temporary_with_destructor() {
  toy::str f = std::move(md::make().f); // expect: reloco-borrow
  ma::use(f);
}

// case: bad move_field_out_of_parameter_with_destructor
// borrowck/borrowck-move-out-of-struct-with-dtor.rs (move_in_fn_arg)
void bad_move_field_out_of_parameter_with_destructor(md::s v) {
  toy::str f = std::move(v.f); // expect: reloco-borrow
  ma::use(f);
}

// case: bad nested_closure_keeps_inner_local
// nll/closure-requirements/escape-upvar-nested.rs: the inner closure points `p` at `y`, which ends before `p` is
// read (E0597).
void bad_nested_closure_keeps_inner_local() {
  int x = 44;
  toy::ref<int> p(x);
  {
    int y = 22;
    auto closure = [&p, &y] {
      auto closure1 = [&p, &y] { p = toy::ref<int>(y); }; // expect: reloco-borrow
      closure1();
    };
    closure();
  }
  sink(p.get());
}

// case: good nested_closure_keeps_outer_local
// nll/closure-requirements/escape-upvar-nested.rs, with `y` declared where `p` is.
void good_nested_closure_keeps_outer_local() {
  int x = 44;
  int y = 22;
  toy::ref<int> p(x);
  {
    auto closure = [&p, &y] {
      auto closure1 = [&p, &y] { p = toy::ref<int>(y); };
      closure1();
    };
    closure();
  }
  sink(p.get());
}

// case: bad borrow_two_elements_mutably
// borrowck/borrowck-vec-pattern-nesting.rs contrast: indexing borrows the whole array, so `&mut a[0]` and `&mut a[1]`
// conflict (E0499); only patterns take elements apart.
void bad_borrow_two_elements_mutably() {
  int a[2] = {1, 2};
  int &x = a[0];
  int &y = a[1]; // expect: reloco-borrow @a
  x = 3;         // expect: reloco-borrow @a
  y = 4;
}

// case: bad use_any_element_after_moving_one
// borrowck/borrowck-move-out-from-array.rs: an element at a runtime index may be the moved one (E0382).
void bad_use_any_element_after_moving_one(int i) {
  ma::arr3 a;
  ma::two x = std::move(a.e[0]);
  ma::use(x);
  ma::use(a.e[i]); // expect: reloco-borrow
}

// case: good nested_closure_copies_the_capture
// nll/closure-requirements/escape-upvar-nested.rs contrast: the inner closure holds its own copy of `p`, so pointing
// that copy at `y` leaves the outer `p` alone.
void good_nested_closure_copies_the_capture() {
  int x = 44;
  toy::ref<int> p(x);
  {
    int y = 22;
    auto closure = [&p, &y] {
      auto closure1 = [p, &y]() mutable { p = toy::ref<int>(y); };
      closure1();
    };
    closure();
  }
  sink(p.get());
}
