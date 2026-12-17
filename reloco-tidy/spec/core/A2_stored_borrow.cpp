// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A2: a constructor or member function that stores a borrow carried by a parameter into the object makes the
// object borrow the argument: the argument must outlive the object, or the next store that replaces the borrow.
// A parameter that is only read, or copied into memory the object owns, is not stored.
//
// Rust:      struct Cursor<'a> { at: &'a str }; fn watch(&mut self, s: &'a str).
// Prevents:  the object reaching through a pointer, view or callback whose target died.
// Derived:   from the body: a member initialiser or assignment of a value that flows from the parameter.

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace a2 {
struct cursor {
  const toy::str *at;
  explicit cursor(const toy::str &s) : at(&s) {}
  char peek() const { return (*at)[0]; }
};
struct copied {
  toy::str own;
  explicit copied(const toy::str &s) : own(s.size(), s[0]) {}
};
struct watcher {
  const toy::str *at = nullptr;
  long seen = 0;
  void watch(const toy::str &s) { at = &s; }
  void count(const toy::str &s) { seen += static_cast<long>(s.size()); }
  char peek() const { return (*at)[0]; }
};
} // namespace a2

// case: bad constructor_stores_temporary run
void bad_constructor_stores_temporary() {
  const a2::cursor c = a2::cursor(toy::str(40)); // expect: reloco-borrow @dies
  sink(c.peek()); // expect: reloco-borrow @dies
}

// case: good constructor_copies_argument run
void good_constructor_copies_argument() {
  const a2::copied c = a2::copied(toy::str(40));
  sink(c.own[0]);
}

// case: bad member_stores_argument run
void bad_member_stores_argument() {
  a2::watcher w;
  {
    const toy::str s(40);
    w.watch(s); // expect: reloco-borrow @dies
  }
  sink(w.peek()); // expect: reloco-borrow @dies
}

// case: good member_reads_argument run
void good_member_reads_argument() {
  a2::watcher w;
  {
    const toy::str s(40);
    w.count(s);
  }
  sink(w.seen);
}

// case: good stored_borrow_dropped_by_reassignment run
void good_stored_borrow_dropped_by_reassignment() {
  a2::watcher w;
  {
    const toy::str s(40);
    w.watch(s);
    sink(w.peek());
    w = a2::watcher(); // the whole object is replaced: nothing it stored survives
  }
  sink(w.seen);
}

// Storing a second borrow does not release the first: like a Rust struct with one lifetime, the object borrows
// both for as long as it lives. (Telling which member a store replaces would need member-level tracking.)

namespace a2 {
// A list of borrowed strings: splicing moves the other list's borrows in; it does not borrow the other list.
struct shelf {
  const toy::str *items[4] = {};
  int n = 0;
  void put(const toy::str &s) { items[n++] = &s; }
  void take_all(shelf &from) {
    for (int i = 0; i < from.n; ++i)
      items[n++] = from.items[i];
    from.n = 0;
  }
};
} // namespace a2

// case: good splice_stores_what_argument_carries run
void good_splice_stores_what_argument_carries() {
  const toy::str a(8);
  a2::shelf dst;
  {
    a2::shelf src;
    src.put(a);
    dst.take_all(src);
  } // `src` dies; `dst` holds borrows of `a`, not of `src`
  sink((*dst.items[0])[0]);
}

// case: bad splice_carries_short_borrow run
void bad_splice_carries_short_borrow() {
  a2::shelf dst;
  {
    const toy::str a(8);
    a2::shelf src;
    src.put(a); // expect: reloco-borrow @dies
    dst.take_all(src);
  }
  sink((*dst.items[0])[0]); // expect: reloco-borrow @dies
}
