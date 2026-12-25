// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule X1: the one exemption is unsafe code, as Rust's `unsafe`: a RELOCO_UNSAFE("reason") block. It permits the
// unsafe operations (raw pointer dereference, pointer arithmetic, raw allocation, calls to unsafe functions); it
// switches no other check off, so a borrow error inside it is still reported. A RELOCO_UNSAFE function makes calling
// it unsafe, not its body: the body marks its own unsafe operations with blocks (Rust 2024). A function is unsafe
// only by its mark: not by its name or namespace. A single report may be silenced with NOLINT and a reason.
//
// Rust:      unsafe blocks and unsafe fn; the borrow checker runs inside both. Edition 2024: unsafe_op_in_unsafe_fn
//            is denied, so an unsafe fn's body needs its own unsafe blocks.
// Derived:   nothing: the mark is the only annotation the analyzer trusts without checking.

#include "rules.hpp"

#include <reloco/lifetime.hpp>

#include <vector>

using rules::sink;

// case: good unsafe_block_permits_raw_dereference run
void good_unsafe_block_permits_raw_dereference() {
  const std::vector<int> v(1, 7);
  const int *p = v.data();
  RELOCO_UNSAFE("p points to the first element of v, which is unchanged") { sink(*p); }
}

// case: bad unsafe_block_is_still_borrow_checked
void bad_unsafe_block_is_still_borrow_checked() {
  std::vector<int> v(1, 7);
  const int &r = v.at(0);
  RELOCO_UNSAFE("wrongly assumes push_back keeps r valid") {
    v.push_back(8); // expect: reloco-borrow
  }
  sink(r);
}

// case: good unsafe_function_called_from_unsafe_block run
RELOCO_UNSAFE("callers pass a non-null pointer to a live int") inline int read_raw(const int *p) {
  RELOCO_UNSAFE("callers pass a non-null pointer to a live int") { return *p; }
}
void good_unsafe_function_called_from_unsafe_block() {
  const int x = 4;
  RELOCO_UNSAFE("&x is a live int") { sink(read_raw(&x)); }
}

// case: bad unsafe_function_called_from_safe_code
void bad_unsafe_function_called_from_safe_code() {
  const int x = 4;
  sink(read_raw(&x)); // expect: reloco-unsafe
}

// case: bad name_does_not_make_unsafe
// Neither the `unsafe_` prefix nor a namespace `unsafe` exempts code: only the mark does.
namespace unsafe {
inline int unsafe_read(const int *p) {
  return *p; // expect: reloco-unsafe
}
} // namespace unsafe

// case: good nolint_with_reason
void good_nolint_with_reason() {
  std::vector<int> v(1, 7);
  v.reserve(16);
  const int &r = v.at(0);
  v.push_back(8); // NOLINT(reloco-borrow): capacity reserved above, push_back cannot reallocate
  sink(r);
}
