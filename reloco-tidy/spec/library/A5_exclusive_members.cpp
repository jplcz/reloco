// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A5: in an interior-mutable class, a member that destroys, replaces or moves out state that a const member
// hands out references into needs the object exclusively: no borrow of the object may be alive when it is called.
//
// Rust:      OnceCell::get(&self) -> Option<&T>, but OnceCell::take(&mut self) -> Option<T>.
// Prevents:  a reference from get() dangling after take() or reset() destroyed the value.
// Derived:   from the bodies: the member destroys or moves from a member whose contents another member returns a
//            borrow of.
// Hint:      RELOCO_EXCLUSIVE must be written on such a member; calls to it then conflict with every borrow of the
//            object, as a non-const call on an ordinary class does.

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
class RELOCO_INTERIOR_MUTABLE slot {
public:
  void set(std::vector<int> v) const { value_.emplace(std::move(v)); }
  const std::vector<int> *get() const RELOCO_LIFETIMEBOUND { return value_ ? &*value_ : nullptr; }
  std::vector<int> take() const { // expect: reloco-interior-mutable
    std::vector<int> out = std::move(*value_);
    value_.reset();
    return out;
  }

private:
  mutable std::optional<std::vector<int>> value_;
};
} // namespace a5_cell
void bad_take_without_exclusive() {
  a5_cell::slot s;
  s.set(std::vector<int>(8, 7));
  const int &first = (*s.get())[0];
  (void)s.take(); // expect: reloco-borrow-check
  sink(first);
}

// case: bad library_once_cell_get_then_take run
void bad_library_once_cell_get_then_take() {
  reloco::once_cell<std::vector<int>> cell;
  (void)cell.try_set(std::vector<int>(8, 7));
  const int &first = (*cell.get())[0];
  (void)cell.take(); // expect: reloco-borrow-check
  sink(first);
}

// case: good library_once_cell_take_after_use run
void good_library_once_cell_take_after_use() {
  reloco::once_cell<std::string> cell;
  (void)cell.try_set(std::string(40, 'x'));
  const std::string *p = cell.get();
  sink((*p)[0]);
  auto taken = cell.take();
  sink(taken ? (*taken)[0] : 0);
}

// case: good library_once_cell_set_while_viewing run
void good_library_once_cell_set_while_viewing() {
  reloco::once_cell<std::string> cell;
  (void)cell.try_set(std::string(40, 'x'));
  const std::string *p = cell.get();
  (void)cell.try_set(std::string(40, 'y')); // fails: an initialised cell never changes through a shared borrow
  sink((*p)[0]);
}
