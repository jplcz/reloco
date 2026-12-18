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
//            or unsafe code must justify. An allocator_ref is Send and Sync, so it is built only from a Sync
//            allocator context: an unsynchronized one (an arena, a null_mutex lock) gives one only unsafely.

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/scope.hpp>
#include <reloco/thread.hpp>
#include <reloco/vector.hpp>

#include <atomic>
#include <mutex>
#include <utility>

using rules::sink;

// case: bad shared_plain_counter run tsan
// The thread borrows the counter exclusively until the scope ends: the body's own changes conflict with it.
void bad_shared_plain_counter() {
  long counter = 0;
  auto r = reloco::scope([&counter](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&counter]() noexcept {
      for (int i = 0; i < 1000; ++i)
        ++counter;
    });
    for (int i = 0; i < 1000; ++i)
      ++counter; // expect: reloco-borrow
  });
  sink(r.has_value() ? counter : -1);
}

// case: good shared_atomic_counter run tsan
// Threads that borrow from the caller run in a scope, which joins them before it returns (Rust's thread::scope).
void good_shared_atomic_counter() {
  std::atomic<long> counter{0};
  auto r = reloco::scope([&counter](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&counter]() noexcept {
      for (int i = 0; i < 1000; ++i)
        counter.fetch_add(1, std::memory_order_relaxed);
    });
    for (int i = 0; i < 1000; ++i)
      counter.fetch_add(1, std::memory_order_relaxed);
  });
  sink(r.has_value() ? counter.load() : -1);
}

// case: bad borrow_into_unscoped_thread
// spawn requires F: 'static. Joining the handle by hand proves nothing: a handle can be leaked, and the thread then
// outlives the frame it borrows from.
void bad_borrow_into_unscoped_thread() {
  std::atomic<long> counter{0};
  auto h = reloco::spawn([&counter]() noexcept { // expect: reloco-borrow
    for (int i = 0; i < 1000; ++i)
      counter.fetch_add(1, std::memory_order_relaxed);
  });
  std::move(*h).join();
  sink(counter.load());
}

// case: good moved_into_thread run tsan
void good_moved_into_thread() {
  long total = 5;
  auto h = reloco::spawn([total]() noexcept { return total * 2; }); // a copy: nothing is shared
  sink(std::move(*h).join());
}

// case: good locked_allocator_shared_by_threads run tsan
// A context behind a real lock is Sync: its handle goes to any thread, and so do the containers built from it.
void good_locked_allocator_shared_by_threads() {
  reloco::malloc_allocator<std::mutex> heap{reloco::default_allocator(), 64 * 1024};
  const reloco::allocator_ref a = heap.ref();
  auto r = reloco::scope([a](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([a]() noexcept {
      reloco::vector<int> v(a);
      for (int i = 0; i < 64; ++i)
        (void)v.try_push_back(i);
    });
    reloco::vector<int> w(a);
    for (int i = 0; i < 64; ++i)
      (void)w.try_push_back(i);
  });
  sink(r.has_value() ? 1 : 0);
}

// case: bad unsynchronized_context_behind_a_safe_handle
// An arena's bump pointer has no lock: a safe handle to it would let containers on two threads race on it.
void bad_unsynchronized_context_behind_a_safe_handle() {
  reloco::arena_allocator_context ctx(1024);
  reloco::allocator_ref a(reloco::arena_allocator_tag{}, ctx); // expect: reloco-send-sync
  reloco::vector<int> v(a);
  (void)v.try_push_back(1);
  sink(v.size());
}
