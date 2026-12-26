// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file blocking_channel.hpp
 * @brief `blocking_send` and `blocking_receive`: an `io::async_channel` used by a thread that may block, such as a
 * worker, to talk to callbacks and coroutines on a `multi_threaded` reactor (tokio's `blocking_send`/`blocking_recv`).
 *
 * @code
 * // on a thread of its own:
 * while (auto job = io::blocking_receive(jobs)) {
 *   (void)io::blocking_send(answers, work(*job));
 * }
 * @endcode
 *
 * Never call them on a thread that runs the reactor: whoever would end the wait may need that thread. They queue with
 * the waits on the reactor, in order.
 */

#include "../park.hpp"
#include "async_channel.hpp"

#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {

/** @brief A blocked thread's place in a channel's queue. */
class blocked_waiter final : private channel_waiter {
public:
  blocked_waiter() noexcept : channel_waiter(&blocked_waiter::wake) {}
  ~blocked_waiter() = default;

  /** @brief Has @p step try until it completes, blocking in between. It leaves the queue before this returns. */
  template <typename Step> [[nodiscard]] result<typename Step::value_type> run(Step step) noexcept {
    for (;;) {
      if (optional<result<typename Step::value_type>> done = step.attempt(this); done.has_value()) {
        return std::move(*done);
      }
      token_.park();
    }
  }

private:
  static void wake(const channel_waiter &w) noexcept {
    RELOCO_UNSAFE("only blocked_waiter's constructor gives this function to a waiter, so w is one; it is alive, as it "
                  "is in the queue, which it leaves under the lock the caller holds") {
      static_cast<const blocked_waiter &>(w).token_.unpark();
    }
  }
  reloco::detail::parker token_{};
};

template <typename Reactor> constexpr void check_blocking() noexcept {
  static_assert(handlers_cross_threads<Reactor>,
                "io: only a multi_threaded reactor's channel can be used by a thread that does not run the reactor");
}

} // namespace detail

/** @brief Sends @p value, blocking the thread while @p to is full. `invalid_state` if it is closed. */
template <typename Reactor, typename T>
[[nodiscard]] result<void> blocking_send(const async_channel<Reactor, T> &to,
                                         std::enable_if_t<true, T> value) noexcept {
  detail::check_blocking<Reactor>();
  detail::blocked_waiter w;
  return w.run(detail::send_step<Reactor, T>(to, std::move(value)));
}

/** @brief The next value of @p from, blocking the thread until there is one; `container_empty` once it is closed and
 * empty. */
template <typename Reactor, typename T>
[[nodiscard]] result<T> blocking_receive(const async_channel<Reactor, T> &from) noexcept {
  detail::check_blocking<Reactor>();
  detail::blocked_waiter w;
  return w.run(detail::receive_step<Reactor, T>(from));
}

} // namespace reloco::io
