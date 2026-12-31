// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file quic.hpp
 * @brief QUIC on a UDP socket: `quic_endpoint` has the socket, for any number of connections as a client, as a server
 * or both, and `quic_peer` runs one `quic::connection` (`quic.hpp`) on it. For HTTP/3 see `io/http3.hpp`.
 *
 * @code
 * auto socket = io::udp_bind({net::ipv4_address::any(), 4433});
 * io::quic_endpoint udp(r, *socket);                             // some 30 KiB: rather not on the stack
 *
 * // A client.
 * quic::connection c(quic::side::client, tls, memory.rooms(), {}, seed);
 * io::quic_peer peer(udp, c, server_address);
 * while (auto e = co_await peer.next()) {
 *   if (e->kind == quic::event_kind::ready) {
 *     id = peer.open(quic::direction::both);
 *     n = peer.write(*id, text, true);                           // the rest at the event `writable`
 *   }
 * }
 *
 * // A server: each of these is a client that begins.
 * while (auto first = co_await udp.accept()) {
 *   ... make a quic::connection of side::server somewhere, and for it: io::quic_peer peer(udp, connection, *first);
 * }
 * @endcode
 *
 * In C++17 `start_next` and `start_accept` do the same with handlers.
 *
 * - Everything belongs to the thread of the reactor. The endpoint has to outlive its peers, and the socket both.
 * - Who has begun is known only after `accept`: no peer made for one means that it is ignored.
 * - The buffers of the socket that systems give at first are small for this: with much to receive, make them larger.
 * - Not here: a connection stays with the address it began with, and unknown versions get no answer.
 */

#include "../array.hpp"
#include "../cell.hpp"
#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../net/socket.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../pin_list.hpp"
#include "../quic.hpp"
#include "../span.hpp"
#include "detail/http_channel.hpp"
#include "sockets.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief The first datagram of a client that begins a connection. Good until the next `accept`. */
struct RELOCO_POINTER quic_incoming {
  span<std::byte> datagram{};
  reloco::net::socket_address from{reloco::net::ipv4_address::any(), 0};
};

template <typename Reactor> class quic_endpoint;

namespace detail {

/** @brief What an endpoint knows of a connection. Stays where it is, and leaves the endpoint when it goes. */
class quic_member {
public:
  quic_member(const quic_member &) = delete;
  quic_member &operator=(const quic_member &) = delete;

protected:
  quic_member() noexcept = default;
  ~quic_member() = default; // nobody destroys one by this type

private:
  template <typename Reactor> friend class io::quic_endpoint;

  [[nodiscard]] virtual bool owns(const quic::connection_id &to) const noexcept = 0;
  virtual void take(span<std::byte> datagram) noexcept = 0;
  /** @brief The socket is free again. */
  virtual void socket_free() noexcept = 0;
  /** @brief The socket is of no use any more. */
  virtual void fail(error why) noexcept = 0;

  pin_list_hook by_id_{};
  pin_list_hook by_first_id_{};
  pin_list_hook waits_{}; // to send
};

} // namespace detail

/** @brief A UDP socket for QUIC. Its functions are for all who share it, on the thread of the reactor. Stays where it
 * is made. */
template <typename Reactor> class RELOCO_POINTER quic_endpoint {
public:
  using reactor_type = Reactor;
  using accept_handler = inplace_function<void(result<quic_incoming>), RELOCO_IO_HANDLER_CAPACITY>;
  static_assert(!handlers_cross_threads<Reactor>, "io: a quic_endpoint belongs to the thread of its reactor");

  /** @brief On a socket that does not block, as that of `udp_bind`. */
  quic_endpoint(const Reactor &r RELOCO_LIFETIMEBOUND,
                const reloco::net::udp_socket &socket RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(r), socket_(socket), stop_(r), out_(std::in_place, r), in_(std::in_place, r), ready_(r) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<quic_endpoint> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
    }
    (void)ready_.post();
  }
  quic_endpoint(const quic_endpoint &) = delete;
  quic_endpoint &operator=(const quic_endpoint &) = delete;
  ~quic_endpoint() = default;

  /**
   * @brief Waits for a client that begins a connection. Give what comes to a `quic_peer` or an `http3_connection`; what
   * nobody takes until the next call is forgotten. Before the first call the endpoint is one for clients only. An error
   * is one of the socket, and stays.
   */
  template <typename Handler> void start_accept(Handler &&handler) const noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<quic_incoming>>,
                  "io: the handler must be callable noexcept with result<quic_incoming>");
    auto in = in_.borrow_mut();
    RELOCO_ASSERT(!in->accept, "io: operation started while the previous one is still running");
    in->accept = std::forward<Handler>(handler);
    in->accepts = true;
    in->lent_over = true;
    (void)ready_.post(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto accept() const noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<quic_incoming>(
        *this, [](const quic_endpoint &e, auto handler) noexcept { e.start_accept(handler); });
  }
#endif
  /** @brief Forgets the handler; for a coroutine that is destroyed while it waits. */
  void abandon() const noexcept { in_.borrow_mut()->accept = accept_handler{}; }

  [[nodiscard]] const Reactor &reactor() const noexcept RELOCO_LIFETIMEBOUND { return reactor_; }

  // ---- For the connections ----

  /** @brief Datagrams for @p m go to it from now on, and what came already. @p first is what a client called it. */
  void join(const detail::quic_member &m, const quic::connection_id &id,
            optional<const quic::connection_id &> first) const noexcept {
    by_id_[bucket(id)].push_back(m);
    if (first) {
      by_first_id_[bucket(*first)].push_back(m);
    }
    if (failure_.get().has_value()) {
      failure_told_.set(false);
    }
    (void)ready_.post();
  }
  static void leave(const detail::quic_member &m) noexcept {
    m.by_id_.unlink();
    m.by_first_id_.unlink();
    m.waits_.unlink();
  }
  /** @brief Has `socket_free` called once the socket is free. */
  void wait(const detail::quic_member &m) const noexcept { waiting_.push_back(m); }
  /** @brief Sends all that `fill(room)` makes, which gives the size of a datagram, or 0 at the end. False if the socket
   * takes no more now. */
  template <typename Fill> [[nodiscard]] bool send(const reloco::net::socket_address &to, Fill fill) const noexcept {
    auto out = out_.borrow_mut();
    for (;;) {
      if (out->busy) {
        return false;
      }
      const std::size_t n = fill(out->room.as_span());
      if (n == 0) {
        return true;
      }
      const auto sent = socket_.send_to(out->room.as_span().first(n), to);
      if (!sent && sent.error() == error::try_again) { // any other counts as lost on the way
        out->busy = true;
        send_later(*out, n, to);
      }
    }
  }

private:
  static constexpr std::size_t datagram_room = 1500;
  static constexpr std::size_t at_once = 8;
  static constexpr std::size_t most_waiting = at_once; // so that none of them is lost if `accept` is quick
  static constexpr std::size_t buckets = 32;

  /** @brief The first datagram of somebody unknown, or one that came right after it. */
  struct newcomer {
    array<std::byte, datagram_room> room{};
    std::size_t size{0}; // 0: free
    std::uint64_t order{0};
    quic::connection_id to{};
    reloco::net::socket_address from{reloco::net::ipv4_address::any(), 0};
  };
  struct sender {
    explicit sender(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : operation(r) {}
    array<std::byte, datagram_room> room{};
    bool busy{false};
    send_to_operation<Reactor> operation;
  };
  struct receiver {
    explicit receiver(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : operation(r) {}
    array<array<std::byte, datagram_room>, at_once> rooms{};
    array<reloco::net::incoming_datagram, at_once> datagrams{};
    array<newcomer, most_waiting> newcomers{};
    std::uint64_t next_order{0};
    optional<std::size_t> lent{};
    bool lent_over{false};
    bool accepts{false};
    unsigned errors{0}; // one after the other
    accept_handler accept{};
    receive_many_operation<Reactor> operation;
  };

  [[nodiscard]] static std::size_t bucket(const quic::connection_id &id) noexcept {
    return id.size() == 0 ? 0U : std::to_integer<std::size_t>(id.bytes()[0]) % buckets;
  }
  [[nodiscard]] optional<detail::quic_member &>
  find(const quic::connection_id &to) const noexcept RELOCO_LIFETIMEBOUND {
    const auto &own = by_id_[bucket(to)];
    for (optional<detail::quic_member &> m = own.front(); m; m = own.next(*m)) {
      if (m->owns(to)) {
        return m;
      }
    }
    const auto &first = by_first_id_[bucket(to)];
    for (optional<detail::quic_member &> m = first.front(); m; m = first.next(*m)) {
      if (m->owns(to)) {
        return m;
      }
    }
    return nullopt;
  }

  RELOCO_NOINLINE void send_later(sender &out, std::size_t n, const reloco::net::socket_address &to) const noexcept {
    RELOCO_UNSAFE("as in the constructor; the room is left alone while `busy`") {
      const detail::pinned_self<const quic_endpoint> self(this);
      async_send_to(
          out.operation, socket_, reloco::unsafe_unbound(&out)->room.as_span().first(n), to,
          [self](const result<std::size_t> &) noexcept { self->sent(); }, stop_);
    }
  }
  void sent() const noexcept {
    out_.borrow_mut()->busy = false;
    for (optional<detail::quic_member &> m = waiting_.front(); m && !out_.borrow()->busy; m = waiting_.front()) {
      m->waits_.unlink();
      m->socket_free(); // which may put it back, at the end
    }
  }

  RELOCO_NOINLINE void receive() const noexcept {
    auto in = in_.borrow_mut();
    if (in->operation.busy() || failure_.get().has_value()) {
      return;
    }
    RELOCO_UNSAFE("as in the constructor; the rooms are left alone until `received`") {
      receiver &all = *reloco::unsafe_unbound(&*in);
      for (std::size_t i = 0; i < at_once; ++i) {
        all.datagrams[i].buffer = all.rooms[i].as_span();
        all.datagrams[i].size = 0;
      }
      const detail::pinned_self<const quic_endpoint> self(this);
      async_receive_many(
          all.operation, socket_, all.datagrams.as_span(),
          [self](const result<std::size_t> &n) noexcept { self->received(n); }, stop_);
    }
  }
  void received(const result<std::size_t> &n) const noexcept {
    {
      auto in = in_.borrow_mut();
      if (n) {
        in->errors = 0;
        for (std::size_t i = 0; i < *n; ++i) {
          const std::size_t size = in->datagrams[i].size;
          const reloco::net::socket_address from = in->datagrams[i].sender;
          route(*in, i, size, from);
        }
      } else if (++in->errors == 100) { // a few are about what was sent, to somebody who is not there
        failure_.set(n.error());
      }
    }
    receive();
    (void)ready_.post();
  }
  void route(receiver &in, std::size_t which, std::size_t size,
             const reloco::net::socket_address &from) const noexcept {
    const span<std::byte> datagram = in.rooms[which].as_span().first(size);
    const auto head = quic::packet_head::parse(datagram, id_size);
    if (!head) {
      return;
    }
    const quic::connection_id to = head->to;
    const bool begins = head->kind == quic::packet_kind::initial && head->version == quic::version_1 &&
                        size >= least_first && to.size() >= 8;
    if (const auto m = find(to)) {
      m->take(datagram);
      return;
    }
    if (!begins || !in.accepts) {
      return;
    }
    std::size_t same = 0;
    optional<std::size_t> free;
    for (std::size_t i = 0; i < most_waiting; ++i) {
      if (in.newcomers[i].size == 0) {
        free = i;
      } else if (in.newcomers[i].to == to) {
        ++same;
      }
    }
    if (!free || same == 2) { // it says so again
      return;
    }
    newcomer &one = in.newcomers[*free];
    one.room.as_span().first(size).copy_from(datagram);
    one.size = size;
    one.order = in.next_order++;
    one.to = to;
    one.from = from;
  }

  void go_on() const noexcept {
    receive();
    if (const optional<error> failure = failure_.get(); failure.has_value()) {
      tell(*failure);
      return;
    }
    accept_handler handler;
    quic_incoming what;
    {
      auto in = in_.borrow_mut();
      if (in->lent && in->lent_over) {
        const quic::connection_id gone = in->newcomers[*in->lent].to;
        in->newcomers[*in->lent].size = 0;
        in->lent = nullopt;
        for (newcomer &one : in->newcomers) {
          if (one.size != 0 && one.to == gone && !find(gone)) {
            one.size = 0;
          }
        }
      }
      in->lent_over = false;
      const optional<std::size_t> oldest = settle(*in);
      if (!oldest || !in->accept || in->lent) {
        return;
      }
      in->lent = oldest;
      handler = std::exchange(in->accept, accept_handler{});
      RELOCO_UNSAFE("this one is lent until the next start_accept, and nothing writes to it before") {
        newcomer &one = reloco::unsafe_unbound(&*in)->newcomers[*oldest];
        what.datagram = one.room.as_span().first(one.size);
        what.from = one.from;
      }
    }
    handler(what); // nothing of *this after this line
  }
  /** @brief Those who have a connection by now get what is theirs; the oldest one of the others. */
  [[nodiscard]] optional<std::size_t> settle(receiver &in) const noexcept {
    optional<std::size_t> oldest;
    for (;;) {
      oldest = nullopt;
      for (std::size_t i = 0; i < most_waiting; ++i) {
        if (in.newcomers[i].size != 0 && !(in.lent && *in.lent == i) &&
            (!oldest || in.newcomers[i].order < in.newcomers[*oldest].order)) {
          oldest = i;
        }
      }
      const auto m = oldest ? find(in.newcomers[*oldest].to) : nullopt;
      if (!m) {
        return oldest;
      }
      newcomer &one = in.newcomers[*oldest];
      m->take(one.room.as_span().first(one.size));
      one.size = 0;
    }
  }
  RELOCO_NOINLINE void tell(error why) const noexcept {
    if (!failure_told_.get()) {
      failure_told_.set(true);
      for (const auto &some : by_id_) {
        for (optional<detail::quic_member &> m = some.front(); m; m = some.next(*m)) {
          m->fail(why);
        }
      }
    }
    accept_handler handler = std::exchange(in_.borrow_mut()->accept, accept_handler{});
    if (handler) {
      handler(reloco::unexpected(why)); // nothing of *this after this line
    }
  }

  static constexpr std::size_t id_size = 8;        // that of every quic::connection
  static constexpr std::size_t least_first = 1200; // RFC 9000, 14.1

  const Reactor &reactor_;
  const reloco::net::udp_socket &socket_;
  array<pin_list<detail::quic_member, &detail::quic_member::by_id_>, buckets> by_id_{};
  array<pin_list<detail::quic_member, &detail::quic_member::by_first_id_>, buckets> by_first_id_{};
  pin_list<detail::quic_member, &detail::quic_member::waits_> waiting_{};
  cell<optional<error>> failure_{};
  cell<bool> failure_told_{false};
  typename Reactor::cancel_signal stop_; // destroyed after what waits for it
  ref_cell<sender> out_;
  ref_cell<receiver> in_;
  typename Reactor::completion ready_;
};

template <typename Reactor> quic_endpoint(const Reactor &, const reloco::net::udp_socket &) -> quic_endpoint<Reactor>;

namespace detail {

/** @brief The part of a connection's driver that is the same for all protocols above QUIC. @p Protocol has the type
 * `source`, `quic(source &)`, which gives the `quic::connection`, and the reason `leaves` of who just goes. */
template <typename Reactor, typename Protocol> class RELOCO_POINTER quic_driver : protected quic_member {
public:
  using reactor_type = Reactor;
  using source = typename Protocol::source;

  quic_driver(const quic_driver &) = delete;
  quic_driver &operator=(const quic_driver &) = delete;

  [[nodiscard]] const Reactor &reactor() const noexcept RELOCO_LIFETIMEBOUND { return endpoint_.reactor(); }

protected:
  /** @brief A client's. */
  quic_driver(const quic_endpoint<Reactor> &endpoint RELOCO_LIFETIMEBOUND, source &s RELOCO_LIFETIMEBOUND,
              const reloco::net::socket_address &to) noexcept
      : endpoint_(endpoint), source_(s), to_(to), ready_(endpoint.reactor()) {
    if (const auto ok = quic().start(reactor().now()); !ok) {
      failure_ = ok.error();
    }
    begin(nullopt);
  }
  /** @brief A server's. */
  quic_driver(const quic_endpoint<Reactor> &endpoint RELOCO_LIFETIMEBOUND, source &s RELOCO_LIFETIMEBOUND,
              const quic_incoming &first) noexcept
      : endpoint_(endpoint), source_(s), to_(first.from), ready_(endpoint.reactor()) {
    if (const auto ok = quic().handle(first.datagram, reactor().now()); !ok) {
      failure_ = ok.error();
    }
    const quic::connection_id called = quic().first_id();
    begin(called);
  }
  /** @brief Tells the other side, if that can be done at once. */
  ~quic_driver() {
    if (!failure_ && !quic().finished()) {
      quic().close(Protocol::leaves, reactor().now());
      pump();
    }
    quic_endpoint<Reactor>::leave(*this);
  }

  [[nodiscard]] source &protocol() noexcept RELOCO_LIFETIMEBOUND { return source_; }
  /** @brief Why nothing happens any more, if it is not the connection that says so. */
  [[nodiscard]] optional<error> failure() const noexcept { return failure_; }
  /** @brief Has `look` called from the reactor, after what there is was sent. */
  void wake() noexcept { (void)ready_.post(); }
  /** @brief Sends what there is. */
  RELOCO_NOINLINE void pump() noexcept {
    if (failure_) {
      return;
    }
    const quic_endpoint<Reactor> &endpoint = endpoint_;
    const reloco::net::socket_address to = to_;
    if (!endpoint.send(to, [this](span<std::byte> room) noexcept { return quic().poll(room, reactor().now()); })) {
      endpoint_.wait(*this); // socket_free() goes on
      return;
    }
    if (const auto at = quic().wake_at()) {
      const instant soon = reactor().now() + duration::from_millis(1);
      timer_.start_at(reactor(), *at < soon ? soon : *at);
    } else {
      (void)timer_.cancel();
    }
  }

private:
  /** @brief Tells the program what happened, which may destroy this. */
  virtual void look() noexcept = 0;

  [[nodiscard]] auto &quic() noexcept RELOCO_LIFETIMEBOUND { return Protocol::quic(source_); }
  void begin(optional<const quic::connection_id &> called) noexcept {
    id_ = quic().id();
    if (called) {
      first_id_ = *called;
    }
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const pinned_self<quic_driver> self(this);
      ready_.on_run([self]() noexcept {
        self->pump();
        self->look();
      });
      timer_.on_expiry([self]() noexcept {
        self->pump();
        self->look();
      });
    }
    if (!failure_) {
      endpoint_.join(*this, id_, called);
    }
    wake();
  }

  [[nodiscard]] bool owns(const quic::connection_id &to) const noexcept final {
    return to == id_ || (first_id_ && to == *first_id_);
  }
  void take(span<std::byte> datagram) noexcept final {
    (void)quic().handle(datagram, reactor().now()); // only the first one may be wrong
    wake();
  }
  void socket_free() noexcept final { pump(); }
  void fail(error why) noexcept final {
    failure_ = why;
    (void)timer_.cancel();
    wake();
  }

  const quic_endpoint<Reactor> &endpoint_;
  source &source_;
  reloco::net::socket_address to_;
  quic::connection_id id_{};
  optional<quic::connection_id> first_id_{};
  optional<error> failure_{};
  typename Reactor::completion ready_;
  typename Reactor::timer timer_{};
};

/** @brief QUIC without a protocol above. */
template <typename Connection> struct plain_quic {
  using source = Connection;
  static constexpr std::uint64_t leaves = 0;
  [[nodiscard]] static Connection &quic(Connection &c RELOCO_LIFETIMEBOUND) noexcept { return c; }
};

} // namespace detail

/** @brief Runs a `quic::connection` that has not begun. Stays where it is made, and may be destroyed at any time, also
 * by its handler; then the other side is told that this one goes, for reason 0. */
template <typename Connection, typename Reactor>
class RELOCO_POINTER quic_peer final : private detail::quic_driver<Reactor, detail::plain_quic<Connection>> {
  using driver = detail::quic_driver<Reactor, detail::plain_quic<Connection>>;

public:
  using reactor_type = Reactor;
  using handler_type = inplace_function<void(result<quic::event>), RELOCO_IO_HANDLER_CAPACITY>;

  /** @brief A client's connection to @p server, which begins at once. */
  quic_peer(const quic_endpoint<Reactor> &endpoint RELOCO_LIFETIMEBOUND, Connection &connection RELOCO_LIFETIMEBOUND,
            const reloco::net::socket_address &server) noexcept
      : driver(endpoint, connection, server) {}
  /** @brief A server's connection with the client that `accept` gave. */
  quic_peer(const quic_endpoint<Reactor> &endpoint RELOCO_LIFETIMEBOUND, Connection &connection RELOCO_LIFETIMEBOUND,
            const quic_incoming &first) noexcept
      : driver(endpoint, connection, first) {}
  quic_peer(const quic_peer &) = delete;
  quic_peer &operator=(const quic_peer &) = delete;
  ~quic_peer() = default;

  using driver::reactor;

  /** @brief Waits for what happens next. After the event `closed` there is only the error `connection_reset`. Another
   * one is of the socket, or `bad_message` if a server got no good beginning. */
  template <typename Handler> void start_next(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<quic::event>>,
                  "io: the handler must be callable noexcept with result<quic::event>");
    RELOCO_ASSERT(!handler_, "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    this->wake(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the result. */
  [[nodiscard]] auto next() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<quic::event>(*this, [](quic_peer &p, auto handler) noexcept { p.start_next(handler); });
  }
#endif

  // Those of quic::connection. What there is to send goes out once the reactor runs again.

  [[nodiscard]] result<quic::stream_id> open(quic::direction d) noexcept { return this->protocol().open(d); }
  [[nodiscard]] result<std::size_t> write(quic::stream_id id, span<const std::byte> data, bool end) noexcept {
    const auto n = this->protocol().write(id, data, end);
    this->wake();
    return n;
  }
  [[nodiscard]] std::size_t room(quic::stream_id id, std::size_t wanted = 0) noexcept {
    return this->protocol().room(id, wanted);
  }
  /** @brief Good until `consume` for this stream. */
  [[nodiscard]] quic::received_part read(quic::stream_id id) noexcept RELOCO_LIFETIMEBOUND {
    return this->protocol().read(id);
  }
  void consume(quic::stream_id id, std::size_t n) noexcept {
    this->protocol().consume(id, n);
    this->wake();
  }
  void reset(quic::stream_id id, std::uint64_t code) noexcept {
    this->protocol().reset(id, code);
    this->wake();
  }
  void stop(quic::stream_id id, std::uint64_t code) noexcept {
    this->protocol().stop(id, code);
    this->wake();
  }
  void prioritize(quic::stream_id id, std::uint8_t urgency, bool shares) noexcept {
    this->protocol().prioritize(id, urgency, shares);
  }
  /** @brief Ends the connection. The event `closed` comes at once; whoever then destroys this is surely heard only if
   * nothing is lost. */
  void close(std::uint64_t code) noexcept {
    this->protocol().close(code, reactor().now());
    this->wake();
  }

  /** @brief Ends it, and forgets the handler; for a coroutine that is destroyed while it waits. */
  void abandon() noexcept {
    handler_ = handler_type{};
    close(0);
  }

private:
  void look() noexcept final {
    if (!handler_) {
      return;
    }
    result<quic::event> e = reloco::unexpected(this->failure().value_or(error{error::connection_reset}));
    if (!this->failure() && !closed_) {
      e = this->protocol().next();
      if (e->kind == quic::event_kind::none) {
        this->pump(); // an event may have made room for a stream
        return;
      }
      closed_ = e->kind == quic::event_kind::closed;
    }
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(e); // nothing of *this after this line
  }

  handler_type handler_{};
  bool closed_{false};
};

template <typename Reactor, typename Connection>
quic_peer(const quic_endpoint<Reactor> &, Connection &, const reloco::net::socket_address &)
    -> quic_peer<Connection, Reactor>;
template <typename Reactor, typename Connection>
quic_peer(const quic_endpoint<Reactor> &, Connection &, const quic_incoming &) -> quic_peer<Connection, Reactor>;

} // namespace reloco::io
