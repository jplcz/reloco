// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file io/detail/udp_query.hpp
 * @brief What `io/sntp.hpp` and `io/stun.hpp` have in common: a question in a datagram, sent again if there is no
 * answer.
 */

#include "../sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../../array.hpp"
#include "../../duration.hpp"
#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../net/address.hpp"
#include "../../optional.hpp"
#include "../../random.hpp"
#include "../../send_sync.hpp"
#include "../../span.hpp"
#include "../../value_ptr.hpp"
#include "../reactor.hpp"
#include "operation_awaiter.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io::detail {

/**
 * @brief One question at a time to a server, sent again until there is an answer. @p Protocol has the `value_type` of
 * an answer, the `options_type` with `attempts`, `max_answer`, and
 *
 * - `ask(random)`: the bytes of the question, in the protocol's own memory until the next call,
 * - `wait(options, n)`: for how long to wait for the answer to question `n`, from 0,
 * - `read(bytes, random, asked, now)`: the answer, or the error that ends the query; `bad_message` for no answer.
 */
template <typename Reactor, typename Protocol> class udp_query {
public:
  using value_type = typename Protocol::value_type;
  using options_type = typename Protocol::options_type;
  using cancel_signal = typename Reactor::cancel_signal;
  using handler_type = inplace_function<void(result<value_type>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit udp_query(const Reactor &r RELOCO_LIFETIMEBOUND, const options_type &options = {}) noexcept
      : reactor_(std::addressof(r)), options_(options), strand_(r), stop_(r), send_(r, strand_), receive_(r, strand_),
        step_(r, strand_), quit_(r, strand_), done_(r) {
    // The handlers reach this query through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a query does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const self_pointer self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->tick(); });
      step_.on_run([self]() noexcept { self->step(); });
      quit_.on_run([self]() noexcept { self->quit(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  udp_query(const udp_query &) = delete;
  udp_query &operator=(const udp_query &) = delete;
  /** @brief The handler does not run. */
  ~udp_query() = default;

  /**
   * @brief Asks @p server; @p handler gets what the protocol makes of the answer, on the reactor: `timed_out` if there
   * is none, or the error of the socket. Not while `busy()`. Ends with `operation_canceled` when @p cancel is emitted.
   */
  template <typename Handler>
  void start(const reloco::net::udp_socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS,
             const reloco::net::socket_address &server, std::uint64_t random,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(socket, server, random, std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, unless it has its answer. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      (void)quit_.post(); // that alone, as the handler may destroy this as soon as anything can be seen
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = pinned_self<udp_query>;

  template <typename Handler>
  void begin(const reloco::net::udp_socket &socket, const reloco::net::socket_address &server, std::uint64_t random,
             Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<value_type>>,
                  "io: the handler must be callable noexcept with result<value_type>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    socket_ = std::addressof(socket);
    server_ = server;
    random_ = random;
    handler_ = std::forward<Handler>(handler);
    outcome_ = reloco::unexpected(error::timed_out);
    (void)quit_.cancel();
    canceled_ = false;
    stop_.reset();
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives this; the "
                    "slot disconnects when it ends or dies") {
        slot_.connect(*cancel);
      }
    }
    begun_.store(true, std::memory_order_release); // hands the fields above to the strand
    (void)step_.post();
  }

  // Everything from here to deliver() runs on the strand, one at a time.

  void step() noexcept {
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      ending_ = false;
      left_ = options_.attempts;
      if (canceled_) {
        end(reloco::unexpected(error::operation_canceled));
      } else {
        receive();
        ask();
      }
    }
    settle();
  }
  void quit() noexcept {
    canceled_ = true;
    if (active_) {
      end(reloco::unexpected(error::operation_canceled));
      settle();
    }
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  void tick() noexcept {
    if (active_ && !ending_ && time() >= due_) {
      if (sending_) {
        end(reloco::unexpected(error::timed_out)); // it has not even left
      } else {
        ask();
      }
      settle();
    }
  }
  void ask() noexcept {
    if (left_ == 0) {
      end(reloco::unexpected(error::timed_out));
      return;
    }
    --left_;
    // Another number each time, or a late answer would seem to be a quick one.
    random_ = splitmix64(random_)();
    asked_ = time();
    due_ = asked_ + Protocol::wait(options_, options_.attempts - 1U - left_);
    sending_ = true;
    RELOCO_UNSAFE("as in the constructor; the socket is that of start(), and reactor_ that of the constructor, which "
                  "outlive this") {
      const self_pointer self(this);
      timer_.start_at(*reactor_, due_);
      async_send_to(
          send_, *socket_, protocol_.ask(random_), server_, [self](result<std::size_t> n) noexcept { self->sent(n); },
          stop_);
    }
  }
  void sent(const result<std::size_t> &n) noexcept {
    sending_ = false;
    if (!n && left_ == 0 && !ending_) {
      end(reloco::unexpected(n.error())); // or else it may work the next time
    }
    settle();
  }
  void receive() noexcept {
    receiving_ = true;
    RELOCO_UNSAFE("as in the constructor; the socket is that of start(), which outlives this") {
      const self_pointer self(this);
      async_receive_from(
          receive_, *socket_, in_.as_span(),
          [self](const result<reloco::net::udp_socket::datagram> &d) noexcept { self->received(d); }, stop_);
    }
  }
  void received(const result<reloco::net::udp_socket::datagram> &d) noexcept {
    receiving_ = false;
    if (!ending_ && d && d->sender == server_) { // others have no say
      const auto a = protocol_.read(in_.as_span().first(d->size), random_, asked_, time());
      if (a || a.error() != error::bad_message) {
        end(a);
      }
    } else if (!ending_ && !d && d.error() != error::connection_refused && d.error() != error::connection_reset) {
      end(reloco::unexpected(d.error())); // these two are about what was sent: it is sent again
    }
    if (!ending_) {
      receive();
    }
    settle();
  }
  void end(const result<value_type> &how) noexcept {
    if (!ending_) {
      ending_ = true;
      outcome_ = how;
      (void)timer_.cancel();
      (void)stop_.emit();
    }
  }
  /** @brief At the end of each handler: once nothing runs any more, that is all. */
  void settle() noexcept {
    if (active_ && ending_ && !sending_ && !receiving_) {
      active_ = false;
      (void)done_.post(); // nothing of *this after this line
    }
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    const result<value_type> outcome = outcome_;
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(outcome);
  }

  value_ptr<const Reactor> reactor_;
  options_type options_;
  value_ptr<const reloco::net::udp_socket> socket_{};
  reloco::net::socket_address server_{reloco::net::ipv4_address::any(), 0};
  std::uint64_t random_{0};
  handler_type handler_{};
  result<value_type> outcome_{reloco::unexpected(error::timed_out)};
  Protocol protocol_{};
  array<std::byte, Protocol::max_answer> in_{};
  unsigned left_{0};
  instant asked_{};
  instant due_{};
  bool canceled_{false};
  bool active_{false};
  bool ending_{false};
  bool sending_{false};
  bool receiving_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;              // ends the two operations
  send_to_operation<Reactor> send_;
  receive_from_operation<Reactor> receive_;
  typename Reactor::timer timer_{};
  typename Reactor::completion step_;
  typename Reactor::completion quit_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

template <typename Query> struct RELOCO_POINTER start_udp_query {
  const reloco::net::udp_socket &socket;
  reloco::net::socket_address server;
  std::uint64_t random;
  template <typename Handler, typename Signal>
  void operator()(Query &op, Handler handler, value_ptr<const Signal> cancel) noexcept {
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null, and is the signal of the awaiting function, which outlives the operation") {
        op.start(socket, server, random, handler, *cancel);
      }
    } else {
      op.start(socket, server, random, handler);
    }
  }
};

} // namespace reloco::io::detail

namespace reloco {
template <typename Platform, typename Protocol>
struct RELOCO_UNSAFE("under a multi-threaded reactor the callbacks run one at a time, on the query's strand, which "
                     "begun_ and done_ order with its owner; the handler is Send (start requires it), and the reactor "
                     "and the socket are Sync and outlive it")
    is_send<io::detail::udp_query<io::basic_reactor<Platform, io::multi_threaded>, Protocol>> : std::true_type {};
template <typename Platform, typename Protocol>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::detail::udp_query<io::basic_reactor<Platform, io::multi_threaded>, Protocol>> : std::true_type {};
} // namespace reloco

#endif // RELOCO_IO_HAS_SOCKETS
