// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// The Windows half of fd_ops.hpp, which includes this: fd_arg and fd_operation on iocp_platform's requests.
//
// An operation (Op) on requests:
//   value_type                                                          what it yields
//   optional<result<value_type>> advance(optional<result<std::size_t>>) takes the outcome of the last request, nothing
//                                                                       before the first; gives its own once it has one
//   iocp_request next()                                                 otherwise, what to do next

#include "../../expected.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../phantom_borrow.hpp"
#include "../../span.hpp"
#include "../../value_ptr.hpp"
#include "../iocp_platform.hpp"
#include "../op.hpp"
#include "stream_step.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief The borrow of whatever owns a socket, which a number does not show (see `phantom_borrow`). */
class RELOCO_POINTER RELOCO_PHANTOM_BORROW fd_owner_borrow {
public:
  constexpr fd_owner_borrow() noexcept = default;
  template <typename Owner>
  constexpr explicit fd_owner_borrow(const Owner &owner RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    (void)owner;
  }
};
} // namespace detail

/** @brief The socket an operation works on: a `SOCKET`, a `windows::socket_ref`, or anything with `borrow()`, such as a
 * socket of `windows/socket.hpp`. It is borrowed until the operation ends. */
class RELOCO_POINTER fd_arg {
public:
  constexpr fd_arg(SOCKET s) noexcept : socket_(s) {}
  template <typename Handle,
            std::enable_if_t<std::is_same_v<decltype(std::declval<const Handle &>().as_raw()), SOCKET>, int> = 0>
  fd_arg(const Handle &handle RELOCO_LIFETIMEBOUND) noexcept : socket_(handle.as_raw()), owner_(handle) {}
  template <
      typename Owner,
      std::enable_if_t<std::is_same_v<decltype(std::declval<const Owner &>().borrow().as_raw()), SOCKET>, long> = 0>
  fd_arg(const Owner &owner RELOCO_LIFETIMEBOUND) noexcept : socket_(owner.borrow().as_raw()), owner_(owner) {}

  [[nodiscard]] constexpr operator SOCKET() const noexcept { return socket_; }

private:
  SOCKET socket_;
  [[maybe_unused]] RELOCO_NO_UNIQUE_ADDRESS detail::fd_owner_borrow owner_{};
};

namespace detail::fd {

template <typename Reactor> constexpr void check_reactor() noexcept {
  static_assert(std::is_same_v<typename Reactor::platform_type::source_type, iocp_source>,
                "io: on Windows these operations need iocp_platform");
}

/** @brief An operation made of a step (`stream_step.hpp`), on a socket. */
template <typename Step> class RELOCO_POINTER stream_op {
public:
  using value_type = typename Step::value_type;

  stream_op(SOCKET s, Step step RELOCO_LIFETIMEBOUND) noexcept : socket_(s), step_(std::move(step)) {}

  [[nodiscard]] optional<result<value_type>> advance(optional<result<std::size_t>> last) noexcept {
    if (last.has_value()) {
      if (!*last) {
        return optional<result<value_type>>(reloco::unexpected(last->error()));
      }
      step_.moved(**last);
    }
    for (;;) {
      if (optional<result<value_type>> done = step_.check(); done.has_value() || !next_bytes().empty()) {
        return done;
      }
      step_.moved(0); // no room, or nothing to write: a request for 0 bytes would wait all the same
    }
  }
  [[nodiscard]] iocp_request next() noexcept {
    if constexpr (Step::reads) {
      return iocp_request::recv(socket_, step_.room());
    } else {
      return iocp_request::send(socket_, step_.data());
    }
  }

private:
  [[nodiscard]] auto next_bytes() noexcept {
    if constexpr (Step::reads) {
      return step_.room();
    } else {
      return step_.data();
    }
  }
  SOCKET socket_;
  Step step_;
};

} // namespace detail::fd

/**
 * @brief Runs one kind of socket operation (@p Op) at a time, ending each with a call to its handler on the reactor.
 * Use the aliases (`read_some_operation<Reactor>`, ...) and the `async_*` functions.
 *
 * It carries out one request after another until the operation says it is done. A cancellation takes the request back
 * from Windows; if it had finished all the same, what it moved counts.
 */
template <typename Reactor, typename Op> class RELOCO_POINTER fd_operation {
public:
  using value_type = typename Op::value_type;
  using handler_type = inplace_function<void(result<value_type>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit fd_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : stop_(r), request_(r), completion_(r) {
    init();
  }
  /** @brief The handler, and the operation's own steps, run on @p s. */
  fd_operation(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : stop_(r), request_(r, s), completion_(r, s) {
    slot_.set_strand(s);
    init();
  }
  fd_operation(const fd_operation &) = delete;
  fd_operation &operator=(const fd_operation &) = delete;
  ~fd_operation() = default;

  /** @brief Whether an operation was started and its handler has not run yet. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

  /** @brief Ends the operation with `operation_canceled`, unless it has completed or is completing. Any thread;
   * does nothing when no operation runs. */
  void cancel() noexcept {
    if (busy()) {
      (void)stop_.emit();
    }
  }

  /** @brief Starts @p op; the `async_*` functions call this. @p handler gets the outcome on the reactor. */
  template <typename Handler>
  void start(Op op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    begin(std::forward<Handler>(handler));
    op_.emplace(std::move(op));
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal the async_* caller passed, which outlives "
                    "the operation; the slot disconnects when the operation ends or dies") {
        if (cancel->emitted()) {
          settle(reloco::unexpected(error::operation_canceled));
          return;
        }
        slot_.connect(*cancel); // runs soon if emitted meanwhile
      }
    }
    if (auto done = op_->advance(nullopt); done.has_value()) {
      settle(std::move(*done));
      return;
    }
    submit(); // nothing of *this after this line
  }

  /** @brief Ends at once with @p e, through @p handler on the reactor, like any other outcome: for an operation
   * that cannot even start. */
  template <typename Handler>
  void fail(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>), error e) noexcept {
    begin(std::forward<Handler>(handler));
    settle(reloco::unexpected(e));
  }

private:
  void init() noexcept {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this operation does not move, and its completion and slot die with it, so their handlers never run "
                  "on a dead operation") {
      const io::detail::pinned_self<fd_operation> self(this);
      completion_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { (void)self->stop_.emit(); });
    }
  }

  template <typename Handler> void begin(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<value_type>>,
                  "io: the handler must be callable noexcept with result<T>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    stop_.reset();
    handler_ = std::forward<Handler>(handler);
    busy_.store(true, std::memory_order_release);
  }

  /** @brief Hands Windows the next request. It may complete, and the handler destroy this, before it returns. */
  void submit() noexcept {
    RELOCO_UNSAFE("this operation does not move, and request_, destroyed first, drops its handler and takes the "
                  "request back, so neither outlives op_ and what it borrows") {
      const io::detail::pinned_self<fd_operation> self(this);
      request_.start(op_->next(), [self](result<std::size_t> n) noexcept { self->on_end(n); }, stop_);
    }
  }

  void on_end(const result<std::size_t> &n) noexcept {
    if (auto done = op_->advance(optional<result<std::size_t>>(n)); done.has_value()) {
      outcome_.emplace(std::move(*done));
    } else if (stop_.emitted()) {
      outcome_.emplace(reloco::unexpected(error::operation_canceled));
    } else {
      submit();
      return;
    }
    deliver(); // already on the reactor: no need to post
  }

  /** @brief Decided by start(): post the outcome (the handler never runs inside start). */
  void settle(result<value_type> &&outcome) noexcept {
    outcome_.emplace(std::move(outcome));
    (void)completion_.post();
  }

  /** @brief Hands the outcome to the handler, on the reactor. Nothing of *this is touched after the handler is
   * called: it may start the next operation, or destroy this one. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    RELOCO_ASSERT(outcome_.has_value(), "io: socket operation ended without an outcome");
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    op_ = nullopt; // closes a socket it still owns now, not when the next operation starts
    busy_.store(false, std::memory_order_release);
    if (handler) {
      handler(std::move(*outcome));
    }
  }

  // op_ before request_: request_, destroyed first, takes the buffers back from Windows.
  optional<Op> op_{};
  handler_type handler_{};
  optional<result<value_type>> outcome_{};
  std::atomic<bool> busy_{false};
  cancel_signal stop_; // what cancels the request: cancel(), or the caller's signal through slot_
  io_op<Reactor> request_;
  typename Reactor::completion completion_;
  typename Reactor::cancel_slot slot_{};
};

} // namespace reloco::io
