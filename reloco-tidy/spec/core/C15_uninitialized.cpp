// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C15: a variable is initialized before it is used, on every path. A local whose declaration leaves it
// indeterminate (a scalar or pointer without an initializer, or a class whose default initialization leaves a
// member indeterminate) must be assigned as a whole before anything else touches it.
//
//  * Reading it (its value, a member's value, a copy, a by-copy capture) before then is an error everywhere,
//    unsafe code included: no proof makes an indeterminate value meaningful.
//  * Handing it out before then (its address, a mutable reference, a member write, an out-parameter) is allowed
//    only in unsafe code, as MaybeUninit::as_mut_ptr is in Rust: the unsafe code vouches that the memory gets
//    initialized, and from there the variable counts as initialized.
//
// A constructor initializes every member and base it builds: one whose default initialization would leave it
// indeterminate needs a default member initializer, a written initializer, or an assignment as a whole at the
// start of the body, before anything else touches the object. A member marked RELOCO_UNSAFE is raw storage the
// class initializes by other means (a MaybeUninit field); reading a union member is unsafe code's concern (C14).
//
// Rust:      E0381, use of a possibly-uninitialized binding; MaybeUninit for memory initialized by other means;
//            E0063, a struct expression that leaves a field out.
// Prevents:  reading indeterminate values, which is undefined behaviour.
// Derived:   from the control flow: every path from the declaration to the use is checked.

// checks: reloco-uninit,reloco-unsafe

#include "rules.hpp"

using rules::sink;

namespace c15 {
struct point {
  int x;
  int y;
};
struct ready {
  int x = 0;
  int y = 0;
};
inline void fill(int &out) { out = 7; }
inline bool flip(int n) { return n % 2 == 0; }
} // namespace c15

// case: bad read_before_assignment
void bad_read_before_assignment() {
  int x;
  sink(x); // expect: reloco-uninit
}

// case: bad assigned_on_one_path
void bad_assigned_on_one_path(int n) {
  int x;
  if (c15::flip(n))
    x = 1;
  sink(x); // expect: reloco-uninit
}

// case: bad assigned_in_a_loop_that_may_not_run
void bad_assigned_in_a_loop_that_may_not_run(int n) {
  int last;
  for (int i = 0; i < n; ++i)
    last = i;
  sink(last); // expect: reloco-uninit
}

// case: bad member_read_of_indeterminate_class
void bad_member_read_of_indeterminate_class() {
  c15::point p;
  sink(p.x); // expect: reloco-uninit
}

// case: bad read_in_unsafe_block
void bad_read_in_unsafe_block() {
  int x;
  RULES_UNSAFE("an unsafe block does not make an indeterminate value meaningful") {
    sink(x); // expect: reloco-uninit
  }
}

// case: bad captured_by_copy
void bad_captured_by_copy() {
  int x;
  auto f = [x] { return x; }; // expect: reloco-uninit
  sink(f());
}

// case: bad handed_out_before_assignment
void bad_handed_out_before_assignment() {
  int x;
  c15::fill(x); // expect: reloco-uninit
  sink(x);
}

// case: bad member_write_before_whole_assignment
void bad_member_write_before_whole_assignment() {
  c15::point p;
  p.x = 1; // expect: reloco-uninit
  p.y = 2;
  sink(p.x + p.y);
}

// case: good assigned_on_every_path
void good_assigned_on_every_path(int n) {
  int x;
  if (c15::flip(n))
    x = 1;
  else
    x = 2;
  sink(x);
}

// case: good initialized_declarations
void good_initialized_declarations() {
  int x = 0;
  int y{};
  c15::point p{};
  c15::point q = {1, 2};
  const c15::ready r;
  c15::point s;
  s = q;
  sink(x + y + p.x + q.y + r.x + s.x);
}

// case: good out_parameter_in_unsafe_block
void good_out_parameter_in_unsafe_block() {
  int x;
  RULES_UNSAFE("fill writes its argument before anything reads it") { c15::fill(x); }
  sink(x);
}

// case: good unevaluated_use
void good_unevaluated_use() {
  int x;
  sink(static_cast<int>(sizeof(x)));
  x = 3;
  sink(x);
}

// case: bad constructor_leaves_a_member_indeterminate
namespace c15_counter {
struct counter {
  int hits;
  int misses = 0;
  counter() {} // expect: reloco-uninit
};
} // namespace c15_counter
void bad_constructor_leaves_a_member_indeterminate() { sink(c15_counter::counter().misses); }

// case: good member_in_the_initializer_list
namespace c15_listed {
struct counter {
  int hits;
  counter() : hits(0) {}
};
} // namespace c15_listed
void good_member_in_the_initializer_list() { sink(c15_listed::counter().hits); }

// case: good member_assigned_at_the_start_of_the_body
namespace c15_assigned {
struct counter {
  int hits;
  int misses;
  explicit counter(int n) {
    hits = n;
    misses = 0;
    sink(hits);
  }
};
} // namespace c15_assigned
void good_member_assigned_at_the_start_of_the_body() { sink(c15_assigned::counter(3).misses); }

// case: bad object_used_before_its_member_is_assigned
namespace c15_used {
struct counter {
  int hits;
  int read() const { return hits; }
  counter() { // expect: reloco-uninit
    sink(read());
    hits = 0;
  }
};
} // namespace c15_used
void bad_object_used_before_its_member_is_assigned() { sink(c15_used::counter().hits); }

// case: bad member_of_an_indeterminate_class
namespace c15_outer {
struct outer {
  c15::point at;
  outer() {} // expect: reloco-uninit
};
} // namespace c15_outer
void bad_member_of_an_indeterminate_class() {
  c15_outer::outer o;
  o.at = {1, 2};
  sink(o.at.x);
}

// case: bad base_left_indeterminate
namespace c15_base {
struct derived : c15::point {
  derived() {} // expect: reloco-uninit
};
} // namespace c15_base
void bad_base_left_indeterminate() {
  c15_base::derived d;
  d.x = 1;
  sink(d.x);
}

// case: good base_in_the_initializer_list
namespace c15_base_ok {
struct derived : c15::point {
  derived() : c15::point{1, 2} {}
};
} // namespace c15_base_ok
void good_base_in_the_initializer_list() { sink(c15_base_ok::derived().x); }

// case: good raw_storage_marked_unsafe
namespace c15_raw {
struct raw_storage {
  RULES_UNSAFE("raw storage: the class writes an int there before it reads one") alignas(int) unsigned char bytes[4];
  raw_storage() {}
};
} // namespace c15_raw
void good_raw_storage_marked_unsafe() { sink(static_cast<int>(sizeof(c15_raw::raw_storage))); }

// case: good union_member_left_to_unsafe_code
namespace c15_union {
struct tagged {
  union {
    int i;
    float f;
  } value;
  tagged() {}
};
} // namespace c15_union
void good_union_member_left_to_unsafe_code() { sink(static_cast<int>(sizeof(c15_union::tagged))); }
