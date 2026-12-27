// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "scoped_threads.hpp"
#include "test_cell.hpp"

#include <reloco/io/reactor.hpp>
#include <reloco/lifetime.hpp>

#include <atomic>

/** Runs @p r on this thread, and on @p count - 1 more if it may be shared, until it has nothing left to do. */
template <typename Reactor> void run_on(const Reactor &r, [[maybe_unused]] int count) {
  if constexpr (reloco::io::handlers_cross_threads<Reactor>) {
    with_threads([&r, count](scoped_threads &threads) {
      for (int i = 1; i < count; ++i) {
        threads.spawn([&r]() noexcept { EXPECT_TRUE(r.run()); });
      }
      EXPECT_TRUE(r.run());
    });
  } else {
    EXPECT_TRUE(r.run());
  }
}

/**
 * Emits a signal on the thread that runs the reactor, soon after another thread has set a flag. The signal of a reactor
 * for one thread is for that thread only.
 */
template <typename Reactor> class emit_when {
public:
  using signal = typename Reactor::cancel_signal;

  emit_when(const Reactor &r RELOCO_LIFETIMEBOUND, const std::atomic<bool> &flag RELOCO_LIFETIMEBOUND,
            const signal &to RELOCO_LIFETIMEBOUND)
      : r_(r), flag_(flag), to_(to) {}
  emit_when(const emit_when &) = delete;
  emit_when &operator=(const emit_when &) = delete;

  void start() const {
    tick_->on_expiry([this]() noexcept {
      if (flag_.load()) {
        (void)to_.emit();
      } else {
        tick_->start_after(r_, reloco::duration::from_millis(1));
      }
    });
    tick_->start_after(r_, reloco::duration::from_millis(1));
  }

private:
  const Reactor &r_;
  const std::atomic<bool> &flag_;
  const signal &to_;
  test_cell<typename Reactor::timer> tick_{};
};
