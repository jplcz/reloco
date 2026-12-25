// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule F1: code reloco-tidy does not check (a third-party header) is held to what its facts entries say, or, where
// it has none, to what its visible bodies do, as Rust holds callers to an extern block's signatures. A parameter
// kept for the whole program (`&'static T`, or a body that keeps it in a static) takes only what lives that long.
//
// Rust:      `fn retain(v: &'static i32)`; E0597 for `retain(&local)`.
// Prevents:  a static left referring to a dead local.
// Stated:    the facts file (docs/reloco-tidy-facts.md), F1_facts.rfacts here.
// Derived:   a visible body that stores the parameter into a static, directly or through a callee.

// facts: F1_facts.rfacts

#include "rules.hpp"

#include "F1_facts_lib.h"

// case: bad stated_static_given_a_local
void bad_stated_static_given_a_local() {
  const int local = 1;
  f1_lib::retain(local); // expect: reloco-borrow
}

// case: good stated_static_given_a_static
void good_stated_static_given_a_static() {
  static const int forever = 1;
  f1_lib::retain(forever);
}

// case: bad derived_static_given_a_local
void bad_derived_static_given_a_local() {
  const int local = 1;
  f1_lib::remember(local); // expect: reloco-borrow
}

// case: bad derived_through_a_callee
void bad_derived_through_a_callee() {
  const int local = 1;
  f1_lib::remember_twice(local); // expect: reloco-borrow
}

// case: bad raw_address_kept_in_a_static
// A raw pointer keeps a borrow that must not dangle: the static would point at a dead local.
void bad_raw_address_kept_in_a_static() {
  const int local = 1;
  f1_lib::note_address(local); // expect: reloco-borrow
}

// case: good derived_static_given_a_static
void good_derived_static_given_a_static() {
  static const int forever = 1;
  f1_lib::remember(forever);
  f1_lib::note_address(forever);
}

// case: good read_only_given_a_local
void good_read_only_given_a_local() {
  const int local = 1;
  rules::sink(f1_lib::peek(local));
}
