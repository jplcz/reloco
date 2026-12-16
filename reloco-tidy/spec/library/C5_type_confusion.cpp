// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C5: memory is read only as the type it holds: no reinterpret_cast or C cast between unrelated object types,
// no unchecked downcast, no union member read other than the one last written.
//
// Rust:      transmute and raw pointer casts are unsafe; enums carry their tag.
// Prevents:  type confusion: reading an integer as a pointer, a base as a larger derived object.
// Derived:   casts and union accesses in the code; downcasts are checked by the dynamic type (variant index,
//            dynamic_cast result) or proven by construction.

#include "rules.hpp"

#include <reloco/variant.hpp>

#include <memory>
#include <string>
#include <variant>

using rules::sink;

namespace c5 {
struct shape {
  virtual ~shape() = default;
  int id = 1;
};
struct circle : shape {
  long radius = 2;
};
struct square : shape {
  std::string name = std::string(40, 'x');
};
} // namespace c5

// case: bad reinterpret_to_larger_type run
void bad_reinterpret_to_larger_type() {
  auto s = std::make_unique<c5::shape>();
  auto *sq = reinterpret_cast<c5::square *>(s.get()); // expect: reloco-banned-construct
  sink(static_cast<long>(sq->name.size()));
}

// case: bad wrong_static_downcast run
void bad_wrong_static_downcast() {
  std::unique_ptr<c5::shape> s = std::make_unique<c5::circle>();
  auto &sq = static_cast<c5::square &>(*s); // expect: reloco-unchecked-downcast
  sink(static_cast<long>(sq.name.size()));
}

// case: bad union_reads_other_member run
namespace c5_union {
union word { // expect: reloco-banned-low-level
  long n;
  long *p;
};
} // namespace c5_union
void bad_union_reads_other_member() {
  c5_union::word w;
  w.n = 16;
  sink(*w.p);
}

// case: good variant_checked_access run
void good_variant_checked_access() {
  reloco::variant<long, std::string> v(std::string(40, 'x'));
  if (const auto *s = std::get_if<std::string>(&v))
    sink(static_cast<long>(s->size()));
}
