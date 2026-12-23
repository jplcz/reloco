// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B7: a closure borrows what it captures by reference from its creation for as long as the closure (or anything
// holding it) lives, so the captures must outlive it. The borrow is mutable when the body writes the capture, and
// then exclusive (B1): nothing else may read, borrow or write the capture while the closure lives. A capture the
// body only reads is borrowed shared: it may be read meanwhile but not written. Calling the closure does what its
// body does to the captures.
//
// Rust:      closures borrow their captures from creation; an FnMut captures by &mut.
// Prevents:  calling a closure after a captured local died; a call invalidating a reference into a capture.
// Derived:   captures and the closure body.

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

// case: bad closure_outlives_capture run
void bad_closure_outlives_capture() {
  toy::fn<long()> f;
  {
    toy::str s(40);
    f = [&s]() { return static_cast<long>(s.size()); }; // expect: reloco-borrow @dies
  }
  sink(f()); // expect: reloco-borrow @dies
}

// case: good closure_captures_copy run
void good_closure_captures_copy() {
  toy::fn<long()> f;
  {
    toy::str s(40);
    const long n = static_cast<long>(s.size());
    f = [n]() { return n; };
  }
  sink(f());
}

// case: bad call_invalidates_reference run
void bad_call_invalidates_reference() {
  toy::vec<int> v;
  v.push(7);
  auto grow = [&v]() {
    for (int i = 0; i < 64; ++i)
      v.push(i);
  };
  int &r = v[0]; // expect: reloco-borrow @a
  grow();        // expect: reloco-borrow @a
  sink(r);
}

// case: good call_before_reference run
void good_call_before_reference() {
  toy::vec<int> v;
  v.push(7);
  auto grow = [&v]() {
    for (int i = 0; i < 64; ++i)
      v.push(i);
  };
  grow();
  int &r = v[0];
  sink(r);
}

// case: good reading_closure_with_shared_reference run
void good_reading_closure_with_shared_reference() {
  toy::vec<int> v;
  v.push(7);
  auto size = [&v]() { return static_cast<long>(v.size()); };
  const int &r = static_cast<const toy::vec<int> &>(v)[0];
  sink(size() + r);
}

// case: bad mutation_between_calls
// The closure borrows `v` from its creation (Rust's capture), not only while it is called.
void bad_mutation_between_calls() {
  toy::vec<int> v;
  v.push(7);
  auto first = [&v]() { return v[0]; };
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(first());
}

// case: good closure_made_after_mutation run
void good_closure_made_after_mutation() {
  toy::vec<int> v;
  v.push(7);
  for (int i = 0; i < 64; ++i)
    v.push(i);
  auto first = [&v]() { return v[0]; };
  sink(first());
}

// case: bad result_of_call_outlives_mutation run
void bad_result_of_call_outlives_mutation() {
  toy::vec<int> v;
  v.push(7);
  auto first = [&v]() -> int & { return v[0]; };
  int &r = first();
  for (int i = 0; i < 64; ++i)
    v.push(i); // expect: reloco-borrow
  sink(r);
}

// A cursor over a string: what it hands out borrows the string, not the cursor.
class cursor {
public:
  explicit cursor(const toy::str &s [[clang::lifetimebound]]) : s_(s) {}
  const toy::str &text() const { return s_; }

private:
  const toy::str &s_;
};

// A closure's result carries only what its body returns from a capture: here what the cursor borrows (the string),
// so the result outlives the cursor (Rust: `|| c.text()` returns `&'s Str`, not a borrow of `c`).
const toy::str &text_through_closure(const toy::str &s [[clang::lifetimebound]]) {
  cursor c{s};
  auto f = [&c]() -> const toy::str & { return c.text(); };
  return f();
}

// case: good closure_result_borrows_what_capture_borrows run
void good_closure_result_borrows_what_capture_borrows() {
  toy::str s(8);
  sink(static_cast<long>(text_through_closure(s).size()));
}

// case: bad closure_result_borrows_capture
const cursor &cursor_through_closure(const toy::str &s [[clang::lifetimebound]]) {
  cursor c{s};
  auto f = [&c]() -> const cursor & { return c; };
  return f(); // expect: reloco-borrow
}

// case: good closure_over_a_reference_to_one_field
// A closure capturing a reference to one field (Rust 2021 captures `ep.ring` alone) leaves the other fields usable
// between its calls.
namespace b7 {
struct ring_t {
  int n = 0;
  void push(int v) { n += v; }
};
struct endpoint {
  ring_t ring;
  int max_packet = 8;
};
} // namespace b7
void good_closure_over_a_reference_to_one_field() {
  b7::endpoint ep;
  auto &ring = ep.ring;
  auto put = [&ring](int v) { ring.push(v); };
  put(1);
  sink(ep.max_packet);
  put(2);
}

// case: bad closure_over_a_reference_while_the_field_is_written
// The field it writes is still borrowed between its calls.
void bad_closure_over_a_reference_while_the_field_is_written() {
  b7::endpoint ep;
  auto &ring = ep.ring;
  auto put = [&ring](int v) { ring.push(v); };
  put(1);
  ep.ring.n = 0; // expect: reloco-borrow
  put(2);
}

// case: good closure_capturing_this_lends_the_object
// `[this]` copies the pointer: what its result reaches is the enclosing object, which the closure borrows (Rust's
// `move || self.x` with `self: &Self`), not the closure itself. A holder built from the result may outlive the
// closure.
namespace b7 {
class [[gsl::Pointer]] ref_t {
public:
  explicit ref_t(const int &x [[clang::lifetimebound]]) : x_(x) {}
  int get() const { return x_; }

private:
  const int &x_;
};
struct owner_t {
  int x = 3;
  template <typename Make> static ref_t build(Make make) { return make(); }
  ref_t view() const [[clang::lifetimebound]] {
    return build([this] { return ref_t(x); });
  }
};
} // namespace b7
void good_closure_capturing_this_lends_the_object() {
  const b7::owner_t o;
  const b7::ref_t r = o.view();
  sink(r.get());
}

// case: good closure_called_where_made_returns_an_unrelated_view run
// Rust infers a closure's result from its body: a view of other memory borrows nothing of the captures, so the
// captured vector may grow while the view lives.
void good_closure_called_where_made_returns_an_unrelated_view() {
  toy::vec<int> v;
  v.push(7);
  toy::vec<int> other;
  other.push(8);
  const toy::span<const int> view = [&v, &other] {
    sink(v[0]);
    return toy::span<const int>(other);
  }();
  v.push(9);
  sink(view[0]);
}

// case: bad closure_called_where_made_returns_a_view_of_its_capture
// The same closure returning a view of the capture: growing the vector invalidates it.
void bad_closure_called_where_made_returns_a_view_of_its_capture() {
  toy::vec<int> v;
  v.push(7);
  const toy::span<const int> view = [&v] { return toy::span<const int>(v); }(); // expect: reloco-borrow @a
  v.push(9);                                                                    // expect: reloco-borrow @a
  sink(view[0]);
}
