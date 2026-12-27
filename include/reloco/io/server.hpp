// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file server.hpp
 * @brief Accepting connections for as long as a program runs: a limit on how many there are at once, a pause when the
 * system has no descriptors left, and an end that lets open connections finish.
 *
 * @code
 * reloco::task<void> session(reloco::net::tcp_connection peer, io::server_signals<reactor> end) {
 *   ...                                            // stop between requests once end.closing() is emitted,
 * }                                                // and give end.stop() to every wait
 *
 * io::server_options options;
 * options.max_connections = 500;
 * auto ended = co_await io::serve(r, listener, options, session, shutdown);   // until `shutdown` is emitted
 * @endcode
 *
 * In C++17, `accept_loop` hands each connection to a handler, with a permit that keeps its place under the limit.
 *
 * At the limit, new connections wait in the listener's queue; they are not refused. Running out of descriptors or
 * memory does not end the server: it tries again after a pause that grows from 5 ms to 1 s. (macOS closes
 * the connection it had no descriptor for; elsewhere it stays in the queue.)
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../backoff.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "async_sync.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief Whether accepting may work again once something else has let go of a descriptor or memory. */
[[nodiscard]] constexpr bool passes_with_time(error e) noexcept {
  return e == error::too_many_open_files || e == error::resource_exhausted || e == error::allocation_failed ||
         e == error::capacity_exceeded; // ENOBUFS, or a platform with a fixed number of watches
}
[[nodiscard]] inline retry_backoff accept_pause() noexcept {
  return retry_backoff(duration::from_millis(5), duration::from_secs(1));
}
} // namespace detail

/**
 * @brief Accepts connections of @p Listener, a `tcp_listener` or `unix_listener`, one after another until `stop`. Must
 * outlive the wait for its end handler; the semaphore must outlive the permits.
 */
template <typename Reactor, typename Listener = reloco::net::tcp_listener> class accept_loop {
  using accept_op = detail::fd::accept_socket_op<Listener>;

public:
  using connection = typename accept_op::value_type;
  using permit = semaphore_permit<Reactor>;
  using connection_handler = inplace_function<void(connection, permit), RELOCO_IO_HANDLER_CAPACITY>;
  using end_handler = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit accept_loop(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), stop_(r), strand_(r), turn_(r), accept_(r, strand_), go_on_(r, strand_),
        quit_(r, strand_), done_(r) {
    // The handlers reach this loop through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an accept_loop does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one") {
      const detail::pinned_self<accept_loop> self(this);
      turn_.on_acquired([self](permit p) noexcept {
        self->permit_.emplace(std::move(p));
        (void)self->go_on_.post(); // onto the strand
      });
      go_on_.on_run([self]() noexcept { self->accept(); });
      quit_.on_run([self]() noexcept { (void)self->stop_.emit(); });
      pause_.set_strand(strand_);
      pause_.on_expiry([self]() noexcept { self->accept(); });
      stopped_.set_strand(strand_);
      stopped_.on_cancel([self]() noexcept { self->on_stop(); });
      done_.on_run([self]() noexcept { self->deliver(); });
    }
  }
  accept_loop(const accept_loop &) = delete;
  accept_loop &operator=(const accept_loop &) = delete;
  ~accept_loop() = default;

  /**
   * @brief Accepts connections of @p on. Each takes a permit of @p slots, on the same reactor.
   * @param on_connection `void(connection, semaphore_permit<Reactor>) noexcept`: called for one connection at a time.
   * Keep the permit as long as the connection. It must not destroy the loop.
   * @param on_end `void(result<void>) noexcept`: called once, after `stop` (no error) or when the listener fails.
   */
  template <typename OnConnection, typename OnEnd>
  void start(const Listener &on RELOCO_LIFETIME_CAPTURE_BY_THIS,
             const semaphore<Reactor> &slots RELOCO_LIFETIME_CAPTURE_BY_THIS,
             OnConnection &&on_connection RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             OnEnd &&on_end RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    static_assert(std::is_nothrow_invocable_v<OnConnection &, connection, permit>,
                  "io: on_connection must be callable noexcept with a connection and a semaphore_permit<Reactor>");
    static_assert(std::is_nothrow_invocable_v<OnEnd &, result<void>>,
                  "io: on_end must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: accept_loop started while it is running");
    listener_ = std::addressof(on);
    slots_ = std::addressof(slots);
    on_connection_ = std::forward<OnConnection>(on_connection);
    on_end_ = std::forward<OnEnd>(on_end);
    failure_ = result<void>();
    pauses_ = detail::accept_pause();
    (void)quit_.cancel();
    stop_.reset();
    busy_.store(true, std::memory_order_release);
    active_.store(true, std::memory_order_release);
    stopped_.connect(stop_);
    (void)go_on_.post();
  }

  /** @brief Accepts no more connections. Those handed over go on. Any thread. */
  void stop() const noexcept {
    if (busy()) {
      (void)quit_.post(); // that alone, as the end handler may destroy the loop as soon as anything can be seen
    }
  }
  /** @brief Started, and its end handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  // Everything from here to end() runs on the strand, one at a time.

  void accept() noexcept {
    if (!active_.load(std::memory_order_relaxed)) {
      permit_ = nullopt; // granted while stop() came
      return;
    }
    if (stop_.emitted()) {
      end({});
      return;
    }
    RELOCO_UNSAFE("as in the constructor; listener_ and slots_ are what start() captured, which outlive the loop") {
      if (!permit_.has_value()) {
        turn_.wait(*slots_);
        return;
      }
      const detail::pinned_self<accept_loop> self(this);
      accept_.start(
          accept_op(*listener_), [self](result<connection> c) noexcept { self->accepted(std::move(c)); },
          std::addressof(stop_));
    }
  }

  void accepted(result<connection> &&c) noexcept {
    if (c) {
      pauses_.reset();
      optional<permit> p = std::exchange(permit_, nullopt);
      on_connection_(std::move(*c), std::move(*p));
    } else if (detail::passes_with_time(c.error())) {
      RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the loop") {
        pause_.start_after(*reactor_, *pauses_.next());
      }
      return;
    } else if (!(c.error() == error::operation_canceled && stop_.emitted())) {
      end(reloco::unexpected(c.error()));
      return;
    }
    accept();
  }

  /** @brief Ends a wait for a permit or a pause; what else is running sees the signal itself. */
  void on_stop() noexcept {
    if (active_.load(std::memory_order_relaxed) && (turn_.cancel() || pause_.cancel())) {
      end({});
    }
  }

  void end(result<void> r) noexcept {
    active_.store(false, std::memory_order_relaxed);
    permit_ = nullopt;
    failure_ = r;
    (void)done_.post(); // nothing of *this after this line
  }

  /** @brief Not on the strand, so that the handler may destroy this. */
  void deliver() noexcept {
    (void)stopped_.disconnect();
    const result<void> r = failure_;
    end_handler handler = std::exchange(on_end_, end_handler{});
    busy_.store(false, std::memory_order_release);
    handler(r);
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const Listener> listener_{};
  value_ptr<const semaphore<Reactor>> slots_{};
  connection_handler on_connection_{};
  end_handler on_end_{};
  optional<permit> permit_{};
  result<void> failure_{};
  retry_backoff pauses_{detail::accept_pause()};
  std::atomic<bool> busy_{false};
  std::atomic<bool> active_{false};
  typename Reactor::cancel_signal stop_;
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  semaphore_waiter<Reactor> turn_;
  fd_operation<Reactor, accept_op> accept_;
  typename Reactor::completion go_on_;
  typename Reactor::completion quit_; // emits stop_ on the strand
  typename Reactor::completion done_;
  typename Reactor::timer pause_{};
  typename Reactor::cancel_slot stopped_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

/** @brief How `serve` runs. */
struct server_options {
  std::size_t max_connections{1024}; ///< At once; more wait in the listener's queue.
  /** @brief How long open connections may go on after the shutdown began; nothing: as long as they want. */
  optional<duration> grace{duration::from_secs(10)};
};

} // namespace reloco::io

namespace reloco {
template <typename Platform, typename Listener>
struct RELOCO_UNSAFE("under a multi-threaded reactor its callbacks run one at a time: on its strand, which go_on_ and "
                     "done_ order with its owner and with the permit's handler; the handlers are Send (start requires "
                     "it), and the reactor, listener and semaphore are Sync and outlive it")
    is_send<io::accept_loop<io::basic_reactor<Platform, io::multi_threaded>, Listener>> : std::true_type {};
template <typename Platform, typename Listener>
struct RELOCO_UNSAFE("shared access only reads busy() and posts a completion, both safe from any thread")
    is_sync<io::accept_loop<io::basic_reactor<Platform, io::multi_threaded>, Listener>> : std::true_type {};
} // namespace reloco

#include "task_group.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief How a connection of `serve` learns that the server ends. Valid as long as the connection's task runs. */
template <typename Reactor> class RELOCO_POINTER server_signals {
public:
  using cancel_signal = typename Reactor::cancel_signal;
  server_signals(const cancel_signal &closing RELOCO_LIFETIMEBOUND,
                 const cancel_signal &stop RELOCO_LIFETIMEBOUND) noexcept
      : closing_(std::addressof(closing)), stop_(std::addressof(stop)) {}

  /** @brief The server is shutting down: finish what was begun, and begin nothing new. */
  [[nodiscard]] const cancel_signal &closing() const noexcept {
    RELOCO_UNSAFE("the signal serve() was given, which outlives the server and its tasks") { return *closing_; }
  }
  /** @brief The grace period is over: end at once. Give it to every wait. */
  [[nodiscard]] const cancel_signal &stop() const noexcept {
    RELOCO_UNSAFE("serve()'s own signal, which outlives its tasks") { return *stop_; }
  }

private:
  value_ptr<const cancel_signal> closing_;
  value_ptr<const cancel_signal> stop_;
};

} // namespace reloco::io

namespace reloco {
template <typename Platform>
struct RELOCO_UNSAFE("two borrows of a multi-threaded reactor's signals, which are Sync")
    is_send<io::server_signals<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
} // namespace reloco

namespace reloco::io {

namespace detail {
/** @brief Runs one connection. Its error is its own business, not the server's. */
template <typename Reactor, bool Local>
reloco::task<void, !handlers_cross_threads<Reactor>>
serve_one(reloco::task<void, Local> session RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)
              RELOCO_MAY_MIGRATE_IF(handlers_cross_threads<Reactor>),
          semaphore_permit<Reactor> place) {
  (void)co_await std::move(session);
  place.release(); // before the server may end
}
} // namespace detail

/**
 * @brief Serves connections of @p on until @p shutdown is emitted: calls `make(connection, server_signals<Reactor>)`
 * for each, and runs the `task<void>` or `local_task<void>` it gives. Then lets open connections finish, for
 * `options.grace`, before it stops them; it ends when all have ended.
 *
 * @p make lives until all connections have ended, so it may be a lambda that is a coroutine and uses its captures. What
 * a connection's task ends with is ignored. The outcome is an error only if the listener fails.
 */
template <typename Reactor, typename Listener, typename Make>
reloco::task<void> serve(const Reactor &r, const Listener &on, server_options options, Make make,
                         const typename Reactor::cancel_signal &shutdown) {
  semaphore<Reactor> places(r, options.max_connections);
  typename Reactor::cancel_signal stop(r);
  task_group<Reactor> sessions(r);
  retry_backoff pauses = detail::accept_pause();
  result<void> failure{};
  while (failure && !shutdown.emitted()) {
    auto place = co_await acquire(places, 1, shutdown);
    if (!place) {
      break;
    }
    auto peer = co_await async_accept(r, on, shutdown);
    if (peer) {
      pauses.reset();
      // Without memory for the task the connection is closed, and the server goes on.
      (void)sessions.spawn(detail::serve_one<Reactor>(make(std::move(*peer), server_signals<Reactor>(shutdown, stop)),
                                                      std::move(*place)));
    } else if (detail::passes_with_time(peer.error())) {
      (void)co_await sleep_for(r, *pauses.next(), shutdown);
    } else if (!(peer.error() == error::operation_canceled && shutdown.emitted())) {
      failure = reloco::unexpected(peer.error());
    }
  }
  typename Reactor::timer grace;
  if (options.grace.has_value()) {
    grace.on_expiry([&stop]() noexcept { (void)stop.emit(); });
    grace.start_after(r, *options.grace);
  }
  (void)co_await sessions.join();
  (void)grace.cancel();
  co_await std::move(failure);
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS
