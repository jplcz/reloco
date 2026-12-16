// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule X1: the rules are suspended only where the code says so, as Rust's `unsafe`: in an unsafe region, in the
// unsafe tier (`namespace unsafe`, `unsafe_*` functions, RELOCO_UNSAFE_BUFFER_USAGE), under RELOCO_BORROW_EXEMPT,
// or for one line with NOLINT and a reason. The author of such code takes over the proof. Calling into the unsafe
// tier is itself only allowed from unsafe code.
//
// Rust:      unsafe blocks and unsafe fn.
// Derived:   nothing: these are the only annotations the analyzer trusts without checking.
//
// The cases below are memory errors on purpose; they must be quiet, and are not run.

#include "rules.hpp"

#include <reloco/lifetime.hpp>

#include <vector>

using rules::sink;

// case: good unsafe_region
void good_unsafe_region() {
  std::vector<int> v(1, 7);
  int &r = v[0];
  RELOCO_BEGIN_UNSAFE_CODE
  v.push_back(8);
  RELOCO_END_UNSAFE_CODE
  sink(r);
}

// case: good unsafe_namespace
namespace unsafe {
inline int read_after_push(std::vector<int> &v) {
  int &r = v[0];
  v.push_back(8);
  return r;
}
} // namespace unsafe

// case: good unsafe_prefixed_function
inline int unsafe_read_after_push(std::vector<int> &v) {
  int &r = v[0];
  v.push_back(8);
  return r;
}

// case: good nolint_with_reason
void good_nolint_with_reason() {
  std::vector<int> v(1, 7);
  v.reserve(16);
  int &r = v[0];
  v.push_back(8); // NOLINT(reloco-borrow-check): capacity reserved above, push_back cannot reallocate
  sink(r);
}

// case: bad unsafe_called_from_safe_code
void bad_unsafe_called_from_safe_code() {
  std::vector<int> v(1, 7);
  sink(unsafe_read_after_push(v)); // expect: reloco-unsafe-call-scope
}

// case: good unsafe_called_from_unsafe_region
void good_unsafe_called_from_unsafe_region() {
  std::vector<int> v(1, 7);
  v.reserve(16);
  RELOCO_BEGIN_UNSAFE_CODE
  sink(unsafe_read_after_push(v));
  RELOCO_END_UNSAFE_CODE
}

// case: good borrow_exempt_function
RELOCO_BORROW_EXEMPT inline int exempt_read_after_push(std::vector<int> &v) {
  int &r = v[0];
  v.push_back(8);
  return r;
}
