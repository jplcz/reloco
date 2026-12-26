// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// The awaitable of an operation object: `Start` is called with the operation, a handler, and the cancel signal or null.

#include "../coroutine.hpp"

#if RELOCO_HAS_COROUTINES

#include "../../expected.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../value_ptr.hpp"

#include <memory>
#include <utility>

namespace reloco::io::detail {

template <typename Reactor, typename Operation, typename Start> class [[nodiscard]] RELOCO_POINTER operation_awaiter {
public:
  using value_type = typename Operation::value_type;

  operation_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, Start start RELOCO_LIFETIMEBOUND,
                    value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : start_(std::move(start)), cancel_(cancel), operation_(r) {}
  /** @brief For an operation made with the reactor and @p with, such as a `blocking_pool`. */
  template <typename With>
  operation_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, const With &with RELOCO_LIFETIMEBOUND,
                    Start start RELOCO_LIFETIMEBOUND,
                    value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : start_(std::move(start)), cancel_(cancel), operation_(r, with) {}
  operation_awaiter(const operation_awaiter &) = delete;
  operation_awaiter &operator=(const operation_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handler reaches this awaiter through a raw pointer, as operation_ holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and operation_, destroyed "
        "first, drops the handler, so it never runs on a dead awaiter; cancel_ outlives it") {
      const pinned_self<operation_awaiter> self(this);
      start_(operation_, [self](result<value_type> v) noexcept { self->finish(std::move(v)); }, cancel_);
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }
  [[nodiscard]] result<value_type> await_resume() noexcept {
    RELOCO_ASSERT(outcome_.has_value(), "io: operation resumed without an outcome");
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  void finish(result<value_type> &&v) noexcept {
    outcome_.emplace(std::move(v));
    sync_.complete(); // may resume, and so destroy, *this
  }

  Start start_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<result<value_type>> outcome_{};
  wait_sync sync_{};
  Operation operation_; // destroyed first
};

} // namespace reloco::io::detail

namespace reloco {
template <typename Platform, typename Operation, typename Start>
struct RELOCO_UNSAFE("the operation is Send, its handler runs once and is ordered with the setup by wait_sync's "
                     "countdown; what start_ and cancel_ borrow is Sync and outlives the awaiter; the coroutine it "
                     "resumes was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::detail::operation_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Operation, Start>>
    : is_send<Operation> {};
} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
