// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B2: an argument passed for mutation may not alias another argument of the same call (including the object a
// member is called on).
//
// Rust:      "cannot borrow `v` as immutable because it is also borrowed as mutable" in v.extend(&v).
// Prevents:  a callee reading from memory it is reallocating or destroying through the other parameter.
// Derived:   aliasing from the places the arguments designate; mutation from constness of the parameters.

#include "rules.hpp"

#include <reloco/optional.hpp>

#include <optional>
#include <string>
#include <vector>

using rules::sink;

namespace b2 {
inline void push_all(std::vector<int> &dst, const std::vector<int> &src) {
  for (int v : src)
    dst.push_back(v);
}
} // namespace b2

// case: bad push_all_to_itself run
void bad_push_all_to_itself() {
  std::vector<int> v(4, 7);
  b2::push_all(v, v); // expect: reloco-borrow
}

// case: good push_all_from_copy run
void good_push_all_from_copy() {
  std::vector<int> v(4, 7);
  const std::vector<int> copy = v;
  b2::push_all(v, copy);
  sink(v.at(7));
}

// case: bad optional_emplace_own_value run
void bad_optional_emplace_own_value() {
  std::optional<std::string> o(std::string(40, 'x'));
  RULES_UNSAFE("o holds a value: it was just built with one") {
    o.emplace(*o); // expect: reloco-borrow
  }
  sink(static_cast<long>(o.value().size()));
}

// case: bad reloco_optional_emplace_own_value
// reloco::optional checks this in debug builds, so it is not run; the rule holds all the same.
void bad_reloco_optional_emplace_own_value() {
  reloco::optional<std::string> o(std::string(40, 'x'));
  o.emplace(*o); // expect: reloco-borrow
  sink(static_cast<long>(o->size()));
}

// case: good optional_emplace_copy run
void good_optional_emplace_copy() {
  std::optional<std::string> o(std::string(40, 'x'));
  const std::string copy = o.value();
  o.emplace(copy);
  sink(static_cast<long>(o.value().size()));
}

// case: good both_read_only run
namespace b2_ro {
inline long total(const std::vector<int> &a, const std::vector<int> &b) {
  return static_cast<long>(a.size() + b.size());
}
} // namespace b2_ro
void good_both_read_only() {
  const std::vector<int> v(4, 7);
  sink(b2_ro::total(v, v));
}
