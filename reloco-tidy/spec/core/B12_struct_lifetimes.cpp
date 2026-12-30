// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B12: a value built from several borrows keeps each in its own part, and what is read from one part carries
// only that part's borrow: a binding of an output and an input span hands out a writable view of the output while a
// view of the input is alive, as long as nothing else borrows the output.
//
// Rust:      struct Pair<'a, 'b> { a: &'a mut [i32], b: &'b [i32] } with fn first(&self) -> &'a [i32]: one lifetime
//            parameter per borrow, each tracked on its own.
// Prevents:  nothing more than B1 and B3 do; without it, every part of the value seems to borrow everything.
// Derived:   where a constructor (or a function returning the value) keeps each argument, down to the leaf member
//            (a reference, pointer or view) that holds it; which leaf a member function's result reads from.

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace b12 {
template <typename A, typename B> class [[gsl::Pointer]] pair_view {
public:
  pair_view(toy::span<A> a, toy::span<B> b) : a_(a), b_(b) {}
  toy::span<A> first() const { return a_; }
  toy::span<B> second() const { return b_; }

private:
  toy::span<A> a_;
  toy::span<B> b_;
};

inline pair_view<int, int> both(toy::vec<int> &a, toy::vec<int> &b) {
  return pair_view<int, int>(toy::span<int>(a), toy::span<int>(b));
}

inline toy::vec<int> filled(int n) {
  toy::vec<int> v;
  for (int i = 0; i < n; ++i)
    v.push(i);
  return v;
}
} // namespace b12

// case: good write_one_part_while_reading_another run
void good_write_one_part_while_reading_another() {
  toy::vec<int> out = b12::filled(2);
  toy::vec<int> in = b12::filled(2);
  const auto p = b12::both(out, in);
  const auto dst = p.first();
  const auto src = p.second();
  dst[0] = src[1];
  sink(src[0]);
}

// case: good parts_of_a_copy_keep_their_borrows run
void good_parts_of_a_copy_keep_their_borrows() {
  toy::vec<int> out = b12::filled(2);
  toy::vec<int> in = b12::filled(2);
  const auto p = b12::both(out, in);
  const auto copy = p;
  const auto dst = copy.first();
  const auto src = copy.second();
  dst[0] = src[1];
  sink(src[0]);
}

// case: bad change_the_borrowed_part_while_it_is_read run
void bad_change_the_borrowed_part_while_it_is_read() {
  toy::vec<int> out = b12::filled(2);
  toy::vec<int> in = b12::filled(2);
  const auto p = b12::both(out, in);
  const auto src = p.second();
  in.push(7); // expect: reloco-borrow
  sink(src[0]);
}

// case: bad part_outlives_what_it_borrows run
void bad_part_outlives_what_it_borrows() {
  toy::vec<int> out = b12::filled(2);
  toy::span<int> dst;
  {
    toy::vec<int> in = b12::filled(2);
    const auto p = b12::both(in, out); // expect: reloco-borrow @dies
    dst = p.first();
  } // expect: reloco-borrow @dies
  sink(dst[0]);
}

// case: bad two_views_of_one_part
void bad_two_views_of_one_part() {
  toy::vec<int> out = b12::filled(2);
  toy::vec<int> in = b12::filled(2);
  const auto p = b12::both(out, in);
  const auto dst = p.first();
  const auto again = p.first();
  dst[0] = 1; // expect: reloco-borrow
  sink(again[0]);
}

namespace b12 {
struct wire {
  const int &speed;
};
class [[gsl::Pointer]] device {
public:
  explicit device(const wire &w [[clang::lifetimebound]]) : wire_(w) {}
  int step() { return ++steps_ * wire_.speed; }

private:
  const wire &wire_;
  int steps_ = 0;
};
class [[gsl::Pointer]] meter {
public:
  explicit meter(device &d [[clang::lifetimebound]]) : device_(d) {}
  int read() { return device_.step(); }

private:
  device &device_;
};
class [[gsl::Pointer]] filler {
public:
  explicit filler(const toy::span<int> &s [[clang::lifetimebound]]) : into_(s) {}
  void fill() { into_[0] = ++count_; }

private:
  const toy::span<int> &into_;
  int count_ = 0;
};
class [[gsl::Pointer]] feeder {
public:
  explicit feeder(filler &f [[clang::lifetimebound]]) : filler_(f) {}
  void feed() { filler_.fill(); }

private:
  filler &filler_;
};
} // namespace b12

// Rust: `device: &'a mut Device<'b>` holds `&'b Wire<'c>`: the mutable borrow is of the device alone.
// case: good read_what_a_mutably_borrowed_part_borrows_shared run
void good_read_what_a_mutably_borrowed_part_borrows_shared() {
  const int speed = 3;
  const b12::wire w{speed};
  b12::device d(w);
  b12::meter m(d);
  sink(m.read());
  sink(speed + w.speed);
  sink(m.read());
}

// case: bad change_what_a_part_borrows_shared
void bad_change_what_a_part_borrows_shared() {
  int speed = 3;
  const b12::wire w{speed};
  b12::device d(w);
  b12::meter m(d);
  sink(m.read());
  speed = 4; // expect: reloco-borrow
  sink(m.read());
}

// case: bad use_a_mutably_borrowed_device
void bad_use_a_mutably_borrowed_device() {
  const int speed = 3;
  const b12::wire w{speed};
  b12::device d(w);
  b12::meter m(d);
  sink(m.read());
  sink(d.step()); // expect: reloco-borrow
  sink(m.read());
}

// A view writes through const access, unlike a Rust reference: behind `const span<int> &` the elements stay lent
// mutably.
// case: bad write_through_a_view_behind_const
void bad_write_through_a_view_behind_const() {
  toy::vec<int> v = b12::filled(2);
  const toy::span<int> s(v);
  b12::filler f(s);
  b12::feeder x(f);
  x.feed();
  sink(v[0]); // expect: reloco-borrow
  x.feed();
}
