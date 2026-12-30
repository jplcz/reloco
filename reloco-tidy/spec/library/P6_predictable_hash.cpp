// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
// Rule P6: a table of names from outside hashes them with a key that nobody knows.
//
// `std::hash` and `reloco::hash` give the same number on every machine. Whoever chooses the names in a file or a
// request can choose thousands that land in one place, and then every lookup looks at all of them.
//
// Rust:      `HashMap` hashes with SipHash and random keys, unless another hasher is named.
// Prevents:  CWE-407, CWE-328.
// Derived:   from the type of the table: its keys are text, and its hash functor has no key.
// Optional:  only `reloco-surprise.Strict: true` reports it, as a table of the program's own names is fine.
// checks: reloco-surprise
// options: reloco-surprise.Strict=true
#include <reloco/flat_hash_map.hpp>
#include <reloco/flat_hash_set.hpp>
#include <reloco/keyed_hash.hpp>
#include <reloco/string_view.hpp>

#include <string>
#include <unordered_map>
#include <unordered_set>

namespace p6 {

// case: bad names_with_a_known_hash
struct request {
  std::unordered_map<std::string, int> headers;                                       // expect: reloco-surprise
  reloco::flat_hash_map<reloco::string_view, int> fields;                             // expect: reloco-surprise
  reloco::flat_hash_set<reloco::string_view, reloco::hash<reloco::string_view>> seen; // expect: reloco-surprise
};
int locals() {
  std::unordered_set<std::string> names; // expect: reloco-surprise
  return static_cast<int>(names.size());
}

// case: good names_with_a_key_and_other_keys
struct good_request {
  reloco::flat_hash_map<reloco::string_view, int, reloco::keyed_hash<reloco::string_view>> fields;
  reloco::flat_hash_set<reloco::string_view, reloco::keyed_hash<reloco::string_view>> seen;
  std::unordered_map<int, std::string> by_number;
};

} // namespace p6
