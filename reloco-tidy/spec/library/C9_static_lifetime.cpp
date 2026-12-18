// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C9: an object with static storage is used only while it is alive: not before its dynamic initialisation
// ran, not after its destructor ran at exit. Safe code uses only statics that are constant, or are atomics, locks
// and cells built for sharing; any other mutable static is reached in unsafe code, as Rust's `static mut`.
//
// Rust:      statics are const-initialised and never dropped; lazy ones (LazyLock) are never dropped either.
// Prevents:  use of a static before construction (initialisation order across translation units) or after
//            destruction (destruction order at exit).
// Derived:   whether a static is constant or of a sharing type (atomic, lock, once/lazy cell).

#include "rules.hpp"

#include <reloco/array.hpp>

#include <cstddef>
#include <vector>

using rules::sink;

// case: bad static_used_after_destruction run
namespace c9 {
inline std::vector<int> &registry() {
  static std::vector<int> r;
  return r; // expect: reloco-unsafe
}
struct logger {
  ~logger() { registry().push_back(1); } // runs at exit, after `r` (constructed later) was destroyed
};
} // namespace c9
void bad_static_used_after_destruction() {
  static c9::logger l; // its destructor runs at exit and reaches registry() through the unsafe use above
  c9::registry().push_back(0);
  sink(static_cast<long>(c9::registry().size()));
}

// case: good constant_initialised_static run
namespace c9_ok {
inline int lookup(int i) {
  static constexpr reloco::array<int, 4> table{1, 2, 3, 4};
  return table[static_cast<std::size_t>(i & 3)];
}
} // namespace c9_ok
void good_constant_initialised_static() { sink(c9_ok::lookup(2)); }
