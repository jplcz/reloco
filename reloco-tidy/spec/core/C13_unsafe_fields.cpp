// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C13: a field whose value outside code may not set freely is an unsafe field, as in Rust's unsafe-fields
// proposal: a public field of an unsafe field type. Raw pointers and C arrays are unsafe field types, and so is a
// class with a public field of one (the unsafety propagates outward). Outside the field's own class, writing it is
// unsafe code: assigning, incrementing, calling a non-const member, handing out a mutable reference or address, or
// initializing it in an aggregate with a value other than null. Reading it is safe (using what it points to is
// unsafe already). Inside its class the members keep the invariant, so a safe member may rely on it, as Vec's methods
// rely on its private pointer.
//
// C arrays carry no bounds: declaring one outside unsafe code is unsafe code too. reloco::array and span carry theirs,
// and so does a reference to an array, `T (&a)[N]`, which stays safe.
// A member may carry the mark itself, `RELOCO_UNSAFE("why") T items_[N];`, since a member cannot sit in a block.
// Such a marked public field states the invariant its class keeps (reloco::array's storage): touching that field
// stays unsafe, but it does not make its class an unsafe field type, so writing a whole value of the class is safe.
//
// Rust:      unsafe fields (RFC 3458), privacy as the boundary of an unsafe invariant; [T; N] and slices carry their
//            length.
// Prevents:  a dangling or wild pointer planted from outside into a type whose methods trust it; unbounded buffers.
// Derived:   the unsafe field types from the class definitions; nothing is declared.

// checks: reloco-unsafe

#include "rules.hpp"

using rules::sink;

namespace c13 {
struct link {
  link *next = nullptr; // a public raw pointer: link is an unsafe field type
  int value = 0;
  void attach(link &n) { next = &n; } // its own member: allowed
};
struct holder {
  link head; // a public field of an unsafe field type: holder is one too
  int count = 0;
};
class guarded {
public:
  void point_at(int &x) { at_ = &x; }
  int read() const {
    RULES_UNSAFE("at_ is private, set only by point_at to a live int") { return at_ != nullptr ? *at_ : 0; }
  }

private:
  int *at_ = nullptr;
};
} // namespace c13

// case: bad assign_public_pointer_field
void bad_assign_public_pointer_field(c13::link &a, c13::link &b) {
  a.next = &b; // expect: reloco-unsafe
}

// case: bad mutable_reference_to_public_pointer_field
void bad_mutable_reference_to_public_pointer_field(c13::link &a) {
  c13::link *&slot = a.next; // expect: reloco-unsafe
  sink(slot != nullptr);
}

// case: bad aggregate_init_of_public_pointer_field
void bad_aggregate_init_of_public_pointer_field(c13::link &b) {
  const c13::link a{&b, 1}; // expect: reloco-unsafe
  sink(a.value);
}

// case: bad assign_class_with_public_pointer_field
void bad_assign_class_with_public_pointer_field(c13::holder &h, const c13::link &other) {
  h.head = other; // expect: reloco-unsafe
}

// case: bad write_through_nested_public_fields
void bad_write_through_nested_public_fields(c13::holder &h, c13::link &n) {
  h.head.next = &n; // expect: reloco-unsafe
}

// case: good read_public_pointer_field_and_set_other_fields
void good_read_public_pointer_field_and_set_other_fields(c13::holder &h) {
  h.count = 2;
  h.head.value = 3;
  sink(h.head.next == nullptr);
  const c13::link empty{};
  const c13::link null_link{nullptr, 4};
  sink(empty.value + null_link.value);
}

// case: good copy_in_braces
struct copy_in_braces {
  static c13::holder make() { return {}; }
  c13::holder kept{make()}; // the class's own copy, not its fields one by one
};
void good_copy_in_braces(const c13::link &a) {
  const c13::link same{a};
  const copy_in_braces c;
  sink(same.value + c.kept.count);
}

// case: good members_of_the_class_set_it
void good_members_of_the_class_set_it(c13::link &a, c13::link &b) { a.attach(b); }

// case: good private_pointer_behind_safe_methods
void good_private_pointer_behind_safe_methods() {
  int x = 5;
  c13::guarded g;
  g.point_at(x);
  sink(g.read());
}

// case: good write_in_unsafe_block
void good_write_in_unsafe_block(c13::link &a, c13::link &b) {
  RULES_UNSAFE("b outlives a's use of the link") { a.next = &b; }
}

// case: bad c_array_local
void bad_c_array_local() {
  int buf[4] = {1, 2, 3, 4}; // expect: reloco-unsafe
  sink(buf[0]);
}

// case: bad c_array_member_and_parameter
namespace c13 {
struct table {
  int cells[2] = {0, 0}; // expect: reloco-unsafe
};
inline int first_cell(const int (&cells)[2]) { return cells[0]; } // the reference carries the bound
inline int first_of_decayed(const int cells[2]) {                 // expect: reloco-unsafe
  RULES_UNSAFE("callers pass at least one int") { return cells[0]; }
}
} // namespace c13
void bad_c_array_member_and_parameter() {
  const c13::table t;
  sink(c13::first_cell(t.cells));
  sink(c13::first_of_decayed(t.cells));
}

// case: good marked_c_array_member
namespace c13 {
template <typename T, int N> struct fixed {
  RULES_UNSAFE("indexed only through at(), which checks the bound") T items[N] = {};
  T at(int i) const {
    if (i < 0 || i >= N)
      return T();
    RULES_UNSAFE("i is in [0, N), checked above") { return items[i]; }
  }
};
} // namespace c13
void good_marked_c_array_member() {
  const c13::fixed<int, 3> f;
  sink(f.at(1));
}

// case: good c_array_in_unsafe_block
void good_c_array_in_unsafe_block() {
  RULES_UNSAFE("a scratch buffer indexed with constants") {
    int scratch[2] = {7, 8};
    sink(scratch[0] + scratch[1]);
  }
}

// case: good assign_class_whose_unsafe_field_is_marked
namespace c13 {
struct counters {
  fixed<int, 4> per_kind; // its only unsafe field is marked: fixed is not an unsafe field type
  int total = 0;
};
} // namespace c13
void good_assign_class_whose_unsafe_field_is_marked(c13::counters &c) {
  c.per_kind = {};
  c.total = 0;
  sink(c.per_kind.at(0));
}

// case: bad write_marked_pointer_field_from_outside
namespace c13 {
struct cursor {
  RULES_UNSAFE("null or an element of the table its owner set it to") int *at = nullptr;
};
struct reader {
  cursor pos; // cursor's only unsafe field is marked: reader may be written whole
};
} // namespace c13
void bad_write_marked_pointer_field_from_outside(c13::reader &r, int &x) {
  r.pos = c13::cursor{};
  r.pos.at = &x; // expect: reloco-unsafe
}
