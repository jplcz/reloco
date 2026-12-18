// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D2: a thread may borrow a local only inside a scope, which joins it before the scope returns. spawn
// requires a closure that borrows nothing (F: 'static), however the handle is used afterwards: a handle that is
// joined by hand can as well be kept past the local, detached, or leaked.
//
// Rust:      thread::spawn requires F: Send + 'static; thread::scope lets threads borrow locals because it joins them.
// Prevents:  a thread reading or writing a local after its scope ended.
// Derived:   a parameter marked RELOCO_REQUIRE_STATIC takes no borrow of a local; a scope keeps what its threads
//            borrow (RELOCO_KEEPS_BORROWS) until it ends.

#include "rules.hpp"

#include <reloco/scope.hpp>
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
    auto h = reloco::spawn([&s]() noexcept { // expect: reloco-borrow
      while (!d2::go.load())
        ;
      return static_cast<long>(s.size());
    });
    keep.emplace(std::move(*h));
  }
  d2::go.store(true);
  sink(std::move(keep).value().join());
}

// case: good joined_within_scope run
void good_joined_within_scope() {
  const std::string s(40, 'x');
  long size = 0;
  auto r = reloco::scope([&s, &size](reloco::thread_scope &sc) noexcept {
    auto h = sc.spawn([&s]() noexcept { return static_cast<long>(s.size()); });
    if (h)
      size = std::move(*h).join();
  });
  sink(r.has_value() ? size : -1);
}

// case: bad detached_thread_borrows_local
void bad_detached_thread_borrows_local() {
  const std::string s(40, 'x');
  auto h = reloco::spawn([&s]() noexcept { return static_cast<long>(s.size()); }); // expect: reloco-borrow
  if (h)
    std::move(*h).detach();
}
