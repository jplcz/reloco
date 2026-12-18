// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C5: memory is read only as the type it holds. A reinterpret_cast or C cast between unrelated object types,
// an unchecked downcast and a union member read belong to unsafe code; safe code uses a variant's checked access.
//
// Rust:      transmute and raw pointer casts are unsafe; enums carry their tag.
// Prevents:  type confusion: reading an integer as a pointer, a base as a larger derived object.
// Derived:   casts and union reads in the code (writing a union member is safe and initializes the union, as in
//            Rust); checked access through the dynamic type (variant index, dynamic_cast result).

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
  auto *sq = reinterpret_cast<c5::square *>(s.get()); // expect: reloco-unsafe
  sink(static_cast<long>(sq->name.size()));            // expect: reloco-unsafe
}

// case: bad wrong_static_downcast run
void bad_wrong_static_downcast() {
  std::unique_ptr<c5::shape> s = std::make_unique<c5::circle>();
  auto &sq = static_cast<c5::square &>(*s); // expect: reloco-unsafe
  sink(static_cast<long>(sq.name.size()));
}

// case: bad union_reads_other_member run
namespace c5_union {
union word {
  long n;
  long *p;
};
} // namespace c5_union
void bad_union_reads_other_member() {
  c5_union::word w;
  w.n = 16;   // writing a member is safe: it makes `n` the active one
  sink(*w.p); // expect: reloco-unsafe
}

// case: good variant_checked_access run
void good_variant_checked_access() {
  reloco::variant<long, std::string> v(std::string(40, 'x'));
  if (auto s = v.try_get<std::string>())
    sink(static_cast<long>(s.value().get().size()));
}
