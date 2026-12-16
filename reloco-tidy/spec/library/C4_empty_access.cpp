// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C4: an object that may be empty (a nullable pointer, an optional, an expected, a moved-from owner) is
// dereferenced only where it is known to hold a value, or through an access that checks.
//
// Rust:      Option<T> must be matched or unwrapped; unwrap() panics instead of reading garbage.
// Prevents:  null dereference, reading an empty optional's storage.
// Derived:   emptiness from the code: a check on the path (`if (p)`, `has_value()`), construction from a value,
//            or a checked accessor (RELOCO_CHECKED) that stops the program.

#include "rules.hpp"

#include <reloco/optional.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

using rules::sink;

namespace c4 {
inline std::unique_ptr<int> maybe(int n) { return n > 0 ? std::make_unique<int>(n) : nullptr; }
} // namespace c4

// case: bad unchecked_nullable_owner run
void bad_unchecked_nullable_owner() {
  auto p = c4::maybe(rules::zero_int());
  sink(*p); // expect: reloco-checked-operator
}

// case: good checked_nullable_owner run
void good_checked_nullable_owner() {
  auto p = c4::maybe(rules::zero_int());
  if (p)
    sink(*p);
}

// case: bad unchecked_std_optional run
void bad_unchecked_std_optional() {
  std::optional<std::vector<int>> o;
  if (rules::sunk > 0)
    o.emplace(4, 7);
  sink((*o)[0]); // expect: reloco-checked-operator
}

// case: good checked_reloco_optional
void good_checked_reloco_optional() {
  // reloco::optional's operator* asserts: an empty access stops the program instead of reading memory, as
  // Rust's unwrap() panics.
  reloco::optional<int> o;
  if (rules::sunk > 0)
    o.emplace(7);
  sink(*o);
}
