// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B1: while a borrow of an object is alive (a reference, pointer or view into it, or a value that carries
// one), the object may not be mutated, moved from or destroyed through any other path. A borrow lives from where it
// is created to its last use.
//
// Mutable borrows (Rust's exclusivity, kept where breaking it is a memory error):
//  * A write through a reference or pointer is a write to everything it borrows: it conflicts with every other
//    live borrow of that object, except the borrows it was itself derived from.
//  * A call that writes through one argument may not get another argument that borrows the same object (the
//    vector self-insert): the callee cannot know the two alias.
//  * Reading the object while a mutable borrow is alive is allowed (Rust rejects it): with the two rules above
//    such a read can no longer reach memory a write invalidates.
//
// Rust:      "cannot borrow `v` as mutable because it is also borrowed as immutable".
// Prevents:  use after free and stale reads when a mutation reallocates, destroys or replaces what a borrow
//            refers to.
// Derived:   which calls mutate from constness; what a result borrows from the callee (Rust's elision until
//            summaries exist: a member function's result borrows its object).

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace b1 {
inline toy::vec<int> numbers(int n) {
  toy::vec<int> v;
  for (int i = 0; i < n; ++i)
    v.push(i);
  return v;
}
} // namespace b1

// case: bad ref_then_push run
void bad_ref_then_push() {
  toy::vec<int> v = b1::numbers(1);
  int &r = v[0];
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(r);
}

// case: good push_then_ref run
void good_push_then_ref() {
  toy::vec<int> v = b1::numbers(1);
  for (int i = 0; i < 64; ++i)
    v.push(i);
  int &r = v[0];
  sink(r);
}

// case: good ref_dead_before_push run
void good_ref_dead_before_push() {
  toy::vec<int> v = b1::numbers(1);
  int &r = v[0];
  sink(r); // last use: the borrow ends here
  for (int i = 0; i < 64; ++i)
    v.push(i);
}

// case: bad pointer_then_clear run
void bad_pointer_then_clear() {
  toy::vec<int> v = b1::numbers(4);
  const int *p = &v[1];
  v.clear(); // expect: reloco-borrow
  sink(*p);
}

// case: bad iterator_loop_push run
void bad_iterator_loop_push() {
  toy::vec<int> v = b1::numbers(4);
  for (int *it = v.begin(); it != v.end(); ++it)
    if (*it == 3)
      v.push(9); // expect: reloco-borrow
}

// case: bad view_then_push run
void bad_view_then_push() {
  toy::vec<int> v = b1::numbers(1);
  toy::span<int> s(v);
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(s[0]);
}

// case: good read_owner_while_mutable_ref run
void good_read_owner_while_mutable_ref() {
  toy::vec<int> v = b1::numbers(4);
  int &r = v[0];
  sink(static_cast<long>(v.size())); // a read invalidates nothing
  r = 1;
}

// case: good shared_refs_then_read run
void good_shared_refs_then_read() {
  toy::vec<int> v = b1::numbers(4);
  const toy::vec<int> &cv = v;
  const int &a = cv[0];
  const int &b = cv[1];
  sink(a + b + static_cast<long>(cv.size()));
}

// case: bad owner_reset_under_pointer run
void bad_owner_reset_under_pointer() {
  toy::box<toy::str> b = toy::box<toy::str>::make(40);
  toy::str *raw = b.get();
  b.reset(); // expect: reloco-borrow
  sink(static_cast<long>(raw->size()));
}

// case: good owner_reset_after_use run
void good_owner_reset_after_use() {
  toy::box<toy::str> b = toy::box<toy::str>::make(40);
  toy::str *raw = b.get();
  sink(static_cast<long>(raw->size()));
  b.reset();
}

// case: bad c_str_then_reassign run
void bad_c_str_then_reassign() {
  toy::str s(40);
  const char *p = s.c_str();
  s = toy::str(80, 'y'); // expect: reloco-borrow
  sink(p[0]);
}

// case: good borrow_reassigned_to_new_target run
void good_borrow_reassigned_to_new_target() {
  toy::vec<int> a = b1::numbers(1);
  toy::vec<int> b = b1::numbers(1);
  int *p = &a[0];
  sink(*p);
  p = &b[0]; // the old borrow of `a` is gone
  for (int i = 0; i < 64; ++i)
    a.push(i);
  sink(*p);
}

// case: bad borrow_on_one_branch run
void bad_borrow_on_one_branch() {
  toy::vec<int> a = b1::numbers(1);
  toy::vec<int> b = b1::numbers(1);
  int *p = &b[0];
  if (rules::zero_int() == 0)
    p = &a[0];
  for (int i = 0; i < 64; ++i)
    a.push(i); // expect: reloco-borrow
  sink(*p);
}

// case: bad write_through_alias_while_borrowed run
void bad_write_through_alias_while_borrowed() {
  toy::vec<int> v = b1::numbers(1);
  toy::vec<int> &m = v;
  int &e = v[0];
  for (int i = 0; i < 64; ++i)
    m.push(i); // expect: reloco-borrow
  sink(e);
}

// case: good write_through_iterator_of_alias run
void good_write_through_iterator_of_alias() {
  toy::vec<int> v = b1::numbers(4);
  toy::vec<int> &m = v;
  for (int *it = m.begin(); it != m.end(); ++it)
    *it += 1; // writes an element through a borrow derived from `m`; nothing is invalidated
  sink(static_cast<long>(m.size()));
}

// case: good iterator_loop_writes run
void good_iterator_loop_writes() {
  toy::vec<int> v = b1::numbers(4);
  for (int *it = v.begin(); it != v.end(); ++it)
    *it = static_cast<int>(v.size()); // reads `v` while `it` is alive
  sink(v[0]);
}

namespace b1 {
inline void push_copies(toy::vec<int> &into, const int &x) {
  for (int i = 0; i < 64; ++i)
    into.push(x);
}
inline long size_plus(toy::vec<int> &of, const int &x) { return static_cast<long>(of.size()) + x; }
} // namespace b1

// case: bad mutable_argument_overlaps_borrowed_argument run
void bad_mutable_argument_overlaps_borrowed_argument() {
  toy::vec<int> v = b1::numbers(1);
  b1::push_copies(v, v[0]); // expect: reloco-borrow
  sink(v[1]);
}

// case: good mutable_argument_with_unrelated_borrow run
void good_mutable_argument_with_unrelated_borrow() {
  toy::vec<int> v = b1::numbers(1);
  toy::vec<int> w = b1::numbers(1);
  b1::push_copies(v, w[0]);
  sink(v[1]);
}

// case: good overlapping_arguments_callee_only_reads run
void good_overlapping_arguments_callee_only_reads() {
  toy::vec<int> v = b1::numbers(2);
  sink(b1::size_plus(v, v[1])); // `of` is a non-const reference, but `size_plus` never writes through it
}
