// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C9: an object with static storage is used only while it is alive: not before its dynamic initialisation
// ran, not after its destructor ran at exit. Statics are constant-initialised, or are atomics and locks.
//
// Rust:      statics are const-initialised and never dropped; lazy ones (LazyLock) are never dropped either.
// Prevents:  use of a static before construction (initialisation order across translation units) or after
//            destruction (destruction order at exit).
// Derived:   whether a static's initialiser is a constant expression and its destructor trivial.

#include "rules.hpp"

#include <vector>

using rules::sink;

// case: bad static_used_after_destruction run
namespace c9 {
inline std::vector<int> &registry() {
  static std::vector<int> r; // expect: reloco-mutable-global
  return r;
}
struct logger {
  ~logger() { registry().push_back(1); } // runs at exit, after `r` (constructed later) was destroyed
};
} // namespace c9
void bad_static_used_after_destruction() {
  static c9::logger l; // expect: reloco-mutable-global
  c9::registry().push_back(0);
  sink(static_cast<long>(c9::registry().size()));
}

// case: good constant_initialised_static run
namespace c9_ok {
inline int lookup(int i) {
  static constexpr int table[4] = {1, 2, 3, 4}; // NOLINT(reloco-no-c-array): constant table
  return table[i & 3];
}
} // namespace c9_ok
void good_constant_initialised_static() { sink(c9_ok::lookup(2)); }
