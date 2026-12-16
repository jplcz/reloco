// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D2: a thread may borrow a local only if it is joined before the local dies. A detached thread, or one whose
// handle outlives the local, may not borrow it.
//
// Rust:      thread::spawn requires 'static; thread::scope lets threads borrow locals because it joins them.
// Prevents:  a thread reading or writing a local after its scope ended.
// Derived:   the join handle carries the closure's borrows (B6); joining ends them; detaching makes them permanent.

#include "rules.hpp"

#include <reloco/thread.hpp>

#include <atomic>
#include <optional>
#include <string>
#include <utility>

using rules::sink;

namespace d2 {
inline std::atomic<bool> go{false}; // NOLINT(reloco-mutable-global): an atomic
} // namespace d2

// case: bad handle_outlives_borrowed_local run
void bad_handle_outlives_borrowed_local() {
  d2::go.store(false);
  std::optional<reloco::join_handle<long>> keep;
  {
    const std::string s(40, 'x');
    auto h = reloco::spawn([&s]() noexcept { // expect: reloco-borrow-check|reloco-send-sync @dies
      while (!d2::go.load())
        ;
      return static_cast<long>(s[0]);
    });
    keep.emplace(std::move(*h));
  }
  d2::go.store(true);
  sink(std::move(*keep).join()); // expect: reloco-borrow-check @dies
}

// case: good joined_within_scope run
void good_joined_within_scope() {
  const std::string s(40, 'x');
  auto h = reloco::spawn([&s]() noexcept { return static_cast<long>(s[0]); }); // scoped: joined below
  sink(std::move(*h).join());
}

// case: bad detached_thread_borrows_local
void bad_detached_thread_borrows_local() {
  const std::string s(40, 'x');
  auto h = reloco::spawn([&s]() noexcept { return static_cast<long>(s[0]); });
  std::move(*h).detach(); // expect: reloco-borrow-check|reloco-send-sync
}
