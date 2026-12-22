// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D3: data a lock protects is reached only while that lock is held: through the guard, and no reference or
// pointer into it outlives the guard. A class shared between threads changes only through const members, as Rust's
// &self, so a member it changes outside the lock is `mutable` (rule C19) or a conflicting exclusive borrow.
//
// Rust:      Mutex<T> hands out T only through MutexGuard, whose deref borrows the guard.
// Prevents:  data races on the protected state.
// Derived:   a guard's accessors borrow the guard (A1); threads that share an object share it as const (D1, D2).
// Hint:      RELOCO_GUARDED_BY(lock) on members, for Clang's -Wthread-safety.

#include "rules.hpp"

#include <reloco/array.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mutex.hpp>
#include <reloco/scope.hpp>
#include <reloco/span.hpp>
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
    p = &*g; // expect: reloco-borrow
  }
  auto r = reloco::scope([&cell, p](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&cell]() noexcept {
      for (int i = 0; i < 1000; ++i)
        ++*cell.lock();
    });
    for (int i = 0; i < 1000; ++i)
      RULES_UNSAFE("p points into cell, which outlives the scope; the race is what this case shows") { ++*p; }
  });
  sink(r.has_value() ? 0 : -1);
}

// case: good access_under_guard run tsan
void good_access_under_guard() {
  reloco::guarded_mutex<long> cell(0);
  auto r = reloco::scope([&cell](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&cell]() noexcept {
      for (int i = 0; i < 1000; ++i)
        ++*cell.lock();
    });
    for (int i = 0; i < 1000; ++i)
      ++*cell.lock();
  });
  sink(r.has_value() ? *cell.lock() : -1);
}

// case: good view_copied_out_of_a_guarded_value run
// `let tail: &'a [i64] = &guard[1..];` of a `MutexGuard<&'a [i64]>`: the guarded value lives in the mutex, so what
// it borrows outlives the guard (a lock guard's `->` points at it; it is no part of the guard).
void good_view_copied_out_of_a_guarded_value() {
  const reloco::array<long, 3> data{1, 2, 3};
  reloco::guarded_mutex<reloco::span<const long>> m{reloco::span<const long>(data)};
  const reloco::span<const long> tail = m.lock()->subspan(1);
  sink(static_cast<int>(tail[0]));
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
  long misses_ = 0;
};
} // namespace d3_member
void bad_member_without_its_lock() {
  d3_member::stats s;
  auto r = reloco::scope([&s](reloco::thread_scope &sc) noexcept {
    auto h = sc.spawn([&s]() noexcept {
      for (int i = 0; i < 1000; ++i)
        s.hit();
    });
    for (int i = 0; i < 1000; ++i)
      s.hit(); // expect: reloco-borrow
  });
  sink(r.has_value() ? 0 : -1);
}
