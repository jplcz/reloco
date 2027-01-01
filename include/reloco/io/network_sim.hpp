// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file network_sim.hpp
 * @brief Sockets and streams on a network that exists only in a test (`../network_sim.hpp`): they lose, delay, double
 * and reorder datagrams, and streams arrive in pieces and break. Code that is written for any socket or stream runs on
 * them as it is. With `manual_platform`, whose time is simulated, hours of it pass at once.
 *
 * @code
 * using reactor = io::basic_reactor<io::manual_platform>;
 * io::sim_network<reactor> net(r, seed);                         // datagrams
 * (void)net.open(2, alloc);
 * net.set_conditions(bad);
 * const auto client = net.socket(0);
 * io::coap_exchange<reactor, io::sim_socket<reactor>> get(r);    // or a coap_server, or your own
 * get.start(client, net.address(1), request, room, handler);
 *
 * io::sim_stream_pair<reactor> line(r, seed);                    // a connection
 * (void)line.open(4096, alloc);
 * line.set_conditions({.delay = duration::from_millis(40), .in_pieces = true});
 * line.break_after(n);                                           // for each n: does the program get over it?
 * (void)io::spawn(r, serve(r, line.first()));                    // code that takes any stream
 * @endcode
 *
 * - A `sim_network` has the operations of `network_sim`, such as `cut` and `heal`, and all of them are `const`: a
 *   handler can change the network while sockets wait on it.
 * - A `sim_stream` loses nothing and keeps the order, as TCP does. Its writes wait when too much is on its way. After
 *   `reset()` or `break_after(n)` both sides get `connection_reset`, and what was on its way is gone.
 * - While something is on its way to somebody who waits for it, `reactor::run` goes on.
 *
 * For reactors with one thread: with more, the same seed would not give the same network.
 */

#include "../allocator.hpp"
#include "../cell.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../instant.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../network_sim.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../random.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "../vec_deque.hpp"
#include "async_channel.hpp"
#include "detail/post_operation.hpp"
#include "reactor.hpp"
#include "sockets.hpp"
#include "stream.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

template <typename Reactor> class sim_network;
template <typename Reactor> class sim_stream_pair;

/** @brief How the bytes of a stream travel. */
struct sim_stream_conditions {
  duration delay{};                 ///< How long they take at least.
  duration jitter{};                ///< Up to so much more, at random; none overtakes another.
  std::uint64_t bytes_per_second{}; ///< 0 is no limit.
  bool in_pieces{false};            ///< Each read and write gets a random part of what it could.
};

namespace detail {

/** @brief One attempt of an operation on @p Core, which has `attempt(const Do &)`, a queue for those that wait, and
 * says when to look again. */
template <typename Core, typename Do> class RELOCO_POINTER sim_step {
public:
  using value_type = typename Do::value_type;
  sim_step(const Core &core RELOCO_LIFETIMEBOUND, Do what RELOCO_LIFETIMEBOUND) noexcept
      : core_(std::addressof(core)), what_(what) {}
  [[nodiscard]] optional<result<value_type>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE(
        "core_ is that of the network or stream the operation was started on, which outlives it; self is null "
        "or the operation's own waiter, which leaves the queue before it dies") {
      result<value_type> r = core_->attempt(what_);
      const bool wait = must_wait(r);
      if (self != nullptr) {
        const auto queue = core_->queue(what_).borrow_mut();
        wait ? queue->join(*self) : queue->leave(*self);
      }
      return wait ? nullopt : optional<result<value_type>>(std::move(r));
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("core_ is that of the network or stream the operation was started on, which outlives it") {
      core_->queue(what_).borrow_mut()->leave(self);
    }
  }

private:
  value_ptr<const Core> core_;
  Do what_;
};

/** @brief A connection: the bytes on their way in both directions. Direction 0 is read by the first side. */
template <typename Reactor> class RELOCO_OWNER sim_line {
public:
  enum class side : std::uint8_t { first, second };
  struct RELOCO_POINTER read {
    using value_type = std::size_t;
    side by;
    span<std::byte> out;
  };
  struct RELOCO_POINTER write {
    using value_type = std::size_t;
    side by;
    span<const std::byte> data;
  };

  sim_line(const Reactor &r RELOCO_LIFETIMEBOUND, std::uint64_t seed) noexcept
      : reactor_(std::addressof(r)), state_(std::in_place, seed) {
    RELOCO_UNSAFE("a line does not move, and its timers die with it, so their handlers never run on a dead one") {
      const pinned_self<sim_line> self(this);
      to_first_.timer.on_expiry([self]() noexcept { self->to_first_.readers.borrow()->wake_all(); });
      to_second_.timer.on_expiry([self]() noexcept { self->to_second_.readers.borrow()->wake_all(); });
    }
  }
  sim_line(const sim_line &) = delete;
  sim_line &operator=(const sim_line &) = delete;
  ~sim_line() = default;

  [[nodiscard]] result<void> open(std::size_t capacity, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    direction there(alloc);
    direction back(alloc);
    RELOCO_RETURN_IF_ERROR(there.reserve(capacity));
    RELOCO_RETURN_IF_ERROR(back.reserve(capacity));
    state &s = state_.get_mut();
    s.to_first = std::move(there);
    s.to_second = std::move(back);
    s.all.capacity = capacity;
    s.all.left = nullopt;
    s.all.is_stalled = false;
    s.all.is_broken = false;
    return {};
  }

  [[nodiscard]] const ref_cell<channel_queue> &queue(const read &r) const noexcept RELOCO_LIFETIMEBOUND {
    return (r.by == side::first ? to_first_ : to_second_).readers;
  }
  [[nodiscard]] const ref_cell<channel_queue> &queue(const write &w) const noexcept RELOCO_LIFETIMEBOUND {
    return (w.by == side::first ? to_second_ : to_first_).writers;
  }

  [[nodiscard]] result<std::size_t> attempt(const read &what) const noexcept {
    const instant now = time();
    result<std::size_t> got = std::size_t{0};
    optional<instant> later;
    bool breaks = false;
    {
      const auto guard = state_.borrow_mut();
      state &s = *guard;
      got = s.all.take(what.by == side::first ? s.to_first : s.to_second, what.out, now, later);
      breaks = s.all.left.has_value() && *s.all.left == 0;
    }
    const waits &w = what.by == side::first ? to_first_ : to_second_;
    if (later.has_value()) {
      RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the line") {
        w.timer.start_at(*reactor_, *later);
      }
    }
    if (breaks) {
      reset();
    } else if (got) {
      w.writers.borrow()->wake_first();
    }
    return got;
  }
  [[nodiscard]] result<std::size_t> attempt(const write &what) const noexcept {
    const instant now = time();
    result<std::size_t> put = std::size_t{0};
    {
      const auto guard = state_.borrow_mut();
      state &s = *guard;
      put = s.all.put(what.by == side::first ? s.to_second : s.to_first, what.data, now);
    }
    if (put) {
      (what.by == side::first ? to_second_ : to_first_).readers.borrow()->wake_first();
    }
    return put;
  }

  void finish(side by) const noexcept {
    const instant now = time();
    {
      const auto guard = state_.borrow_mut();
      state &s = *guard;
      direction &d = by == side::first ? s.to_second : s.to_first;
      if (!d.end_at.has_value()) {
        d.end_at = s.all.arrival(d, now, 0);
      }
    }
    wake_all();
  }
  void close(side by) const noexcept {
    finish(by);
    {
      const auto guard = state_.borrow_mut();
      direction &d = by == side::first ? guard->to_first : guard->to_second;
      d.clear();
      d.is_closed = true;
    }
    wake_all();
  }
  void reset() const noexcept {
    {
      const auto guard = state_.borrow_mut();
      guard->all.is_broken = true;
      guard->to_first.clear();
      guard->to_second.clear();
    }
    wake_all();
  }
  void break_after(std::uint64_t bytes) const noexcept {
    state_.borrow_mut()->all.left = bytes;
    if (bytes == 0) {
      reset();
    }
  }
  void stall(bool yes) const noexcept {
    state_.borrow_mut()->all.is_stalled = yes;
    wake_all();
  }
  void set_conditions(const sim_stream_conditions &c) const noexcept { state_.borrow_mut()->all.conditions = c; }
  [[nodiscard]] std::uint64_t arrived() const noexcept { return state_.borrow()->all.arrived; }

private:
  /** @brief Bytes that arrive together. */
  struct piece {
    std::size_t size{0};
    instant at{};
  };
  static constexpr std::size_t most_pieces = 64;

  struct direction {
    explicit direction(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : bytes(alloc), pieces(alloc) {}
    direction() noexcept = default;
    [[nodiscard]] result<void> reserve(std::size_t capacity) noexcept {
      RELOCO_RETURN_IF_ERROR(bytes.try_reserve(capacity));
      RELOCO_RETURN_IF_ERROR(pieces.try_reserve(most_pieces));
      is_closed = false;
      return {};
    }
    void clear() noexcept {
      bytes.clear();
      pieces.clear();
    }
    vec_deque<std::byte> bytes{};
    vec_deque<piece> pieces{};
    instant free_at{};
    instant last_at{};
    optional<instant> end_at{}; // when the reader sees that the writer has finished
    bool is_closed{true};       // the reader is gone
  };

  /** @brief What goes for both directions. */
  struct rules {
    explicit rules(std::uint64_t seed) noexcept : random(seed) {}

    /** @brief When @p size bytes that are written now arrive. */
    [[nodiscard]] instant arrival(direction &d, instant now, std::size_t size) noexcept {
      instant leaves = now;
      if (conditions.bytes_per_second != 0) {
        leaves = std::max(now, d.free_at) + reloco::detail::sending_time(size, conditions.bytes_per_second);
        d.free_at = leaves;
      }
      const std::uint64_t more = conditions.jitter.is_zero() ? 0 : uniform_below(random, conditions.jitter.as_nanos());
      d.last_at = std::max(d.last_at, leaves + conditions.delay + duration::from_nanos(more));
      return d.last_at;
    }
    [[nodiscard]] std::size_t part_of(std::size_t n) noexcept {
      return conditions.in_pieces && n != 0 ? static_cast<std::size_t>(uniform_below(random, n)) + 1 : n;
    }

    /** @brief @p later: when to look again if it is `try_again`. */
    [[nodiscard]] result<std::size_t> take(direction &d, span<std::byte> out, instant now,
                                           optional<instant> &later) noexcept {
      if (is_broken) {
        return reloco::unexpected(error::connection_reset);
      }
      if (is_stalled) {
        return reloco::unexpected(error::try_again);
      }
      std::size_t here = 0;
      for (std::size_t i = 0; i < d.pieces.size(); ++i) {
        if (d.pieces[i].at > now) {
          later = d.pieces[i].at;
          break;
        }
        here = saturating_add(here, d.pieces[i].size);
      }
      std::size_t n = std::min(here, out.size());
      if (left.has_value() && *left < n) {
        n = static_cast<std::size_t>(*left);
      }
      n = part_of(n);
      if (n != 0) {
        later = nullopt;
        for (std::size_t i = 0; i < n; ++i) {
          out[i] = d.bytes.pop_front().value_or(std::byte{0});
        }
        for (std::size_t gone = n; gone != 0;) {
          piece &p = d.pieces.front();
          const std::size_t part = std::min(gone, p.size);
          gone -= part;
          p.size -= part;
          if (p.size == 0) {
            (void)d.pieces.pop_front();
          }
        }
        arrived += n;
        if (left.has_value()) {
          *left -= n;
        }
        return n;
      }
      if (d.is_closed) {
        return std::size_t{0};
      }
      if (d.end_at.has_value() && !later.has_value()) {
        if (*d.end_at <= now) {
          return std::size_t{0};
        }
        later = d.end_at;
      }
      return reloco::unexpected(error::try_again);
    }
    [[nodiscard]] result<std::size_t> put(direction &d, span<const std::byte> data, instant now) noexcept {
      if (is_broken) {
        return reloco::unexpected(error::connection_reset);
      }
      if (d.is_closed || d.end_at.has_value()) {
        return reloco::unexpected(error::broken_pipe);
      }
      const std::size_t n = part_of(std::min(data.size(), capacity - d.bytes.size()));
      if (n == 0 || d.pieces.size() == most_pieces) {
        return reloco::unexpected(error::try_again);
      }
      for (const std::byte b : data.first(n)) {
        RELOCO_RETURN_IF_ERROR(d.bytes.try_push_back(b));
      }
      const instant at = arrival(d, now, n);
      RELOCO_RETURN_IF_ERROR(d.pieces.try_push_back(piece{n, at}));
      return n;
    }

    sim_stream_conditions conditions{};
    xoshiro256ss random;
    std::size_t capacity{0};
    optional<std::uint64_t> left{}; // bytes until it breaks
    std::uint64_t arrived{0};
    bool is_stalled{false};
    bool is_broken{false};
  };
  struct state {
    explicit state(std::uint64_t seed) noexcept : all(seed) {}
    rules all;
    direction to_first{};
    direction to_second{};
  };
  struct waits {
    ref_cell<channel_queue> readers{std::in_place};
    ref_cell<channel_queue> writers{std::in_place};
    typename Reactor::timer timer{};
  };

  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the line") {
      return reactor_->now();
    }
  }
  void wake_all() const noexcept {
    to_first_.readers.borrow()->wake_all();
    to_first_.writers.borrow()->wake_all();
    to_second_.readers.borrow()->wake_all();
    to_second_.writers.borrow()->wake_all();
  }

  value_ptr<const Reactor> reactor_;
  ref_cell<state> state_;
  waits to_first_{};
  waits to_second_{};
};

} // namespace detail

/** @brief One side of a `sim_stream_pair`: a stream (`stream.hpp`). Copies are the same side. */
template <typename Reactor> class RELOCO_POINTER sim_stream {
  using line = detail::sim_line<Reactor>;

public:
  using reactor_type = Reactor;
  using read_operation = channel_operation<Reactor, detail::sim_step<line, typename line::read>>;
  using write_operation = channel_operation<Reactor, detail::sim_step<line, typename line::write>>;
  using finish_operation = detail::post_operation<Reactor>;
  using cancel_ref = optional<const typename Reactor::cancel_signal &>;

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("line_ is that of the pair this stream borrows") {
      op.start({*line_, {side_, buf}}, std::forward<Handler>(handler), cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("line_ is that of the pair this stream borrows") {
      op.start({*line_, {side_, data}}, std::forward<Handler>(handler), cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_finish(finish_operation &op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                    cancel_ref) const noexcept {
    RELOCO_UNSAFE("line_ is that of the pair this stream borrows") { line_->finish(side_); }
    op.start(result<void>(), std::forward<Handler>(handler));
  }

  /** @brief Ends both directions, as closing a socket does: the other side reads what was written and then the end, and
   * its writes fail with `broken_pipe`. */
  void close() const noexcept {
    RELOCO_UNSAFE("line_ is that of the pair this stream borrows") { line_->close(side_); }
  }

private:
  friend class sim_stream_pair<Reactor>;
  sim_stream(const line &l RELOCO_LIFETIMEBOUND, typename line::side s) noexcept : line_(std::addressof(l)), side_(s) {}
  value_ptr<const line> line_;
  typename line::side side_;
};

/** @brief A connection in a test; see the file comment. It must outlive the operations on its streams. */
template <typename Reactor> class RELOCO_OWNER sim_stream_pair {
  static_assert(!handlers_cross_threads<Reactor>, "io: simulated connections are for reactors with one thread");

public:
  sim_stream_pair(const Reactor &r RELOCO_LIFETIMEBOUND, std::uint64_t seed) noexcept : line_(r, seed) {}
  sim_stream_pair(const sim_stream_pair &) = delete;
  sim_stream_pair &operator=(const sim_stream_pair &) = delete;
  ~sim_stream_pair() = default;

  /** @brief Makes room for @p capacity bytes on their way in each direction. Until then the streams are as if closed.
   * Again: another connection. Not while an operation runs on them. */
  [[nodiscard]] result<void> open(std::size_t capacity, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    return line_.open(capacity, alloc);
  }

  [[nodiscard]] sim_stream<Reactor> first() const noexcept RELOCO_LIFETIMEBOUND {
    return {line_, detail::sim_line<Reactor>::side::first};
  }
  [[nodiscard]] sim_stream<Reactor> second() const noexcept RELOCO_LIFETIMEBOUND {
    return {line_, detail::sim_line<Reactor>::side::second};
  }

  /** @brief For what is written from now on. */
  void set_conditions(const sim_stream_conditions &c) const noexcept { line_.set_conditions(c); }
  /** @brief The connection is gone: both sides get `connection_reset`. */
  void reset() const noexcept { line_.reset(); }
  /** @brief The same as soon as @p bytes more bytes have been read, of both sides together. */
  void break_after(std::uint64_t bytes) const noexcept { line_.break_after(bytes); }
  /** @brief Nothing arrives any more, and nobody is told. */
  void stall() const noexcept { line_.stall(true); }
  /** @brief What was held back by `stall` arrives. */
  void go_on() const noexcept { line_.stall(false); }
  /** @brief How many bytes have been read, of both sides together. */
  [[nodiscard]] std::uint64_t arrived() const noexcept { return line_.arrived(); }

private:
  detail::sim_line<Reactor> line_;
};

} // namespace reloco::io

#if RELOCO_IO_HAS_SOCKETS
namespace reloco::io {

namespace detail {

/** @brief A `network_sim`, and who waits for datagrams. */
template <typename Reactor> class RELOCO_OWNER sim_net_core {
public:
  using node = network_sim::node;
  struct RELOCO_POINTER send {
    using value_type = std::size_t;
    node from;
    span<const std::byte> data;
    reloco::net::socket_address to;
  };
  struct RELOCO_POINTER receive {
    using value_type = reloco::net::udp_socket::datagram;
    node to;
    span<std::byte> out;
  };

  sim_net_core(const Reactor &r RELOCO_LIFETIMEBOUND, std::uint64_t seed) noexcept
      : reactor_(std::addressof(r)), net(std::in_place, seed) {
    RELOCO_UNSAFE("a network does not move, and its timer dies with it, so the handler never runs on a dead one") {
      const pinned_self<sim_net_core> self(this);
      timer_.on_expiry([self]() noexcept { self->waiting_.borrow()->wake_all(); });
    }
  }
  sim_net_core(const sim_net_core &) = delete;
  sim_net_core &operator=(const sim_net_core &) = delete;
  ~sim_net_core() = default;

  [[nodiscard]] static reloco::net::socket_address address(node n) noexcept {
    return {reloco::net::ipv4_address(10, 0, 1, static_cast<std::uint8_t>(n & 0xFFU)),
            static_cast<std::uint16_t>(1024U + (n & 0xFFU))};
  }

  template <typename Do>
  [[nodiscard]] const ref_cell<channel_queue> &queue(const Do &) const noexcept RELOCO_LIFETIMEBOUND {
    return waiting_;
  }
  [[nodiscard]] result<std::size_t> attempt(const send &what) const noexcept {
    const std::size_t nodes = net.borrow()->nodes();
    for (node n = 0; n < nodes; ++n) {
      if (address(n) == what.to) {
        const instant now = time();
        RELOCO_RETURN_IF_ERROR(net.borrow_mut()->send(what.from, n, what.data, now));
        waiting_.borrow()->wake_all(); // they look when it arrives
      }
    }
    return what.data.size();
  }
  [[nodiscard]] result<reloco::net::udp_socket::datagram> attempt(const receive &what) const noexcept {
    const instant now = time();
    if (const auto got = net.borrow_mut()->receive(what.to, now, what.out)) {
      return reloco::net::udp_socket::datagram{got->size, address(got->from)};
    }
    if (const auto later = net.borrow()->due_after(now)) {
      RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the network") {
        timer_.start_at(*reactor_, *later);
      }
    }
    return reloco::unexpected(error::try_again);
  }

private:
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the network") {
      return reactor_->now();
    }
  }
  value_ptr<const Reactor> reactor_;

public:
  ref_cell<network_sim> net;

private:
  ref_cell<channel_queue> waiting_{std::in_place};
  typename Reactor::timer timer_{};
};

} // namespace detail

/** @brief The UDP socket of one node of a `sim_network`. Copies are the same socket. */
template <typename Reactor> class RELOCO_POINTER sim_socket {
  using core = detail::sim_net_core<Reactor>;

public:
  using reactor_type = Reactor;
  using send_operation = channel_operation<Reactor, detail::sim_step<core, typename core::send>>;
  using receive_operation = channel_operation<Reactor, detail::sim_step<core, typename core::receive>>;
  using cancel_ref = optional<const typename Reactor::cancel_signal &>;

  [[nodiscard]] reloco::net::socket_address local_address() const noexcept { return core::address(node_); }

  template <typename Handler>
  void start_send(send_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                  const reloco::net::socket_address &to,
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("core_ is that of the network this socket borrows") {
      op.start({*core_, {node_, data, to}}, std::forward<Handler>(handler), cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_receive(receive_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                     cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("core_ is that of the network this socket borrows") {
      op.start({*core_, {node_, buf}}, std::forward<Handler>(handler), cancel.as_ptr());
    }
  }

private:
  friend class sim_network<Reactor>;
  sim_socket(const core &c RELOCO_LIFETIMEBOUND, network_sim::node n) noexcept : core_(std::addressof(c)), node_(n) {}
  value_ptr<const core> core_;
  network_sim::node node_;
};

/** @brief A network in a test; see the file comment, and `network_sim` for what its members do. It must outlive the
 * operations on its sockets. */
template <typename Reactor> class RELOCO_OWNER sim_network {
  static_assert(!handlers_cross_threads<Reactor>, "io: a simulated network is for reactors with one thread");

public:
  using node = network_sim::node;

  sim_network(const Reactor &r RELOCO_LIFETIMEBOUND, std::uint64_t seed) noexcept : core_(r, seed) {}
  sim_network(const sim_network &) = delete;
  sim_network &operator=(const sim_network &) = delete;
  ~sim_network() = default;

  [[nodiscard]] result<void> open(std::size_t nodes, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  std::size_t on_the_way = 256, std::size_t largest = 1500) noexcept {
    return core_.net.get_mut().open(nodes, alloc, on_the_way, largest);
  }

  /** @brief The socket of node @p n. What one receives, no other does. */
  [[nodiscard]] sim_socket<Reactor> socket(node n) const noexcept RELOCO_LIFETIMEBOUND { return {core_, n}; }
  /** @brief Where to send to for node @p n. What is sent elsewhere is lost. */
  [[nodiscard]] static reloco::net::socket_address address(node n) noexcept {
    return detail::sim_net_core<Reactor>::address(n);
  }

  void set_conditions(const network_conditions &c) const noexcept { core_.net.borrow_mut()->set_conditions(c); }
  void set_conditions(node from, node to, const network_conditions &c) const noexcept {
    core_.net.borrow_mut()->set_conditions(from, to, c);
  }
  void cut(node a, node b) const noexcept { core_.net.borrow_mut()->cut(a, b); }
  void cut_one_way(node from, node to) const noexcept { core_.net.borrow_mut()->cut_one_way(from, to); }
  void isolate(node n) const noexcept { core_.net.borrow_mut()->isolate(n); }
  void heal(node a, node b) const noexcept { core_.net.borrow_mut()->heal(a, b); }
  void heal() const noexcept { core_.net.borrow_mut()->heal(); }
  [[nodiscard]] network_counts counts() const noexcept { return core_.net.borrow()->counts(); }

private:
  detail::sim_net_core<Reactor> core_;
};

/** @brief Sends @p data as one datagram: its size, whatever becomes of it. */
template <typename Reactor, typename Handler>
void async_send_to(
    typename sim_socket<Reactor>::send_operation &op, const sim_socket<Reactor> &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op), const reloco::net::socket_address &to,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  s.start_send(op, data, to, std::forward<Handler>(handler), cancel);
}
/** @brief Receives one datagram into @p buf: its size and sender. What does not fit is lost. */
template <typename Reactor, typename Handler>
void async_receive_from(
    typename sim_socket<Reactor>::receive_operation &op, const sim_socket<Reactor> &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  s.start_receive(op, buf, std::forward<Handler>(handler), cancel);
}

} // namespace reloco::io
#endif
