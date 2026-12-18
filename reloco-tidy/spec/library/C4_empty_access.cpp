// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C4: an object that may be empty (a nullable pointer, an optional, an expected, a moved-from owner) is
// dereferenced only where it is known to hold a value, or through an access that checks.
//
// Rust:      Option<T> must be matched or unwrapped; unwrap() panics instead of reading garbage.
// Prevents:  null dereference, reading an empty optional's storage.
// Derived:   which accessors check (their bodies, the standard library's table): an unchecked one (std::unique_ptr
//            and std::optional `*`) belongs to unsafe code, however well it is guarded, as in Rust.

#include "rules.hpp"

#include <reloco/optional.hpp>
#include <reloco/unique_ptr.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

using rules::sink;

namespace c4 {
inline std::unique_ptr<int> maybe(int n) { return n > 0 ? std::make_unique<int>(n) : nullptr; }
inline reloco::unique_ptr<int> maybe_checked(int n) {
  return n > 0 ? reloco::unique_ptr<int>::try_create(n).value() : reloco::unique_ptr<int>();
}
} // namespace c4

// case: bad unchecked_nullable_owner run
void bad_unchecked_nullable_owner() {
  auto p = c4::maybe(rules::zero_int());
  sink(*p); // expect: reloco-unsafe
}

// case: good checked_nullable_owner run
void good_checked_nullable_owner() {
  // reloco::unique_ptr's operator* asserts, as Rust's unwrap() panics.
  auto p = c4::maybe_checked(rules::zero_int());
  if (p)
    sink(*p);
}

// case: bad unchecked_std_optional run
void bad_unchecked_std_optional() {
  std::optional<std::vector<int>> o;
  if (rules::zero_int() > 0)
    o.emplace(4, 7);
  sink((*o)[0]); // expect: reloco-unsafe
}

// case: good checked_reloco_optional
void good_checked_reloco_optional() {
  // reloco::optional's operator* asserts: an empty access stops the program instead of reading memory, as
  // Rust's unwrap() panics.
  reloco::optional<int> o;
  if (rules::zero_int() > 0)
    o.emplace(7);
  sink(*o);
}
