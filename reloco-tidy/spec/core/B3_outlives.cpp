// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B3: a borrow may not be used after the object it borrows is destroyed: at the end of its scope, at the end
// of the full expression for a temporary, or when its owner frees it.
//
// Rust:      "`x` does not live long enough", "temporary value dropped while borrowed".
// Prevents:  use after scope, use after free.
// Derived:   scopes and temporaries from the code; what a value borrows from how it was made.
//
// An outlives error may be reported where the borrow is created or where it is used (@dies groups both).

#include "rules.hpp"
#include "toy.hpp"

#include <algorithm>
#include <bit>

using rules::sink;

// case: bad pointer_to_inner_scope run
void bad_pointer_to_inner_scope() {
  const toy::str *p = nullptr;
  {
    const toy::str s(40);
    p = &s; // expect: reloco-borrow @dies
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink((*p)[0]);
  } // expect: reloco-borrow @dies
}

// case: good pointer_within_scope run
void good_pointer_within_scope() {
  const toy::str s(40);
  const toy::str *p = &s;
  RULES_UNSAFE("p points to s, which is alive") { sink((*p)[0]); }
}

// case: bad reference_to_temporary_member run
namespace b3_temp {
struct box {
  toy::vec<int> items;
  box() { items.push(1); }
  const toy::vec<int> &get() const { return items; }
};
} // namespace b3_temp
void bad_reference_to_temporary_member() {
  const toy::vec<int> &v = b3_temp::box().get(); // expect: reloco-borrow @dies
  sink(v[0]);                                    // expect: reloco-borrow @dies
}

// case: bad c_str_of_temporary run
void bad_c_str_of_temporary() {
  const char *p = toy::str(40).c_str(); // expect: reloco-borrow @dies
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(p[0]);
  } // expect: reloco-borrow @dies
}

// case: good temporary_used_in_full_expression run
void good_temporary_used_in_full_expression() {
  RULES_UNSAFE("the temporary lives to the end of the full expression") { sink(*toy::str(40).c_str()); }
}

// case: bad view_of_vector_in_inner_scope run
void bad_view_of_vector_in_inner_scope() {
  toy::span<int> s;
  {
    toy::vec<int> v;
    v.push(1);
    s = toy::span<int>(v); // expect: reloco-borrow @dies
  }
  sink(s[0]); // expect: reloco-borrow @dies
}

// case: bad struct_field_outlives_target run
namespace b3_field {
struct cursor {
  const toy::str *at = nullptr;
};
} // namespace b3_field
void bad_struct_field_outlives_target() {
  b3_field::cursor c;
  {
    const toy::str s(40);
    RULES_UNSAFE("assumes the pointer stays valid: the borrow check shows it does not") {
      c.at = &s; // expect: reloco-borrow @dies
    }
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink((*c.at)[0]);
  } // expect: reloco-borrow @dies
}

// case: bad reference_member_to_temporary run
namespace b3_refmember {
struct holder {
  const toy::str &s;
  explicit holder(const toy::str &x) : s(x) {}
};
} // namespace b3_refmember
void bad_reference_member_to_temporary() {
  const b3_refmember::holder h(toy::str(40)); // expect: reloco-borrow @dies
  sink(h.s[0]);                               // expect: reloco-borrow @dies
}

// case: good reference_member_to_local run
void good_reference_member_to_local() {
  const toy::str text(40);
  const b3_refmember::holder h(text);
  sink(h.s[0]);
}

// case: bad loop_keeps_pointer_to_iteration_local run
void bad_loop_keeps_pointer_to_iteration_local() {
  const toy::str *last = nullptr;
  for (int i = 0; i < 2; ++i) {
    if (last)
      RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
        sink((*last)[0]);
      } // expect: reloco-borrow @dies
    const toy::str s(40);
    last = &s; // expect: reloco-borrow @dies
  }
}

// A view's lifetimebound names what the view borrows, as a method of `&'a [T]` returns `'a`: what it hands out
// outlives a temporary view, but not the viewed storage.
namespace b3_view {
template <typename T> class [[gsl::Pointer]] view {
public:
  RULES_UNSAFE("p points to n live elements the caller keeps alive")
  view(T *p, int n) : p_(p), n_(n) {}
  T *data() const [[clang::lifetimebound]] { return p_; }
  T &first() const [[clang::lifetimebound]] {
    RULES_UNSAFE("the view is never empty here") { return *p_; }
  }

private:
  T *p_;
  int n_;
};
template <typename T> class [[gsl::Pointer]] text {
public:
  text(const view<T> &v) : p_(v.data()) {} // keeps what the view borrows, not the view
  T *data() const [[clang::lifetimebound]] { return p_; }

private:
  T *p_;
};
} // namespace b3_view

// case: good item_of_a_temporary_view run
void good_item_of_a_temporary_view() {
  RULES_UNSAFE("storage holds two ints") {
    int storage[2] = {1, 2};
    int &first = b3_view::view<int>(storage, 2).first();
    sink(first);
  }
}

// case: good view_built_from_a_temporary_view run
void good_view_built_from_a_temporary_view() {
  RULES_UNSAFE("storage holds two ints") {
    int storage[2] = {1, 2};
    const b3_view::text<int> t = b3_view::view<int>(storage, 2);
    sink(*t.data());
  }
}

// case: bad item_of_a_view_outlives_the_storage run
void bad_item_of_a_view_outlives_the_storage() {
  int *first = nullptr;
  {
    RULES_UNSAFE("storage holds two ints") {
      int storage[2] = {1, 2};
      first = b3_view::view<int>(storage, 2).data(); // expect: reloco-borrow @dies
    }
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*first);
  } // expect: reloco-borrow @dies
}

// case: good pointer_from_an_address
// An address cast to a pointer (Rust's `addr as *const u8`) borrows nothing, not even the temporary the address was.
void good_pointer_from_an_address(unsigned long from, unsigned long to, unsigned long start) {
  RULES_UNSAFE("both addresses name live buffers of 16 bytes") {
    const auto *const source = std::bit_cast<const std::byte *>(from + start);
    auto *const target = std::bit_cast<std::byte *>(to + start);
    std::copy(source, source + 16, target);
  }
}

// case: bad pointer_cast_keeps_its_borrow
// The bits of a pointer still point where they did: a bit_cast copy borrows what the pointer borrowed.
const std::byte *bad_pointer_cast_keeps_its_borrow() {
  const long local = 4;
  const long *const address = &local; // expect: reloco-borrow @dies
  RULES_UNSAFE("a byte pointer may alias any object") {
    return std::bit_cast<const std::byte *>(address); // expect: reloco-borrow @dies
  }
}

// case: good extended_temporary_lives_to_its_scope run
// A reference keeps the object an expression made alive to the end of its own scope (Rust extends `let r = &f();`
// the same way), a range-for's range included.
namespace b3_extended {
toy::vec<int> numbers() {
  toy::vec<int> v;
  v.push(3);
  return v;
}
} // namespace b3_extended
void good_extended_temporary_lives_to_its_scope() {
  const toy::vec<int> &v = b3_extended::numbers();
  sink(v[0]);
  auto &&w = b3_extended::numbers();
  w.push(4);
  sink(w[1]);
}

// case: bad borrow_outlives_an_extended_temporary run
void bad_borrow_outlives_an_extended_temporary() {
  const int *p = nullptr;
  {
    const toy::vec<int> &v = b3_extended::numbers(); // expect: reloco-borrow @dies
    p = &v[0];
  }
  RULES_UNSAFE("assumes the pointer is still valid: the borrow check shows it is not") {
    sink(*p);
  } // expect: reloco-borrow @dies
}

// A member of what a call hands out (`got->bytes` through an `operator->` that is no owner's) carries what the object
// it lies in does, as `got.as_ref().unwrap().bytes` in Rust.
namespace b3m {
struct [[gsl::Pointer]] piece {
  toy::span<int> bytes;
};
class outcome {
public:
  outcome(piece p) : value_(p), good_(true) {}
  const piece *operator->() const [[clang::lifetimebound]] { return &value(); }
  const piece &value() const [[clang::lifetimebound]] { return value_; }
  explicit operator bool() const { return good_; }

  int code = 0;

private:
  piece value_;
  bool good_;
};
inline outcome read(toy::span<int> in [[clang::lifetimebound]]) { return outcome(piece{in}); }
struct [[gsl::Pointer]] reader {
  toy::span<int> rest;
  explicit reader(toy::span<int> in [[clang::lifetimebound]]) : rest(in) {}
};
} // namespace b3m

// case: bad member_through_the_arrow_of_a_result
int bad_member_through_the_arrow_of_a_result() {
  toy::vec<int> other;
  b3m::reader all{toy::span<int>(other)};
  {
    toy::vec<int> v;
    const b3m::outcome got = b3m::read(toy::span<int>(v)); // expect: reloco-borrow @member
    all = b3m::reader(got->bytes);
  } // expect: reloco-borrow @member
  return all.rest[0];
}

// case: good member_through_the_arrow_of_a_result_in_time
int good_member_through_the_arrow_of_a_result() {
  toy::vec<int> v;
  const b3m::outcome got = b3m::read(toy::span<int>(v));
  const b3m::reader all(got->bytes);
  return all.rest[0];
}

// Which place gets the value is decided as the program runs: it may be any of them.

// case: bad stored_in_one_of_two
int bad_stored_in_one_of_two(bool first) {
  toy::vec<int> one;
  toy::vec<int> two;
  toy::span<int> a{one};
  toy::span<int> b{two};
  {
    toy::vec<int> v;
    (first ? a : b) = toy::span<int>(v); // expect: reloco-borrow @chosen
  } // expect: reloco-borrow @chosen
  return a[0] + b[0];
}

// case: bad stored_in_a_member_of_one_of_two
int bad_stored_in_a_member_of_one_of_two(bool first) {
  toy::vec<int> one;
  toy::vec<int> two;
  b3m::piece a{toy::span<int>(one)};
  b3m::piece b{toy::span<int>(two)};
  {
    toy::vec<int> v;
    (first ? a : b).bytes = toy::span<int>(v); // expect: reloco-borrow @chosen_member
  } // expect: reloco-borrow @chosen_member
  return b.bytes[0];
}

// case: bad one_of_two_written_while_borrowed
int bad_one_of_two_written_while_borrowed(bool first) {
  int a = 1;
  int b = 2;
  const int &r = b;
  (first ? a : b) = 3; // expect: reloco-borrow
  return r;
}

// case: good stored_in_one_of_two_in_time
int good_stored_in_one_of_two(bool first) {
  toy::vec<int> v;
  toy::vec<int> one;
  toy::vec<int> two;
  toy::span<int> a{one};
  toy::span<int> b{two};
  (first ? a : b) = toy::span<int>(v);
  return a[0] + b[0];
}
