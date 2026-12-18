// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule A4: a class may be used through shared borrows while it changes only if every change goes through state that
// cannot invalidate a borrow anyone holds: atomics, members a lock guards, cells that hand out no references
// (reloco::cell), or other interior-mutable members. A plain `mutable` member is unsafe code (rule C19). Such a class is interior-mutable: calling its non-const members
// does not conflict with borrows of the object.
//
// Rust:      &self methods may mutate only through UnsafeCell (Cell, RefCell, Mutex, atomics); everything else needs
//            &mut self.
// Prevents:  a reference into the object dangling after a member the analyzer treated as harmless changed the
//            storage it refers into.
// Derived:   from the member bodies: the writes each non-const member makes, through which members, and what the
//            const members hand out. A `mutable` member is Rust's UnsafeCell: unsafe unless it synchronizes itself.
// Hint:      RELOCO_INTERIOR_MUTABLE states the claim; the analyzer must prove it, and treats the class as an
//            ordinary one where it cannot. Code in an unsafe region or the unsafe tier may make the claim without
//            proof (Rust's `unsafe impl`).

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
// Claims interior mutability, but add() reallocates storage that item() hands out references into.
class RELOCO_INTERIOR_MUTABLE bag { // expect: reloco-interior-mutable
public:
  void add(int v) { items_.push_back(v); }
  const int &item(std::size_t i) const RELOCO_LIFETIMEBOUND { return items_[i]; }

private:
  std::vector<int> items_;
};
} // namespace a4_claim
void bad_unproven_claim() {
  a4_claim::bag b;
  b.add(1);
  const int &first = b.item(0);
  for (int i = 0; i < 64; ++i)
    b.add(i); // expect: reloco-borrow-check
  sink(first);
}

// case: good atomic_counter run
namespace a4_atomic {
class RELOCO_INTERIOR_MUTABLE counter {
public:
  void bump() noexcept { n_.fetch_add(1, std::memory_order_relaxed); }
  long get() const noexcept { return n_.load(std::memory_order_relaxed); }

private:
  std::atomic<long> n_{0};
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
// A `mutable` container whose elements are handed out is not interior mutability: grow() invalidates them.
class names {
public:
  const std::string &first() const RELOCO_LIFETIMEBOUND { return items_[0]; }
  void grow() const {
    for (int i = 0; i < 64; ++i)
      items_.emplace_back(40, 'y'); // expect: reloco-interior-mutable
  }

private:
  mutable std::vector<std::string> items_{std::string(40, 'x')}; // expect: reloco-unsafe
};
} // namespace a4_lent
void bad_mutable_container_lent() {
  const a4_lent::names n;
  const std::string &f = n.first();
  n.grow(); // expect: reloco-borrow-check
  sink(f[0]);
}
