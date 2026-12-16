// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D1: only values that are safe to move to another thread (Send) cross a thread boundary, and an object
// reached from several threads at once must be safe to share (Sync): every change to it is atomic or under a lock.
//
// Rust:      the Send and Sync traits, inferred from the fields.
// Prevents:  data races (a torn or stale read of a size or a pointer becomes an out-of-bounds or freed access).
// Derived:   from the fields: atomics, locks and types whose members are Sync are Sync; a plain mutable object
//            shared by reference is not. RELOCO_SEND / RELOCO_SYNC on a class state a claim the fields must support
//            or unsafe code must justify.

#include "rules.hpp"

#include <reloco/thread.hpp>

#include <atomic>
#include <utility>

using rules::sink;

// case: bad shared_plain_counter run tsan
void bad_shared_plain_counter() {
  long counter = 0;
  auto h = reloco::spawn([&counter]() noexcept { // expect: reloco-send-sync
    for (int i = 0; i < 1000; ++i)
      ++counter;
  });
  for (int i = 0; i < 1000; ++i)
    ++counter;
  std::move(*h).join();
  sink(counter);
}

// case: good shared_atomic_counter run tsan
void good_shared_atomic_counter() {
  std::atomic<long> counter{0};
  auto h = reloco::spawn([&counter]() noexcept {
    for (int i = 0; i < 1000; ++i)
      counter.fetch_add(1, std::memory_order_relaxed);
  });
  for (int i = 0; i < 1000; ++i)
    counter.fetch_add(1, std::memory_order_relaxed);
  std::move(*h).join();
  sink(counter.load());
}

// case: good moved_into_thread run tsan
void good_moved_into_thread() {
  long total = 5;
  auto h = reloco::spawn([total]() noexcept { return total * 2; }); // a copy: nothing is shared
  sink(std::move(*h).join());
}
