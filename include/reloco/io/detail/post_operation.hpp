// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// An operation whose outcome is known when it starts: it only hands that to the handler, on the reactor.

#include "../../expected.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../send_sync.hpp"
#include "../reactor.hpp"

#include <atomic>
#include <type_traits>
#include <utility>

namespace reloco::io::detail {

template <typename Reactor> class post_operation {
public:
  using value_type = void;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit post_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : done_(r) { init(); }
  post_operation(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : done_(r, s) {
    init();
  }
  post_operation(const post_operation &) = delete;
  post_operation &operator=(const post_operation &) = delete;
  ~post_operation() = default;

  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }
  /** @brief Too late: the outcome is decided. */
  void cancel() const noexcept {}

  template <typename Handler>
  void start(result<void> outcome, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: the handler must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    outcome_ = std::move(outcome);
    handler_ = std::forward<Handler>(handler);
    busy_.store(true, std::memory_order_release);
    (void)done_.post();
  }

private:
  void init() noexcept {
    // The handler reaches this operation through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this operation does not move, and done_ dies with it, so its handler never runs on a dead one") {
      const pinned_self<post_operation> self(this);
      done_.on_run([self]() noexcept { self->deliver(); });
    }
  }
  /** @brief Nothing of *this is touched after the handler is called. */
  void deliver() noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    const result<void> outcome = outcome_;
    busy_.store(false, std::memory_order_release);
    handler(outcome);
  }

  handler_type handler_{};
  result<void> outcome_{};
  std::atomic<bool> busy_{false};
  typename Reactor::completion done_;
};

} // namespace reloco::io::detail

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("the handler is Send (start requires it) and runs once, ordered with start by the completion")
    is_send<io::detail::post_operation<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::detail::post_operation<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco
