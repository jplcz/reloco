// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A5: a member that destroys, replaces or moves out state that a const member hands out references into takes
// the object exclusively (non-const): no borrow of the object may be alive when it is called. A const member that
// does it through a `mutable` member breaks the promise that member makes, and the `mutable` member is unsafe code.
//
// Rust:      OnceCell::get(&self) -> Option<&T>, but OnceCell::take(&mut self) -> Option<T>.
// Prevents:  a reference from get() dangling after take() or reset() destroyed the value.
// Derived:   constness: a non-const call conflicts with every borrow of the object.

#include "rules.hpp"

#include <reloco/lifetime.hpp>
#include <reloco/once_cell.hpp>

#include <optional>
#include <string>
#include <utility>
#include <vector>

using rules::sink;

// case: bad take_without_exclusive run
namespace a5_cell {
// take() destroys what get() hands out, so it takes the slot exclusively, as Rust's `take(&mut self)`.
class slot {
public:
  void set(std::vector<int> v) { value_.emplace(std::move(v)); }
  const std::vector<int> &get() const RELOCO_LIFETIMEBOUND { return value_.value(); }
  std::vector<int> take() {
    std::optional<std::vector<int>> out = std::exchange(value_, std::nullopt); // Rust's Option::take
    return std::move(out).value();
  }

private:
  std::optional<std::vector<int>> value_;
};
} // namespace a5_cell
void bad_take_without_exclusive() {
  a5_cell::slot s;
  s.set(std::vector<int>(8, 7));
  const int &first = s.get().at(0);
  (void)s.take(); // expect: reloco-borrow
  sink(first);
}

// case: bad library_once_cell_get_then_take run
void bad_library_once_cell_get_then_take() {
  reloco::once_cell<std::vector<int>> cell;
  (void)cell.try_set(std::vector<int>(8, 7));
  const int &first = cell.try_get().value().at(0);
  (void)cell.take(); // expect: reloco-borrow
  sink(first);
}

// case: good library_once_cell_take_after_use run
void good_library_once_cell_take_after_use() {
  reloco::once_cell<std::string> cell;
  (void)cell.try_set(std::string(40, 'x'));
  const std::string &p = cell.try_get().value();
  sink(p.at(0));
  auto taken = cell.take();
  sink(taken ? taken.value().at(0) : 0);
}

// case: good library_once_cell_set_while_viewing run
void good_library_once_cell_set_while_viewing() {
  reloco::once_cell<std::string> cell;
  (void)cell.try_set(std::string(40, 'x'));
  const std::string &p = cell.try_get().value();
  (void)cell.try_set(std::string(40, 'y')); // fails: an initialised cell never changes through a shared borrow
  sink(p.at(0));
}
