// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mdns.hpp
 * @brief Runs a responder, a browser or a host query of `net/mdns.hpp` on a reactor.
 *
 * @code
 * auto socket = io::mdns_socket();                      // IPv4, on an interface that the system picks
 * mdns::responder offer({"lamp", addresses}, services); // must stay where it is
 * io::mdns_runner<io::reactor, mdns::responder> runner(r);
 * runner.start(*socket, offer, random,
 *   [](mdns::responder &o) noexcept { if (o.is_ready()) ... },     // it has its names, or others
 *   [](reloco::result<void> end) noexcept { ... });
 * runner.leave();                                       // says goodbye, and ends
 *
 * mdns::host_query ask("lamp");                         // C++20: until found, or not any more
 * auto end = co_await io::mdns_run(r, *socket, ask, random, [](mdns::host_query &q) noexcept {
 *   if (!q.addresses().empty()) q.leave({});
 * });
 * @endcode
 *
 * Each needs a socket of its own. A machine with several networks needs one socket, and one runner, for each interface;
 * the same holds for IPv6 besides IPv4.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "../net/mdns.hpp"
#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "detail/operation_awaiter.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief A socket in the IPv4 group, on the interface that has the address @p on. Other programs may have one, too. */
[[nodiscard]] inline result<reloco::net::udp_socket>
mdns_socket(const reloco::net::ipv4_address &on = reloco::net::ipv4_address::any()) noexcept {
  namespace mdns = reloco::net::mdns;
  auto s =
      reloco::net::udp_socket::bind_shared(reloco::net::socket_address(reloco::net::ipv4_address::any(), mdns::port));
  if (!s) {
    return s;
  }
  if (auto r = s->join_group(mdns::group(), on); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = on == reloco::net::ipv4_address::any() ? result<void>() : s->set_multicast_interface(on); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = s->set_multicast_hops(255); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = s->set_nonblocking(true); !r) {
    return reloco::unexpected(r.error());
  }
  return s;
}
/** @brief The same for IPv6, on the interface with this number; 0 lets the system pick. */
[[nodiscard]] inline result<reloco::net::udp_socket> mdns_socket_v6(std::uint32_t interface_index = 0) noexcept {
  namespace mdns = reloco::net::mdns;
  auto s =
      reloco::net::udp_socket::bind_shared(reloco::net::socket_address(reloco::net::ipv6_address::any(), mdns::port));
  if (!s) {
    return s;
  }
  if (auto r = s->join_group(mdns::group_v6(), interface_index); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = s->set_multicast_interface(interface_index); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = s->set_multicast_hops(255); !r) {
    return reloco::unexpected(r.error());
  }
  if (auto r = s->set_nonblocking(true); !r) {
    return reloco::unexpected(r.error());
  }
  return s;
}

/** @brief Runs one @p Node, a class of `net/mdns.hpp`; see the file comment. It has buffers of 3 KiB. */
template <typename Reactor, typename Node> class mdns_runner {
public:
  using value_type = void;
  using cancel_signal = typename Reactor::cancel_signal;
  using change_type = inplace_function<void(Node &), RELOCO_IO_HANDLER_CAPACITY>;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit mdns_runner(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), strand_(r), stop_(r), send_(r, strand_), receive_(r, strand_), step_(r, strand_),
        quit_(r, strand_), leave_(r, strand_), done_(r) {
    // The handlers reach this runner through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a runner does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const self_pointer self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->pump(); });
      step_.on_run([self]() noexcept { self->step(); });
      quit_.on_run([self]() noexcept { self->quit(); });
      leave_.on_run([self]() noexcept { self->say_goodbye(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  mdns_runner(const mdns_runner &) = delete;
  mdns_runner &operator=(const mdns_runner &) = delete;
  /** @brief The handlers do not run. */
  ~mdns_runner() = default;

  /**
   * @brief Starts @p node, which this has alone until the end: use it in @p on_change, which gets it each time
   * something changed. @p on_end gets why it ended: nothing after `leave`, `operation_canceled` after `cancel` or when
   * @p cancel is emitted, `invalid_argument` if the node could not start, or the error of the socket. Not while
   * `busy()`.
   */
  template <typename Change, typename Handler>
  void start(const reloco::net::udp_socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Node &node RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint64_t random,
             Change &&on_change RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             Handler &&on_end RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(socket, node, random, std::forward<Change>(on_change), std::forward<Handler>(on_end), cancel.as_ptr());
  }
  /** @brief Says goodbye if the node offers something, and ends. Any thread. */
  void leave() noexcept {
    if (busy()) {
      (void)leave_.post();
    }
  }
  /** @brief Ends it at once. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      (void)quit_.post(); // that alone, as the handler may destroy this as soon as anything can be seen
    }
  }
  /** @brief Started, and `on_end` not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = detail::pinned_self<mdns_runner>;

  template <typename Change, typename Handler>
  void begin(const reloco::net::udp_socket &socket, Node &node, std::uint64_t random, Change &&on_change,
             Handler &&on_end, value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Change &, Node &>, "io: on_change must be callable noexcept with Node &");
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: on_end must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    socket_ = std::addressof(socket);
    node_ = std::addressof(node);
    random_ = random;
    change_ = std::forward<Change>(on_change);
    handler_ = std::forward<Handler>(on_end);
    outcome_ = {};
    (void)quit_.cancel();
    (void)leave_.cancel();
    canceled_ = false;
    leaving_ = false;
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
      if (canceled_) {
        end(reloco::unexpected(error::operation_canceled));
      } else {
        open();
      }
    }
    settle();
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> start_node() noexcept {
    RELOCO_UNSAFE("the socket and the node are those of start(), which outlive this") {
      const auto local = socket_->local_address();
      if (!local) {
        return reloco::unexpected(local.error());
      }
      v4_ = local->is_ipv4();
      return node_->start(time(), random_);
    }
  }
  RELOCO_NOINLINE void open() noexcept {
    if (const auto r = start_node(); !r) {
      end(r);
      return;
    }
    receive();
    if (leaving_) {
      say_goodbye();
    } else {
      go_on();
    }
  }
  void quit() noexcept {
    canceled_ = true;
    if (active_) {
      end(reloco::unexpected(error::operation_canceled));
      settle();
    }
  }
  void say_goodbye() noexcept {
    leaving_ = true;
    if (active_ && !ending_) {
      RELOCO_UNSAFE("the node of start(), which outlives this") { node_->leave(time()); }
      go_on();
      settle();
    }
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  void pump() noexcept {
    go_on();
    settle();
  }

  /** @brief Tells what changed, sends what there is to send, and sets the timer. */
  void go_on() noexcept {
    if (!active_ || ending_) {
      return;
    }
    RELOCO_UNSAFE("the node of start(), which outlives this, and is used only here, on the strand") {
      if (node_->take_change()) {
        change_(*node_);
      }
      if (sending_) {
        return; // goes on when that is done
      }
      const std::size_t size = node_->poll(time(), out_.as_span());
      if (size != 0) {
        send_to_group(size);
        return;
      }
      if (node_->take_change()) {
        change_(*node_);
      }
      if (node_->finished()) {
        end({});
      } else if (const auto next = node_->deadline(); next.has_value()) {
        timer_.start_at(*reactor_, *next);
      }
    }
  }
  RELOCO_NOINLINE void send_to_group(std::size_t size) noexcept {
    send(size, v4_ ? reloco::net::socket_address(reloco::net::mdns::group(), reloco::net::mdns::port)
                   : reloco::net::socket_address(reloco::net::mdns::group_v6(), reloco::net::mdns::port));
  }
  RELOCO_NOINLINE void send(std::size_t size, const reloco::net::socket_address &to) noexcept {
    sending_ = true;
    RELOCO_UNSAFE("as in the constructor; the socket is that of start(), which outlives this") {
      const self_pointer self(this);
      async_send_to(
          send_, *socket_, out_.as_span().first(size), to,
          [self](const result<std::size_t> &) noexcept { self->sent(); }, stop_);
    }
  }
  void sent() noexcept { // or not: the network may be away for a while, and what matters is said again
    sending_ = false;
    go_on();
    settle();
  }
  RELOCO_NOINLINE void receive() noexcept {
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
    if (!ending_ && d) {
      RELOCO_UNSAFE("the node of start(), which outlives this") {
        // While something is sent there is no room for an answer to one alone: it will ask again.
        const span<std::byte> room = sending_ ? span<std::byte>() : out_.as_span();
        const std::size_t size =
            node_->receive(in_.as_span().first(std::min(d->size, in_.size())), d->sender, time(), room);
        if (size != 0) {
          send(size, d->sender);
        }
      }
    } else if (!ending_ && d.error() != error::connection_refused && d.error() != error::connection_reset &&
               d.error() != error::message_too_large) {
      end(reloco::unexpected(d.error()));
    }
    if (!ending_) {
      receive();
      go_on();
    }
    settle();
  }
  void end(const result<void> &how) noexcept {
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
    const result<void> outcome = outcome_;
    change_ = change_type{};
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(outcome);
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const reloco::net::udp_socket> socket_{};
  value_ptr<Node> node_{};
  std::uint64_t random_{0};
  change_type change_{};
  handler_type handler_{};
  result<void> outcome_{};
  array<std::byte, reloco::net::mdns::max_message> out_{};
  array<std::byte, 1500> in_{};
  bool v4_{true};
  bool canceled_{false};
  bool leaving_{false};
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
  typename Reactor::completion leave_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io

namespace reloco {
template <typename Platform, typename Node>
struct RELOCO_UNSAFE("under a multi-threaded reactor the callbacks run one at a time, on the runner's strand, which "
                     "begun_ and done_ order with its owner; the handlers are Send (start requires it), the node is "
                     "used only there, and the reactor and the socket are Sync and outlive it")
    is_send<io::mdns_runner<io::basic_reactor<Platform, io::multi_threaded>, Node>> : is_send<Node> {};
template <typename Platform, typename Node>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::mdns_runner<io::basic_reactor<Platform, io::multi_threaded>, Node>> : std::true_type {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Reactor, typename Node, typename Change> struct RELOCO_POINTER start_mdns {
  const reloco::net::udp_socket &socket;
  Node &node;
  std::uint64_t random;
  Change change;
  template <typename Handler>
  void operator()(mdns_runner<Reactor, Node> &op, Handler handler,
                  value_ptr<const typename Reactor::cancel_signal> cancel) noexcept {
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null, and is the signal of mdns_run, which outlives the operation") {
        op.start(socket, node, random, std::move(change), handler, *cancel);
      }
    } else {
      op.start(socket, node, random, std::move(change), handler);
    }
  }
};
} // namespace detail

/** @brief `co_await`: runs @p node until it leaves, which @p on_change may make it do; `result<void>` (see
 * `mdns_runner::start`). */
template <typename Reactor, typename Node, typename Change>
detail::operation_awaiter<Reactor, mdns_runner<Reactor, Node>, detail::start_mdns<Reactor, Node, Change>>
mdns_run(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &socket RELOCO_LIFETIMEBOUND,
         Node &node RELOCO_LIFETIMEBOUND, std::uint64_t random, Change on_change RELOCO_LIFETIMEBOUND,
         optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {socket, node, random, std::move(on_change)}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS
