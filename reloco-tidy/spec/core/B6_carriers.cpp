// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B6: a value that carries borrows passes them on to whatever keeps it, and still uses them when it is
// destroyed: a buffer returns its memory to the heap it came from, so the heap must outlive the buffer. A type
// that only owns what it points to (it frees it) carries no borrows.
//
// Rust:      Vec<T, &'a Heap>; Box<T>, String and Box<dyn Error> borrow nothing; drop is a use (drop check).
// Prevents:  a destructor or later use reaching a dead allocator, arena or callback target.
// Derived:   a pointer member is owned when the class releases it (delete, or passed to a function that does,
//            through accessors and deleters); any other pointer or reference member is a borrow.

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace b6 {
inline toy::vec<int> numbers(int n) {
  toy::vec<int> v;
  for (int i = 0; i < n; ++i)
    v.push(i + 1);
  return v;
}
inline toy::unique<toy::str> label(const toy::vec<int> &v) { return toy::unique<toy::str>::make(v.size()); }

// Shaped like a test framework's assertion result: a flag and an owned message.
struct verdict {
  bool ok = false;
  toy::unique<toy::str> message;
};
inline verdict compare(const int &a, const int &b) {
  verdict r;
  r.ok = a == b;
  if (!r.ok)
    r.message = toy::unique<toy::str>::make(3);
  return r;
}
} // namespace b6

// case: bad buffer_used_after_its_heap run
void bad_buffer_used_after_its_heap() {
  toy::box<toy::buf<int>> b;
  {
    toy::heap h;
    b = toy::box<toy::buf<int>>::make(h, 4); // expect: reloco-borrow @dies
  }
  sink((*b)[0]); // expect: reloco-borrow @dies
}

// case: bad buffer_destroyed_after_its_heap run
void bad_buffer_destroyed_after_its_heap() {
  toy::box<toy::buf<int>> b;
  {
    toy::heap h;
    b = toy::box<toy::buf<int>>::make(h, 4); // expect: reloco-borrow
  }
} // the buffer returns its memory to the dead heap here

// case: good buffer_within_heap_scope run
void good_buffer_within_heap_scope() {
  toy::heap h;
  toy::buf<int> b(h, 4);
  b[0] = 1;
  sink(b[0]);
}

// case: good owner_from_temporary_argument run
void good_owner_from_temporary_argument() {
  const toy::unique<toy::str> l = b6::label(b6::numbers(3));
  sink((*l)[0]);
}

// case: good result_with_owned_message run
void good_result_with_owned_message() {
  const b6::verdict v = b6::compare(static_cast<int>(b6::numbers(2).size()), 2);
  sink(v.ok ? 1 : 0);
}
