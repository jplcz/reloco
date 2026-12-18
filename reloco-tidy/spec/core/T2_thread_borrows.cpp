// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule T2: a thread borrows only what outlives it. What a free-running thread takes (std::thread, std::jthread,
// std::async, a parameter declared RELOCO_REQUIRE_STATIC) borrows nothing but globals: the thread may outlive any
// scope, as a joining handle can be leaked. Threads that borrow run in a scope that joins them before it returns
// (thread_scope): what they borrow must outlive the scope, and the borrows they hold conflict with the rest of
// the scope as any other borrow does.
//
// Rust:      std::thread::spawn<F: Send + 'static>; std::thread::scope for borrowing threads. A destructor that
//            joins cannot make borrowing sound, because safe code can leak the handle (the 2015 "leakpocalypse").
// Prevents:  a thread reading a local after its scope ended; data races between a thread and its spawner.
// Declared:  RELOCO_REQUIRE_STATIC on a parameter, the bound a thread-spawning function states (Rust's 'static).

#include "rules.hpp"
#include "toy.hpp"

#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using rules::sink;

namespace t2 {
inline std::atomic<long> total{0}; // NOLINT(reloco-unsafe): an atomic global
} // namespace t2

// case: bad thread_borrows_local
void bad_thread_borrows_local() {
  long n = 0;
  std::thread t([&n]() { ++n; }); // expect: reloco-borrow
  t.join();
  sink(n);
}

// case: bad thread_borrows_what_a_parameter_refers_to
void bad_thread_borrows_what_a_parameter_refers_to(const std::string &s) {
  std::thread t([&s]() { sink(static_cast<long>(s.size())); }); // expect: reloco-borrow
  t.detach();
}

// case: good thread_takes_copies
void good_thread_takes_copies(const std::string &s) {
  std::thread t([copy = s]() { sink(static_cast<long>(copy.size())); });
  t.join();
}

// case: good thread_uses_a_global
void good_thread_uses_a_global() {
  std::thread t([]() {
    RULES_UNSAFE("an atomic global") { t2::total.fetch_add(1); }
  });
  t.join();
}

// case: good scope_borrows_what_outlives_it
void good_scope_borrows_what_outlives_it() {
  const std::string s(40, 'x');
  long n = 0;
  toy::thread_scope([&s, &n](const toy::scope &sc) { sc.spawn([&s, &n]() { n += static_cast<long>(s.size()); }); });
  sink(n);
}

// case: bad scope_thread_borrows_a_local_of_the_scope
void bad_scope_thread_borrows_a_local_of_the_scope() {
  toy::thread_scope([](const toy::scope &sc) {
    long inner = 0;
    sc.spawn([&inner]() { ++inner; }); // expect: reloco-borrow
  });
}

// case: bad spawner_writes_what_a_scoped_thread_borrows
void bad_spawner_writes_what_a_scoped_thread_borrows() {
  long n = 0;
  toy::thread_scope([&n](const toy::scope &sc) {
    sc.spawn([&n]() { ++n; });
    ++n; // expect: reloco-borrow
  });
  sink(n);
}

// case: good scoped_threads_share_reads
void good_scoped_threads_share_reads() {
  const std::string s(40, 'x');
  toy::thread_scope([&s](const toy::scope &sc) {
    sc.spawn([&s]() { sink(static_cast<long>(s.size())); });
    sc.spawn([&s]() { sink(static_cast<long>(s.size())); });
    sink(static_cast<long>(s.size()));
  });
}

// case: bad thread_container_borrows
// emplace on a container of threads constructs a thread from its arguments: the same boundary as std::thread's.
void bad_thread_container_borrows() {
  long n = 0;
  std::vector<std::thread> pool;
  pool.emplace_back([&n]() { ++n; }); // expect: reloco-borrow
  for (auto &t : pool)
    t.join();
  sink(n);
}
