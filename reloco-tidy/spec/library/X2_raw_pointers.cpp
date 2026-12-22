// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule X2: making a raw pointer is safe; using one is unsafe code. reloco::ptr::from_mut(x) is Rust's `&raw mut x`:
// the pointer keeps no borrow of x that conflicts with later uses of x, but x must outlive it. The operations on
// raw pointers (ptr::as_mut, ptr::read, ptr::write, ...) are unsafe functions.
//
// Rust:      `let p = &raw mut x; x = 2; unsafe { *p }`; core::ptr::{read, write, copy, ...} are unsafe fn.
// Prevents:  raw pointer operations outside unsafe code; dangling raw pointers to locals.
// Derived:   from the call: ptr::from_mut and ptr::from_ref are marked as giving a raw address.

// checks: reloco-borrow,reloco-send-sync,reloco-static-string,reloco-uninit,reloco-unsafe,reloco-annotation

#include "rules.hpp"

#include <reloco/ptr.hpp>

using rules::sink;

namespace x2 {
struct watch;
class record {
public:
  void attach(watch *w RELOCO_LIFETIME_CAPTURE_BY_THIS) { owner_ = w; } // stores the address; using it is unsafe code
  bool owned_by(const watch *w) const { return owner_ == w; }

private:
  watch *owner_ = nullptr;
};
struct watch {
  record data;
  int ready = 0;
  record &platform_data() RELOCO_LIFETIMEBOUND { return data; }
};
} // namespace x2

// case: good from_mut_holds_no_conflicting_borrow run
void good_from_mut_holds_no_conflicting_borrow() {
  int x = 1;
  int *const p = reloco::ptr::from_mut(x);
  x = 2; // Rust accepts a write while a raw pointer to x lives
  RELOCO_UNSAFE("p points to x, which is alive and not borrowed") { sink(reloco::ptr::as_mut(p)); }
}

// case: good self_registration_without_unsafe run
// An object links itself into its own member: taking the pointer needs no unsafe code and lends nothing.
void good_self_registration_without_unsafe() {
  x2::watch w;
  x2::watch *const self = reloco::ptr::from_mut(w);
  x2::record &d = w.platform_data();
  d.attach(self);
  w.ready = 1;
  sink(w.data.owned_by(self));
}

// case: bad address_of_needs_unsafe_without_helper
// The same without the helper: a raw pointer local set in safe code holds a real borrow.
void bad_address_of_needs_unsafe_without_helper() {
  x2::watch w;
  x2::watch *const self = &w;
  x2::record &d = w.platform_data(); // expect: reloco-borrow @a
  d.attach(self);                    // expect: reloco-borrow @a
}

// case: bad raw_pointer_outlives_its_target
void bad_raw_pointer_outlives_its_target() {
  int *p = nullptr;
  {
    int x = 1;
    p = reloco::ptr::from_mut(x); // expect: reloco-borrow @dies
  }
  RELOCO_UNSAFE("assumes x is alive: the borrow check shows it is not") { sink(*p); } // expect: reloco-borrow @dies
}

// case: bad read_outside_unsafe
void bad_read_outside_unsafe() {
  int x = 1;
  int *const p = reloco::ptr::from_mut(x);
  sink(reloco::ptr::read(p)); // expect: reloco-unsafe
}

// case: good read_and_write_in_unsafe run
void good_read_and_write_in_unsafe() {
  int x = 1;
  int y = 0;
  int *const px = reloco::ptr::from_mut(x);
  int *const py = reloco::ptr::from_mut(y);
  RELOCO_UNSAFE("px and py point to live ints") {
    reloco::ptr::write(py, reloco::ptr::read(px));
    reloco::ptr::swap(px, py);
    reloco::ptr::copy_nonoverlapping(px, py, 1);
  }
  sink(x + y);
}

// case: good same_object_compares_addresses run
void good_same_object_compares_addresses() {
  const int a = 1;
  const int b = 1;
  sink(reloco::ptr::same_object(a, a) && !reloco::ptr::same_object(a, b));
}
