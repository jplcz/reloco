// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// An operation made of parts that each move some bytes: requests to the kernel, or operations of a stream.
//
// What is done (Op):
//   value_type                                                          what it yields
//   optional<result<value_type>> advance(optional<result<std::size_t>>) takes the outcome of the last part, nothing
//                                                                       before the first; gives its own once it has one
// and otherwise what to do next, one of
//   request_type next()                                                 a request, when Part is an io_op
//   void begin(Part &, handler, const cancel_signal &)                  starts the part, which ends on the reactor

#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../send_sync.hpp"
#include "../../value_ptr.hpp"
#include "../op.hpp"
#include "../reactor.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io::detail {

/**
 * @brief Runs one operation (@p Op) at a time, ending each with a call to its handler on the reactor.
 *
 * It carries out one part after another until the operation says it is done. A cancellation takes the part back; if it
 * had finished all the same, what it moved counts.
 */
template <typename Reactor, typename Op, typename Part = io_op<Reactor>> class RELOCO_POINTER stepped_operation {
public:
  using value_type = typename Op::value_type;
  using handler_type = inplace_function<void(result<value_type>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit stepped_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : stop_(r), part_(r), completion_(r) {
    init();
  }
  /** @brief The handler, and the operation's own steps, run on @p s. */
  stepped_operation(const Reactor &r RELOCO_LIFETIMEBOUND,
                    const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : stop_(r), part_(r, s), completion_(r, s) {
    slot_.set_strand(s);
    init();
  }
  stepped_operation(const stepped_operation &) = delete;
  stepped_operation &operator=(const stepped_operation &) = delete;
  ~stepped_operation() = default;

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
      const io::detail::pinned_self<stepped_operation> self(this);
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

  /** @brief Begins the next part. It may end, and the handler destroy this, before it returns. */
  void submit() noexcept {
    RELOCO_UNSAFE("this operation does not move, and part_, destroyed first, drops its handler and takes the buffer "
                  "back, so neither outlives op_ and what it borrows") {
      const io::detail::pinned_self<stepped_operation> self(this);
      auto handler = [self](result<std::size_t> n) noexcept { self->on_end(n); };
      if constexpr (std::is_same_v<Part, io_op<Reactor>>) {
        part_.start(op_->next(), handler, stop_);
      } else {
        op_->begin(part_, handler, stop_);
      }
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
    RELOCO_ASSERT(outcome_.has_value(), "io: operation ended without an outcome");
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    op_ = nullopt; // closes a socket it still owns now, not when the next operation starts
    busy_.store(false, std::memory_order_release);
    if (handler) {
      handler(std::move(*outcome));
    }
  }

  // op_ before part_: part_, destroyed first, takes the buffers back.
  optional<Op> op_{};
  handler_type handler_{};
  optional<result<value_type>> outcome_{};
  std::atomic<bool> busy_{false};
  cancel_signal stop_; // what cancels the part: cancel(), or the caller's signal through slot_
  Part part_;
  typename Reactor::completion completion_;
  typename Reactor::cancel_slot slot_{};
};

} // namespace reloco::io::detail

namespace reloco {

template <typename Platform, typename Op, typename Part>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor the operation's parts run one after another, each begun by the end "
    "of the one before; the handler is Send (start and the async_* functions require it)")
    is_send<io::detail::stepped_operation<io::basic_reactor<Platform, io::multi_threaded>, Op, Part>> : std::true_type {
};
template <typename Platform, typename Op, typename Part>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::detail::stepped_operation<io::basic_reactor<Platform, io::multi_threaded>, Op, Part>> : std::true_type {
};

} // namespace reloco
