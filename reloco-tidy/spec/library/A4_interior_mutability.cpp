// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A4: a class may change through a shared borrow (a const member) only through state that cannot invalidate a
// borrow anyone holds: atomics, locks, and cells that hand out no references (reloco::cell). A non-const member
// borrows the object exclusively, so calling it conflicts with every other borrow of the object. A plain `mutable`
// member is unsafe code (rule C19): what its const members then do to it is the unsafe code's promise.
//
// Rust:      &self methods may mutate only through UnsafeCell (Cell, RefCell, Mutex, atomics); everything else needs
//            &mut self.
// Prevents:  a reference into the object dangling after a member the analyzer treated as harmless changed the
//            storage it refers into.
// Derived:   constness says it, as `&self` and `&mut self` do: there is no claim to make. A `mutable` member is
//            Rust's UnsafeCell: unsafe unless it is a cell, an atomic or a lock.

#include "rules.hpp"

#include <reloco/cell.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mutex.hpp>
#include <reloco/unique_lock.hpp>

#include <atomic>
#include <string>
#include <vector>

using rules::sink;

// case: bad unproven_claim run
namespace a4_claim {
// add() reallocates storage that item() hands out references into: it takes the object exclusively.
class bag {
public:
  void add(int v) { items_.push_back(v); }
  const int &item(std::size_t i) const RELOCO_LIFETIMEBOUND { return items_.at(i); }

private:
  std::vector<int> items_;
};
} // namespace a4_claim
void bad_unproven_claim() {
  a4_claim::bag b;
  b.add(1);
  const int &first = b.item(0);
  for (int i = 0; i < 64; ++i)
    b.add(i); // expect: reloco-borrow
  sink(first);
}

// case: good atomic_counter run
namespace a4_atomic {
class counter {
public:
  // An atomic changes through a shared borrow: `&self`.
  void bump() const noexcept { n_.fetch_add(1, std::memory_order_relaxed); }
  long get() const noexcept { return n_.load(std::memory_order_relaxed); }

private:
  mutable std::atomic<long> n_{0}; // an atomic is a cell: `mutable` on it is safe
};
} // namespace a4_atomic
void good_atomic_counter() {
  a4_atomic::counter c;
  const a4_atomic::counter &view = c;
  c.bump();
  sink(view.get());
}

// case: good guarded_by_lock run
namespace a4_lock {
// Writes happen under the member mutex and nothing hands out a reference into the guarded state.
class concrete {
public:
  void add() noexcept {
    reloco::unique_lock<reloco::mutex> g(lock_);
    helper();
    g.unlock();
  }
  long total() const noexcept { return n_; }

private:
  void helper() noexcept { ++n_; }
  reloco::mutex lock_; // its API is const: no `mutable` needed
  long n_ = 0;
};
} // namespace a4_lock
void good_guarded_by_lock() {
  a4_lock::concrete c;
  c.add();
  sink(c.total());
}

// case: good mutable_cache run
namespace a4_mutable {
class word {
public:
  explicit word(std::string s) : text_(std::move(s)) {}
  std::size_t length() const noexcept {
    if (cached_.get() == 0)
      cached_.set(text_.size()); // a cell moves the value in and out: nothing can be borrowed from it
    return cached_.get();
  }

private:
  std::string text_;
  reloco::cell<std::size_t> cached_{0};
};
} // namespace a4_mutable
void good_mutable_cache() {
  const a4_mutable::word w(std::string(40, 'x'));
  sink(static_cast<long>(w.length()));
}

// case: bad mutable_container_lent run
namespace a4_lent {
// A `mutable` container whose elements are handed out is not interior mutability: grow() invalidates them. The
// `mutable` member is the unsafe promise (UnsafeCell) that is false here, and where it is rejected.
class names {
public:
  const std::string &first() const RELOCO_LIFETIMEBOUND { return items_.at(0); }
  void grow() const {
    for (int i = 0; i < 64; ++i)
      items_.emplace_back(40, 'y');
  }

private:
  mutable std::vector<std::string> items_{std::string(40, 'x')}; // expect: reloco-unsafe
};
} // namespace a4_lent
void bad_mutable_container_lent() {
  const a4_lent::names n;
  const std::string &f = n.first();
  n.grow(); // a shared borrow, as `&self`: the false promise is the `mutable` member's
  sink(f.at(0));
}
