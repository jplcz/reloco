// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B2: an argument the callee may change may not alias another argument of the same call, the object a member
// is called on included: while the call runs, the other arguments' borrows are held.
//
// Rust:      "cannot borrow `v` as immutable because it is also borrowed as mutable" in `v.extend(&v)`; a value
//            copied out before the call is fine (two-phase borrows: `v.push(v[0])`).
// Prevents:  a callee reading memory it frees or moves through the other parameter.
// Derived:   which parameters the callee writes, from its body (Facts::writesParam, writesObject).

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace b2 {
// Reads `x` after the first push may have moved the elements to new storage.
void append_twice(toy::vec<int> &dst, const int &x) {
  dst.push(x);
  dst.push(x);
}
// Walks `src` while it grows `dst`.
void append_all(toy::vec<int> &dst, toy::vec<int> &src) {
  for (int &x : src)
    dst.push(x);
}
} // namespace b2

// case: bad element_of_the_vector_it_grows run
void bad_element_of_the_vector_it_grows() {
  toy::vec<int> v;
  v.push(7);
  b2::append_twice(v, v[0]); // expect: reloco-borrow
  sink(v[2]);
}

// case: good copy_of_the_element run
void good_copy_of_the_element() {
  toy::vec<int> v;
  v.push(7);
  const int copy = v[0];
  b2::append_twice(v, copy);
  sink(v[2]);
}

// case: bad vector_appended_to_itself run
void bad_vector_appended_to_itself() {
  toy::vec<int> v;
  v.push(7);
  v.push(8);            // full: the first push in append_all moves the elements the loop still walks
  b2::append_all(v, v); // expect: reloco-borrow
  sink(static_cast<long>(v.size()));
}

// case: good vector_appended_from_another run
void good_vector_appended_from_another() {
  toy::vec<int> v;
  toy::vec<int> w;
  v.push(7);
  w.push(8);
  b2::append_all(v, w);
  sink(v[1]);
}

// case: good value_copied_before_the_call run
void good_value_copied_before_the_call() {
  toy::vec<int> v;
  v.push(7);
  v.push(v[0]);
  sink(v[1]);
}
