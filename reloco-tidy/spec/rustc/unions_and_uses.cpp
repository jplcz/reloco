// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// rustc's tests of borrows of union members, and of uses of a variable, a field or a box while a mutable borrow of
// it is alive (rust-lang/rust, tests/ui/borrowck and tests/ui/union; MIT or Apache-2.0). Each case names the
// upstream test it comes from. A union's members share one storage: a borrow of one member is a borrow of every
// member (Rust: "cannot borrow `u` (via `u.b`)"), while the fields of a struct member stay distinct from each other.
// Reading a union member is unsafe in Rust and in reloco, so union code sits in unsafe blocks; the borrow rules
// hold there all the same. `&mut T` is `T &` written through (rule B1), `Box<T>` is `toy::box<T>`.
//
// Not ported:
// - assigning a `&mut` binding inside an index expression or a match guard
//   (dont-kill-shallow-borrows-on-child-writes.rs): a C++ reference cannot be rebound, and C++ has no match guards.
//
// Rust:      E0382, E0499, E0502, E0503, E0506.
// Prevents:  a write through one union member while a borrow of another member reads the same bytes; reading a
//            value while a mutable borrow of it is still used.
// Derived:   see rules B1 and B2.

// checks: reloco-borrow

#include "../core/toy.hpp"
#include "rules.hpp"

#include <utility>

using rules::sink;

namespace un {
union u8u64 {
  unsigned char a;
  unsigned long long b;
};
struct pair8 {
  unsigned char a;
  unsigned short b;
};
union nested {
  pair8 s;
  unsigned c;
};
inline void read(const unsigned char &x) { sink(x); }
inline void write(unsigned char &x) { x += 1; }
struct A {
  int a = 1;
  int b = 2;
};
struct B {
  int a = 1;
  toy::box<int> b = toy::box<int>::make(2);
};
} // namespace un

// case: good union_member_borrowed_twice_shared
// union/borrowck-union-borrow.rs: `&u.a` twice, `&u.a` then a copy of `u.a`, `&u.a` then `&u.b` or `u.b`.
void good_union_member_borrowed_twice_shared() {
  un::u8u64 u;
  u.b = 0;
  RULES_UNSAFE("u.b was written last; reading u.a reads its low byte, which every value has") {
    const unsigned char &ra = u.a;
    const unsigned char &ra2 = u.a;
    const unsigned char a = u.a;
    const unsigned long long &rb = u.b;
    un::read(ra);
    un::read(ra2);
    sink(static_cast<int>(a + rb));
  }
}

// case: bad union_member_lent_while_shared
// union/borrowck-union-borrow.rs: `&u.a` then `&mut u.a` (E0502).
void bad_union_member_lent_while_shared() {
  un::u8u64 u;
  u.b = 0;
  RULES_UNSAFE("u.b was written last; u.a is its low byte") {
    const unsigned char &ra = u.a; // expect: reloco-borrow @a
    un::write(u.a);                // expect: reloco-borrow @a
    un::read(ra);                  // expect: reloco-borrow @a
  }
}

// case: bad union_member_assigned_while_shared
// union/borrowck-union-borrow.rs: `&u.a` then `u.a = 1` (E0506).
void bad_union_member_assigned_while_shared() {
  un::u8u64 u;
  u.b = 0;
  RULES_UNSAFE("u.b was written last; u.a is its low byte") {
    const unsigned char &ra = u.a; // expect: reloco-borrow @a
    u.a = 1;                       // expect: reloco-borrow @a
    un::read(ra);                  // expect: reloco-borrow @a
  }
}

// case: bad other_union_member_assigned_while_shared
// union/borrowck-union-borrow.rs: `&u.a` then `u.b = 1`: the other member is the same storage (E0506).
void bad_other_union_member_assigned_while_shared() {
  un::u8u64 u;
  u.b = 0;
  RULES_UNSAFE("u.b was written last; u.a is its low byte") {
    const unsigned char &ra = u.a; // expect: reloco-borrow @a
    u.b = 1;                       // expect: reloco-borrow @a
    un::read(ra);                  // expect: reloco-borrow @a
  }
}

// case: bad other_union_member_read_while_lent
// union/borrowck-union-borrow.rs: `&mut u.a` then `u.b` (E0503).
void bad_other_union_member_read_while_lent() {
  un::u8u64 u;
  u.b = 0;
  RULES_UNSAFE("u.b was written last; u.a is its low byte") {
    unsigned char &ra = u.a;     // expect: reloco-borrow @a
    sink(static_cast<int>(u.b)); // expect: reloco-borrow @a
    un::write(ra);               // expect: reloco-borrow @a
  }
}

// case: bad other_union_member_lent_twice
// union/borrowck-union-borrow.rs: `&mut u.a` then `&mut u.b` (E0499).
void bad_other_union_member_lent_twice() {
  un::u8u64 u;
  u.b = 0;
  RULES_UNSAFE("u.b was written last; u.a is its low byte") {
    unsigned char &rma = u.a;      // expect: reloco-borrow @a
    unsigned long long &rmb = u.b; // expect: reloco-borrow @a
    rmb = 2; // expect: reloco-borrow @a
    un::write(rma); // expect: reloco-borrow @a
  }
}

// case: good struct_member_fields_of_union_distinct
// union/borrowck-union-borrow-nested.rs: `&mut u.s.a` then `u.s.b`: two fields of the struct member.
void good_struct_member_fields_of_union_distinct() {
  un::nested u;
  u.s = un::pair8{0, 1};
  RULES_UNSAFE("u.s was written last") {
    unsigned char &ra = u.s.a;
    sink(u.s.b);
    un::write(ra);
  }
}

// case: bad union_member_beside_struct_member_read_while_lent
// union/borrowck-union-borrow-nested.rs: `&mut u.s.a` then `u.c` (E0503).
void bad_union_member_beside_struct_member_read_while_lent() {
  un::nested u;
  u.s = un::pair8{0, 1};
  RULES_UNSAFE("u.s was written last; u.c reads the same bytes") {
    unsigned char &ra = u.s.a;   // expect: reloco-borrow @a
    sink(static_cast<int>(u.c)); // expect: reloco-borrow @a
    un::write(ra);               // expect: reloco-borrow @a
  }
}

// case: bad variable_copied_while_lent
// borrowck/borrowck-use-mut-borrow.rs (var_copy_after_var_borrow, var_copy_after_field_borrow)
void bad_variable_copied_while_lent() {
  un::A x;
  int &p = x.a; // expect: reloco-borrow @a
  un::A y = x;  // expect: reloco-borrow @a
  p = 3;        // expect: reloco-borrow @a
  sink(y.a);
}

// case: bad field_copied_while_variable_lent
// borrowck/borrowck-use-mut-borrow.rs (field_copy_after_var_borrow, fu_field_copy_after_var_borrow)
void bad_field_copied_while_variable_lent() {
  un::A x;
  un::A &p = x; // expect: reloco-borrow @a
  sink(x.a);    // expect: reloco-borrow @a
  p.a = 3;      // expect: reloco-borrow @a
}

// case: bad field_copied_while_field_lent
// borrowck/borrowck-use-mut-borrow.rs (field_copy_after_field_borrow, fu_field_copy_after_field_borrow)
void bad_field_copied_while_field_lent() {
  un::A x;
  int &p = x.a;    // expect: reloco-borrow @a
  un::A y{x.a, 3}; // expect: reloco-borrow @a
  p = 4;           // expect: reloco-borrow @a
  sink(y.a);
}

// case: good other_field_copied_while_field_lent
// borrowck/borrowck-use-mut-borrow.rs, reading the field that is not lent.
void good_other_field_copied_while_field_lent() {
  un::A x;
  int &p = x.a;
  sink(x.b);
  p = 4;
}

// case: bad box_read_while_lent
// borrowck/borrowck-use-mut-borrow.rs (var_deref_after_var_borrow)
void bad_box_read_while_lent() {
  auto x = toy::box<int>::make(1);
  toy::box<int> &p = x; // expect: reloco-borrow @a
  sink(*x);             // expect: reloco-borrow @a
  *p = 2;               // expect: reloco-borrow @a
}

// case: bad field_box_read_while_variable_lent
// borrowck/borrowck-use-mut-borrow.rs (field_deref_after_var_borrow)
void bad_field_box_read_while_variable_lent() {
  un::B x;
  un::B &p = x; // expect: reloco-borrow @a
  sink(*x.b);   // expect: reloco-borrow @a
  p.a = 3;      // expect: reloco-borrow @a
}

// case: bad field_box_read_while_field_lent
// borrowck/borrowck-use-mut-borrow.rs (field_deref_after_field_borrow)
void bad_field_box_read_while_field_lent() {
  un::B x;
  toy::box<int> &p = x.b; // expect: reloco-borrow @a
  sink(*x.b);             // expect: reloco-borrow @a
  *p = 3;                 // expect: reloco-borrow @a
}

namespace un45157 {
struct s {
  unsigned char a = 0;
  unsigned char b = 0;
};
struct z {
  unsigned char c = 0;
  unsigned char d = 0;
};
union u {
  s sv;
  z zv;
};
} // namespace un45157

// case: bad field_of_other_union_member_borrowed
// nll/issue-45157.rs: `&mut u.s.a` written, then `&u.z.c`: the first bytes of both members (E0502).
void bad_field_of_other_union_member_borrowed() {
  un45157::u u{};
  RULES_UNSAFE("u.sv was built last; u.zv.c reads the same byte as u.sv.a") {
    unsigned char &mref = u.sv.a; // expect: reloco-borrow @a
    mref = 22;
    const unsigned char &nref = u.zv.c; // expect: reloco-borrow @a
    un::write(mref);                    // expect: reloco-borrow @a
    un::read(nref);
  }
}

namespace un57100 {
struct leaf {
  unsigned char l1 = 0;
  unsigned char l2 = 0;
};
union second {
  leaf s1;
  leaf s2;
};
union first {
  leaf f1;
  leaf f2;
  second f3;
};
struct root {
  unsigned char r1 = 3;
  first r2;
};
} // namespace un57100

// case: bad nested_union_members_overlap
// nll/issue-57100.rs (nested_union): `&mut r.r2.f3.s1.l1` written, then `&r.r2.f3.s2.l1` (E0502).
void bad_nested_union_members_overlap() {
  un57100::root r{};
  RULES_UNSAFE("r.r2.f3 was built last; both leaves share its bytes") {
    unsigned char &mref = r.r2.f3.s1.l1; // expect: reloco-borrow @a
    mref = 22;
    const unsigned char &nref = r.r2.f3.s2.l1; // expect: reloco-borrow @a
    un::write(mref);                           // expect: reloco-borrow @a
    un::read(nref);
  }
}

// case: bad outer_union_members_overlap
// nll/issue-57100.rs (first_union): `&mut r.r2.f2.l1` written, then `&r.r2.f1.l1` (E0502).
void bad_outer_union_members_overlap() {
  un57100::root r{};
  RULES_UNSAFE("r.r2 holds a leaf in its first bytes, whichever member was written") {
    unsigned char &mref = r.r2.f2.l1; // expect: reloco-borrow @a
    mref = 22;
    const unsigned char &nref = r.r2.f1.l1; // expect: reloco-borrow @a
    un::write(mref);                        // expect: reloco-borrow @a
    un::read(nref);
  }
}

// case: good union_beside_field_of_root
// nll/issue-57100.rs: `r.r1` is a field of the struct beside the union, distinct from it.
void good_union_beside_field_of_root() {
  un57100::root r{};
  RULES_UNSAFE("r.r2 holds a leaf") {
    unsigned char &mref = r.r2.f2.l1;
    sink(r.r1);
    un::write(mref);
  }
}
