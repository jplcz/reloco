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

// case: good closure_capturing_this_whose_result_reaches_only_its_argument run
// `[this]` lends the object only when the result reaches it (Rust infers a closure's result from its body), so the
// other captures stay free once the call returns.
namespace b7_this {
template <typename Make> toy::span<const int> call(Make &make, const toy::vec<int> &o) { return make(o); }
struct holder_t {
  toy::vec<int> mine;
  void use(const toy::vec<int> &other) {
    int count = 0;
    auto make = [this, &count](const toy::vec<int> &o) {
      ++count;
      sink(mine[0]);
      return toy::span<const int>(o);
    };
    const toy::span<const int> view = call(make, other);
    ++count;
    sink(view[0]);
    sink(count);
  }
};
} // namespace b7_this
void good_closure_capturing_this_whose_result_reaches_only_its_argument() {
  b7_this::holder_t h;
  h.mine.push(1);
  toy::vec<int> other;
  other.push(2);
  h.use(other);
}

// case: bad closure_capturing_this_whose_result_reaches_the_object
// The result is a view of a member: changing the member while the view lives is the conflict.
namespace b7_this {
struct grower_t {
  toy::vec<int> mine;
  void use(const toy::vec<int> &other) {
    auto make = [this](const toy::vec<int> &) { return toy::span<const int>(mine); };
    const toy::span<const int> view = call(make, other); // expect: reloco-borrow @a
    mine.push(1);                                        // expect: reloco-borrow @a
    sink(view[0]);
  }
};
} // namespace b7_this
void bad_closure_capturing_this_whose_result_reaches_the_object() {
  b7_this::grower_t g;
  toy::vec<int> other;
  g.use(other);
}

// case: good closure_handed_on_keeps_only_what_its_calls_return run
// A callee that only calls the closure (directly or through a helper it hands the closure to) keeps what the calls
// return, not every borrow the closure holds: the stored view borrows `other`, so `count` is free afterwards.
namespace b7_keep {
struct holder_t {
  toy::span<const int> kept;
};
template <typename Make> void keep(Make &make, holder_t &h) { h.kept = make(); }
template <typename Make> void keep_via(Make &make, holder_t &h) { keep(make, h); }
} // namespace b7_keep
void good_closure_handed_on_keeps_only_what_its_calls_return() {
  toy::vec<int> other;
  other.push(4);
  int count = 0;
  b7_keep::holder_t h;
  auto make = [&count, &other] {
    ++count;
    return toy::span<const int>(other);
  };
  b7_keep::keep_via(make, h);
  ++count;
  sink(h.kept[0]);
  sink(count);
}

// case: bad closure_handed_on_keeps_what_its_calls_return
// What the calls return is kept: growing `other` while the holder lives invalidates the view.
void bad_closure_handed_on_keeps_what_its_calls_return() {
  toy::vec<int> other;
  other.push(4);
  b7_keep::holder_t h;
  auto make = [&other] { return toy::span<const int>(other); };
  b7_keep::keep_via(make, h); // expect: reloco-borrow @a
  other.push(5);              // expect: reloco-borrow @a
  sink(h.kept[0]);
}

namespace b7_nested {
struct clock_t {
  int time = 0;
  int now() const { return time; }
};
// Calls what it is given with a value of its own, as a time limit around a wait does, and goes on using the clock.
template <typename F> int with_value(const clock_t &c, F &&f) {
  int own = 1;
  return f(own) + c.now();
}
inline int read(const clock_t &c, const int &n) { return c.time + n; }
inline int advance(clock_t &c, const int &n) { return c.time += n; }
} // namespace b7_nested

// case: good generic_closure_in_a_generic_closure_reads
// Both closures only read `c`, as their instantiations show; what the template of the inner one calls is not known.
int good_generic_closure_in_a_generic_closure_reads(const b7_nested::clock_t &c) {
  return with_value(c, [&](auto &s) { return with_value(c, [&](auto &t) { return read(c, t); }) + read(c, s); });
}

// case: bad generic_closure_in_a_generic_closure_writes
int bad_generic_closure_in_a_generic_closure_writes(b7_nested::clock_t &c) {
  return with_value(c, [&](auto &s) {                                 // expect: reloco-borrow @w
    return with_value(c, [&](auto &t) { return advance(c, t); }) + s; // expect: reloco-borrow @w
  });
}

namespace b7_indirect {
struct clock_t {
  int time = 0;
};
struct table_t {
  int (*read)(const clock_t &c) = nullptr;
  int (*advance)(clock_t &c) = nullptr;
};
struct reader_t {
  int operator()(const clock_t &c) const { return c.time; }
};
struct advancer_t {
  int operator()(clock_t &c) const { return ++c.time; }
  int by_name(clock_t &c) const { return ++c.time; }
};
} // namespace b7_indirect

// case: good closure_reads_through_a_function_pointer
// The type of the pointer says that the argument is only read (Rust: `fn(&Clock)`).
int good_closure_reads_through_a_function_pointer(const b7_indirect::clock_t &c, const b7_indirect::table_t &t) {
  const auto f = [&] { return t.read(c) + (*t.read)(c) + b7_indirect::reader_t()(c); };
  return f() + c.time;
}

// case: bad closure_writes_through_a_function_pointer
int bad_closure_writes_through_a_function_pointer(b7_indirect::clock_t &c, const b7_indirect::table_t &t) {
  const auto f = [&] { return t.advance(c); };
  return f(); // expect: reloco-borrow
}

// case: bad closure_writes_through_a_functor
int bad_closure_writes_through_a_functor(b7_indirect::clock_t &c, const b7_indirect::advancer_t &a) {
  const auto f = [&] { return a(c); };
  return f(); // expect: reloco-borrow
}

// case: bad closure_writes_through_a_member_function
int bad_closure_writes_through_a_member_function(b7_indirect::clock_t &c, const b7_indirect::advancer_t &a) {
  const auto f = [&] { return a.by_name(c); };
  return f(); // expect: reloco-borrow
}

// case: bad member_closure_writes_through_a_function_pointer
namespace b7_indirect {
struct owner_t {
  clock_t clock;
  int bad_call(const table_t &t) {
    const auto f = [this, &t] { return t.advance(clock); };
    return f(); // expect: reloco-borrow
  }
};
} // namespace b7_indirect
