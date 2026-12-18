// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C7: an object is destroyed as the type it was created as. Deleting (or owning through unique_ptr) a derived
// object through a base pointer requires a virtual destructor in the base.
//
// Rust:      Box<dyn Trait> always drops through the vtable.
// Prevents:  freeing with the wrong size, skipping the derived destructor (its members leak or stay registered).
// Derived:   conversions of std::unique_ptr from derived to base, and whether the base destructor is virtual
//            (shared_ptr and reloco's owners keep the creating type's deleter).

#include "rules.hpp"

#include <memory>
#include <string>

using rules::sink;

// case: bad delete_through_non_virtual_base run
namespace c7 {
struct base {
  int id = 1;
};
struct derived : base {
  std::string name = std::string(40, 'x');
};
} // namespace c7
void bad_delete_through_non_virtual_base() {
  std::unique_ptr<c7::base> p = std::make_unique<c7::derived>(); // expect: reloco-borrow
  RULES_UNSAFE("p was just made from make_unique, so it is not null") { sink(p->id); }
}

// case: good delete_through_virtual_base run
namespace c7_ok {
struct base {
  virtual ~base() = default;
  int id = 1;
};
struct derived : base {
  std::string name = std::string(40, 'x');
};
} // namespace c7_ok
void good_delete_through_virtual_base() {
  std::unique_ptr<c7_ok::base> p = std::make_unique<c7_ok::derived>();
  RULES_UNSAFE("p was just made from make_unique, so it is not null") { sink(p->id); }
}

// case: good derived_owned_as_derived run
void good_derived_owned_as_derived() {
  auto p = std::make_unique<c7::derived>();
  RULES_UNSAFE("p was just made from make_unique, so it is not null") { sink(p->id); }
}
