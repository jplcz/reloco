// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D3: data a lock protects is reached only while that lock is held: through the guard, and no reference or
// pointer into it outlives the guard. In a class that owns a lock, every member other threads may change names
// the lock that protects it.
//
// Rust:      Mutex<T> hands out T only through MutexGuard, whose deref borrows the guard.
// Prevents:  data races on the protected state.
// Derived:   a guard's accessors borrow the guard (A1); which members a class changes from members that may run
//            concurrently.
// Hint:      RELOCO_GUARDED_BY(lock) on members, for Clang's -Wthread-safety.

#include "rules.hpp"

#include <reloco/guarded_mutex.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mutex.hpp>
#include <reloco/thread.hpp>
#include <reloco/unique_lock.hpp>

#include <utility>

using rules::sink;

// case: bad reference_outlives_guard run tsan
void bad_reference_outlives_guard() {
  reloco::guarded_mutex<long> cell(0);
  long *p = nullptr;
  {
    auto g = cell.lock();
    p = &*g;
  }
  auto h = reloco::spawn([&cell]() noexcept {
    for (int i = 0; i < 1000; ++i)
      ++*cell.lock();
  });
  for (int i = 0; i < 1000; ++i)
    ++*p; // expect: reloco-borrow-check
  std::move(*h).join();
}

// case: good access_under_guard run tsan
void good_access_under_guard() {
  reloco::guarded_mutex<long> cell(0);
  auto h = reloco::spawn([&cell]() noexcept {
    for (int i = 0; i < 1000; ++i)
      ++*cell.lock();
  });
  for (int i = 0; i < 1000; ++i)
    ++*cell.lock();
  std::move(*h).join();
  sink(*cell.lock());
}

// case: bad member_without_its_lock run tsan
namespace d3_member {
class stats {
public:
  void hit() noexcept {
    reloco::unique_lock<reloco::mutex> g(lock_);
    ++hits_;
    g.unlock();
    ++misses_; // changed outside the lock
  }

private:
  reloco::mutex lock_;
  long hits_ RELOCO_GUARDED_BY(lock_) = 0;
  long misses_ = 0; // expect: reloco-lock-guard
};
} // namespace d3_member
void bad_member_without_its_lock() {
  d3_member::stats s;
  auto h = reloco::spawn([&s]() noexcept {
    for (int i = 0; i < 1000; ++i)
      s.hit();
  });
  for (int i = 0; i < 1000; ++i)
    s.hit();
  std::move(*h).join();
}
