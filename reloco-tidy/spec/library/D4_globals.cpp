// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D4: a mutable object with static storage is reached by every thread, so it must be Sync: an atomic, a lock,
// or state guarded by one.
//
// Rust:      static mut is unsafe to touch; a plain static must be Sync.
// Prevents:  data races on global state.
// Derived:   the type of the static (D1).

#include "rules.hpp"

#include <reloco/thread.hpp>

#include <atomic>
#include <utility>

using rules::sink;

// case: bad plain_global_from_two_threads run tsan
namespace d4 {
inline long plain_total = 0; // expect: reloco-mutable-global
inline std::atomic<long> atomic_total{0};
} // namespace d4

void bad_plain_global_from_two_threads() {
  auto h = reloco::spawn([]() noexcept {
    for (int i = 0; i < 1000; ++i)
      ++d4::plain_total;
  });
  for (int i = 0; i < 1000; ++i)
    ++d4::plain_total;
  std::move(*h).join();
}

// case: good atomic_global_from_two_threads run tsan
void good_atomic_global_from_two_threads() {
  auto h = reloco::spawn([]() noexcept {
    for (int i = 0; i < 1000; ++i)
      d4::atomic_total.fetch_add(1, std::memory_order_relaxed);
  });
  for (int i = 0; i < 1000; ++i)
    d4::atomic_total.fetch_add(1, std::memory_order_relaxed);
  std::move(*h).join();
  sink(d4::atomic_total.load());
}
