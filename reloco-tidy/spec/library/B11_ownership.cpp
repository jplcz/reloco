// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B11: every heap object has exactly one owner at a time, and an owner may not be destroyed or replaced while
// code it owns is running.
//
// Rust:      Box has one owner; a closure cannot overwrite the Box<dyn FnMut> it is called through (the call holds
//            &mut to it).
// Prevents:  double free from two owners of one pointer; a callable destroying its own state mid-call.
// Derived:   owners from the owning types and from what a body passes to an owning constructor; self-reset from the
//            closure body and the wrapper it is stored in.

#include "rules.hpp"

#include <reloco/inplace_function.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>

using rules::sink;

// case: bad second_owner_from_get run
void bad_second_owner_from_get() {
  auto p = std::make_unique<std::string>(40, 'x');
  std::unique_ptr<std::string> second(p.get()); // expect: reloco-unsafe
  RULES_UNSAFE("second owns the string p does: this is the double owner the rule rejects") {
    sink(static_cast<long>(second->size()));
  }
}

// case: good ownership_moved run
void good_ownership_moved() {
  auto p = std::make_unique<std::string>(40, 'x');
  std::unique_ptr<std::string> second = std::move(p);
  RULES_UNSAFE("second took p's string, made just above: it is not null") { sink(static_cast<long>(second->size())); }
}

// case: bad std_function_resets_itself run
void bad_std_function_resets_itself() {
  std::function<long()> cb;
  cb = [&cb, s = std::string(40, 'x')]() { // expect: reloco-borrow
    cb = nullptr;
    return static_cast<long>(s.at(0));
  };
  sink(cb());
}

// case: bad inplace_function_resets_itself run
void bad_inplace_function_resets_itself() {
  reloco::inplace_function<long(), 64> cb;
  cb = [&cb, s = std::string(40, 'x')]() noexcept { // expect: reloco-borrow @self
    cb.reset();
    return static_cast<long>(s.at(0));
  };
  sink(cb()); // expect: reloco-borrow @self
}

// case: good callable_reset_after_call run
void good_callable_reset_after_call() {
  std::function<long()> cb;
  cb = [s = std::string(40, 'x')]() { return static_cast<long>(s.at(0)); };
  sink(cb());
  cb = nullptr;
}
