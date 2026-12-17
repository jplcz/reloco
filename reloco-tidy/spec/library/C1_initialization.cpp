// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C1: no value is read before it is initialised: locals, members, and objects filled through out-parameters.
//
// Rust:      definite initialisation: `let x; if c { x = 1 } use(x)` is rejected; every field is set by the
//            constructor expression.
// Prevents:  reading indeterminate memory (a garbage pointer, index or size).
// Derived:   definite assignment along every path from the declaration to each read. A declaration without an
//            initialiser is fine when every path assigns it before the first read.

#include "rules.hpp"

using rules::sink;

namespace c1 {
inline bool flip(int n) noexcept { return (n & 1) != 0; }
} // namespace c1

// case: bad local_read_on_some_path run msan
void bad_local_read_on_some_path() {
  int x;
  if (c1::flip(rules::zero_int() + 2))
    x = 1;
  if (x > 0) // expect: reloco-uninit
    sink(1);
}

// case: good local_assigned_on_every_path run msan
void good_local_assigned_on_every_path() {
  int x;
  if (c1::flip(rules::zero_int() + 2))
    x = 1;
  else
    x = 2;
  if (x > 0)
    sink(1);
}

// case: bad member_without_initialiser run msan
namespace c1_member {
struct counter {
  int hits;
  int misses = 0;
};
} // namespace c1_member
void bad_member_without_initialiser() {
  c1_member::counter c;
  if (c.hits > 0) // expect: reloco-uninit
    sink(1);
}

// case: good member_with_initialiser run msan
namespace c1_member_ok {
struct counter {
  int hits = 0;
  int misses = 0;
};
} // namespace c1_member_ok
void good_member_with_initialiser() {
  c1_member_ok::counter c;
  if (c.hits > 0)
    sink(1);
}

// case: bad out_param_not_written_on_failure run msan
// Handing out an uninitialized local needs unsafe code (MaybeUninit): parse may leave it unwritten.
namespace c1_out {
inline bool parse(int text, int &out) noexcept {
  if (text < 0)
    return false; // `out` left unset
  out = text;
  return true;
}
} // namespace c1_out
void bad_out_param_not_written_on_failure() {
  int v;
  (void)c1_out::parse(-1, v); // expect: reloco-uninit
  if (v > 0)                  // the result was ignored, so `v` was never written
    sink(1);
}

// case: bad constructor_without_initialiser run msan
namespace c1_ctor {
struct counter {
  int hits;
  counter() {} // expect: reloco-uninit
};
} // namespace c1_ctor
void bad_constructor_without_initialiser() {
  const c1_ctor::counter c;
  if (c.hits > 0)
    sink(1);
}
