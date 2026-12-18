// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A1: a function whose result borrows an argument lends that argument to the caller: the caller may not let
// it die or change while the result is used. A result that does not borrow an argument (a copy, an owner of new
// memory, a scalar) is independent of it, whatever the argument was.
//
// Rust:      fn first<'a>(v: &'a Vec<T>) -> &'a T; a result type without lifetimes borrows nothing.
// Prevents:  use after free of a result that refers into a temporary or a dead local.
// Derived:   from the callee's body: which arguments each `return` refers into, through the calls it makes.

#include "rules.hpp"
#include "toy.hpp"

using rules::sink;

namespace a1 {
inline toy::vec<int> numbers(int n) {
  toy::vec<int> v;
  for (int i = 0; i < n; ++i)
    v.push(i + 1);
  return v;
}
inline const int &first(const toy::vec<int> &v) { return v[0]; }
inline const int &first_again(const toy::vec<int> &v) { return first(v); }
inline toy::span<int> all(toy::vec<int> &v) { return toy::span<int>(v); }
inline const int &keep_first(const toy::vec<int> &keep, const toy::vec<int> &scratch) {
  sink(static_cast<long>(scratch.size()));
  return keep[0];
}
inline toy::str describe(const toy::vec<int> &v) { return toy::str(v.size() + 1, 'n'); }
inline toy::unique<int> boxed_first(const toy::vec<int> &v) { return toy::unique<int>::make(v[0]); }
} // namespace a1

// case: bad reference_result_outlives_argument run
void bad_reference_result_outlives_argument() {
  const int *p = nullptr;
  {
    const toy::vec<int> v = a1::numbers(2);
    p = &a1::first(v); // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*p);
  } // expect: reloco-borrow @dies
}

// case: bad reference_result_of_temporary run
void bad_reference_result_of_temporary() {
  const int &r = a1::first(a1::numbers(2)); // expect: reloco-borrow @dies
  sink(r);                                  // expect: reloco-borrow @dies
}

// case: bad result_through_helper run
void bad_result_through_helper() {
  const int &r = a1::first_again(a1::numbers(2)); // expect: reloco-borrow @dies
  sink(r);                                        // expect: reloco-borrow @dies
}

// case: bad view_result_outlives_argument run
void bad_view_result_outlives_argument() {
  toy::span<int> s;
  {
    toy::vec<int> v = a1::numbers(2);
    s = a1::all(v); // expect: reloco-borrow @dies
  }
  sink(s[0]); // expect: reloco-borrow @dies
}

// case: good result_borrows_other_argument run
void good_result_borrows_other_argument() {
  const toy::vec<int> v = a1::numbers(2);
  const int &r = a1::keep_first(v, a1::numbers(3)); // the temporary is only read
  sink(r);
}

// case: good owned_result_outlives_argument run
void good_owned_result_outlives_argument() {
  toy::str d(1);
  {
    const toy::vec<int> v = a1::numbers(2);
    d = a1::describe(v); // new memory, sized from the argument
  }
  sink(d[0]);
}

// case: good owner_of_copy_outlives_temporary run
void good_owner_of_copy_outlives_temporary() {
  const toy::unique<int> b = a1::boxed_first(a1::numbers(2)); // a copy of an element, owned by the result
  sink(*b);
}

// case: good scalar_result_of_temporary run
void good_scalar_result_of_temporary() {
  const long n = static_cast<long>(a1::numbers(3).size());
  sink(n);
}

namespace a1 {
// An iterator over a vector, and an adaptor that takes the iterator by value, as iterator chains do.
struct skipping;
struct cursor {
  const int *at;
  const int *end;
  skipping skip(int step) const;
  skipping skip_by_copy(int step) const;
};
struct skipping {
  cursor inner;
  int step;
  int first() const {
    RULES_UNSAFE("a cursor is built over a live, non-empty range") { return *inner.at; }
  }
};
inline skipping make_skipping(cursor c, int step) {
  RULES_UNSAFE("c's pointers come from a live cursor") { return skipping{c, step}; }
}
inline skipping cursor::skip(int step) const {
  RULES_UNSAFE("this cursor's pointers bound a live range") { return skipping{*this, step}; }
}
inline skipping cursor::skip_by_copy(int step) const { return make_skipping(*this, step); }
inline cursor walk(const toy::vec<int> &v) {
  RULES_UNSAFE("one past the last element of v is a valid end pointer") {
    return cursor{v.data(), v.data() + v.size()};
  }
}
} // namespace a1

// case: good adaptor_copies_temporary_iterator run
void good_adaptor_copies_temporary_iterator() {
  const toy::vec<int> v = a1::numbers(3);
  const a1::skipping s = a1::walk(v).skip_by_copy(1); // a copy of the temporary cursor: borrows `v` only
  sink(s.first());
}

// case: bad adaptor_outlives_iterated_vector run
void bad_adaptor_outlives_iterated_vector() {
  const a1::skipping s = a1::walk(a1::numbers(3)).skip(1); // expect: reloco-borrow @dies
  sink(s.first());                                         // expect: reloco-borrow @dies
}

namespace a1 {
// A slot holding a view, read through a reference to it: a copy of the view carries what the view borrows.
struct slot {
  toy::span<int> view;
  toy::span<int> &get() { return view; }
};
inline slot slot_of(toy::vec<int> &v) { return slot{toy::span<int>(v)}; }
} // namespace a1

// case: good copy_out_of_reference_to_temporary run
void good_copy_out_of_reference_to_temporary() {
  toy::vec<int> v = a1::numbers(3);
  const toy::span<int> s = a1::slot_of(v).get(); // copies the view; the temporary slot may die
  sink(s[0]);
}

// case: bad copy_out_of_reference_outlives_vector run
void bad_copy_out_of_reference_outlives_vector() {
  toy::span<int> s;
  {
    toy::vec<int> v = a1::numbers(3);
    s = a1::slot_of(v).get(); // expect: reloco-borrow @dies
  }
  sink(s[0]); // expect: reloco-borrow @dies
}

namespace a1 {
// A pointer wrapper converting from a derived wrapper: the conversion copies the pointer, so the new wrapper
// carries what the old one points at, not the old wrapper itself.
struct base {
  int value = 1;
};
struct derived : base {};
template <typename T> struct ptr {
  T *at = nullptr;
  ptr() = default;
  explicit ptr(T *p) : at(p) {}
  template <typename U> ptr(const ptr<U> &other) : at(other.at) {} // NOLINT(google-explicit-constructor)
};
} // namespace a1

// case: good converted_pointer_outlives_source_reset run
void good_converted_pointer_outlives_source_reset() {
  a1::derived d;
  a1::ptr<a1::derived> p(&d);
  const a1::ptr<const a1::base> b = p; // derived to base, and to const
  p = a1::ptr<a1::derived>();
  RULES_UNSAFE("b points to d, which is alive") { sink(b.at->value); }
}

// case: bad converted_pointer_outlives_target run
void bad_converted_pointer_outlives_target() {
  a1::ptr<const a1::base> b;
  {
    a1::derived d;
    a1::ptr<a1::derived> p(&d); // expect: reloco-borrow @dies
    b = p;
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(b.at->value);
  } // expect: reloco-borrow @dies
}

// A handle built from `this` through a by-value wrapper still points at the object: the wrapper is copied, not the
// object.
namespace a1 {
struct counter;
class [[gsl::Pointer]] wrapped {
public:
  explicit wrapped(counter *p [[clang::lifetimebound]]) : p_(p) {}
  counter *get() const { return p_; }

private:
  counter *p_;
};
class [[gsl::Pointer]] watcher {
public:
  explicit watcher(wrapped w) : w_(w) {}
  int read() const;

private:
  wrapped w_;
};
struct counter {
  int n = 4;
  watcher watch() &[[clang::lifetimebound]] { return watcher(wrapped(this)); }
};
inline int watcher::read() const {
  RULES_UNSAFE("a watcher is made by counter::watch and borrows that counter") { return w_.get()->n; }
}
} // namespace a1

// case: good watcher_within_counter_scope run
void good_watcher_within_counter_scope() {
  a1::counter c;
  const a1::watcher w = c.watch();
  sink(w.read());
}

// case: bad watcher_outlives_counter run
void bad_watcher_outlives_counter() {
  a1::wrapped none(nullptr);
  a1::watcher w(none);
  {
    a1::counter c;
    w = c.watch(); // expect: reloco-borrow @dies
  }
  sink(w.read()); // expect: reloco-borrow @dies
}

// case: bad hinted_result_outlives_object
// A written lifetimebound binds callers whatever the body shows, as a Rust signature does: the hint can only add a
// borrow, also where the body returns memory the object does not hold.
namespace a1 {
struct hinted {
  const int &slot() [[clang::lifetimebound]] {
    static const int s = 0;
    return s;
  }
};
} // namespace a1
void bad_hinted_result_outlives_object() {
  const int *p = nullptr;
  {
    a1::hinted h;
    p = &h.slot(); // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*p);
  } // expect: reloco-borrow @dies
}
