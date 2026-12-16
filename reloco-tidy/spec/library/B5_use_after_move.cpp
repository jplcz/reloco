// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B5: an object that was moved from may not be used again until it is assigned or reset; a closure or view
// that refers to it may not be used either.
//
// Rust:      "borrow of moved value".
// Prevents:  dereferencing the null or empty state a move leaves behind, and reading through a borrow of an object
//            whose contents moved away.
// Derived:   moves from std::move/std::forward and from by-value parameters that take ownership.

#include "rules.hpp"

#include <reloco/unique_ptr.hpp>

#include <memory>
#include <string>
#include <utility>

using rules::sink;

// case: bad unique_after_move run
void bad_unique_after_move() {
  auto p = std::make_unique<std::string>(40, 'x');
  std::unique_ptr<std::string> other = std::move(p);
  sink(static_cast<long>(p->size())); // expect: reloco-use-after-move
}

// case: good unique_reassigned_after_move run
void good_unique_reassigned_after_move() {
  auto p = std::make_unique<std::string>(40, 'x');
  std::unique_ptr<std::string> other = std::move(p);
  p = std::make_unique<std::string>(10, 'y');
  sink(static_cast<long>(p->size() + other->size()));
}

// case: bad closure_after_owner_moved run
void bad_closure_after_owner_moved() {
  auto p = std::make_unique<std::string>(40, 'x');
  auto read = [&]() { return static_cast<long>(p->size()); };
  std::unique_ptr<std::string> other = std::move(p);
  sink(read()); // expect: reloco-use-after-move|reloco-borrow-check
}

// case: bad reloco_unique_after_move
// reloco::unique_ptr checks for null before it dereferences, so it is not run; the rule holds all the same.
void bad_reloco_unique_after_move() {
  auto made = reloco::unique_ptr<std::string>::try_create(40, 'x');
  reloco::unique_ptr<std::string> p = std::move(*made);
  reloco::unique_ptr<std::string> other = std::move(p);
  sink(static_cast<long>(p->size())); // expect: reloco-use-after-move
}
