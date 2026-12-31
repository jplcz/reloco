// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dtls.hpp
 * @brief Encrypted datagrams: `dtls_socket`, DTLS 1.2 (RFC 6347) over a UDP socket, with one or many others. The
 * library that does it is your choice, by its header:
 *
 * | Header              | Library                            |
 * |---------------------|------------------------------------|
 * | `dtls_openssl.hpp`  | OpenSSL 1.1.1 or later             |
 * | `dtls_mbedtls.hpp`  | Mbed TLS 3.6 or later              |
 *
 * reloco includes none by itself; link the library yourself.
 *
 * @code
 * // a device that knows a key; with certificates: client(ca_pem) and client_session("example.org")
 * auto tls = io::openssl_dtls::client_with_key("device-7", key);
 * io::dtls_socket<io::reactor, io::openssl_dtls> s(r, udp);
 * auto opened = s.open();
 * auto connected = s.connect(server, *tls->client_session());
 * io::coap_exchange<io::reactor, decltype(s)> get(r);                    // coap.hpp, as over UDP
 * get.start(s, server, request, buffer, handler);
 *
 * // a server
 * auto tls = io::openssl_dtls::server_with_keys();
 * auto known = tls->add_key("device-7", key);
 * s.serve(*tls);
 * io::coap_server<io::reactor, 4, 1152, decltype(s)> server(r);
 * server.start(s, on_request, handler, stop);
 * @endcode
 *
 * `async_send_to`, `async_receive_from` and `async_handshake` are as for a UDP socket and a `tls_stream`.
 *
 * - **Nothing happens unless an operation waits**, for any of the others: as long as nobody receives or sends, nothing
 * is read, answered or sent again.
 * - Datagrams get lost, as with UDP, or change places; none comes twice, or changed.
 * - A send waits until the handshake is done, and then until there is room. It gives the error if the handshake failed:
 *   `security_violation` if the certificate is not to be trusted, `timed_out`, `protocol_error` for the rest;
 * `failure()` has the library's words for the last one. `not_connected` for somebody unknown.
 * - A server first makes sure that a client gets what is sent to its address, so it cannot be used to flood others. One
 *   that begins anew from the same address, as after a reset, replaces the old connection once it has shown who it is.
 * - When there is no room for another peer, a server drops one that has said nothing for `dtls_options::idle`.
 *
 * Another library takes two classes of your own: `Tls` with `session_type` and `server_session()`, and the session:
 *
 * @code
 * class session {                                             // nothrow movable until attach()
 *   static constexpr bool thread_safe;                        // sessions may be used on several threads, each on one
 *   void attach(io::dtls_wire &wire) noexcept;                // once, before the rest; both stay where they are
 *   result<void> handshake() noexcept;                        // these three: `try_again` if there is nothing to take
 *   result<std::size_t> read(span<std::byte> out) noexcept;   //   from the wire, or no room. read: 0 is the goodbye
 *   result<void> write(span<const std::byte> data) noexcept;  // one datagram
 *   void close() noexcept;                                    // says goodbye
 *   optional<instant> due(instant now) const noexcept;        // when to call handshake() even if nothing came
 *   string_view identity() const noexcept;                    // whose key it was, on a server
 *   string_view failure() const noexcept;                     // why something failed, for a log
 * };
 * @endcode
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../mem.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../secure_wipe.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "async_channel.hpp"
#include "sockets.hpp"
#include "tls.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

struct dtls_options {
  std::size_t peers{8};                        ///< The most connections.
  std::size_t datagram{1280};                  ///< The largest one that is sent, encrypted; at least 512.
  std::size_t queue{8};                        ///< How many wait to be sent, and how many to be received.
  duration handshake{duration::from_secs(60)}; ///< The time limit for one.
  duration idle{duration::from_secs(300)};     ///< After this without a word, a server's peer may be replaced.
};

namespace detail {

template <typename Reactor, typename Tls> class dtls_core;

/** @brief Datagrams that wait, each with an address. */
class RELOCO_OWNER dtls_queue {
public:
  /** @brief Forgets what there was. After an error it is always full. */
  [[nodiscard]] RELOCO_NOINLINE result<void> open(std::size_t count, std::size_t size,
                                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    heads_.clear();
    first_ = 0;
    count_ = 0;
    size_ = size;
    const auto bytes = checked_mul<std::size_t>(count, size);
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    RELOCO_RETURN_IF_ERROR(allocate(bytes_, *bytes, alloc));
    return allocate(heads_, count, alloc);
  }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] bool full() const noexcept { return count_ == heads_.size(); }
  /** @brief The room for the next one. Not if `full()`. */
  [[nodiscard]] span<std::byte> room() noexcept RELOCO_LIFETIMEBOUND { return slot((first_ + count_) % heads_.size()); }
  /** @brief The next one is in `room()`. */
  void push(const reloco::net::socket_address &address, std::size_t size) noexcept {
    heads_[(first_ + count_) % heads_.size()] = {address, size};
    ++count_;
  }
  // Of the first one. Not if `empty()`.
  [[nodiscard]] span<const std::byte> front() noexcept RELOCO_LIFETIMEBOUND {
    return slot(first_).first(heads_[first_].size);
  }
  [[nodiscard]] const reloco::net::socket_address &address() const noexcept RELOCO_LIFETIMEBOUND {
    return heads_[first_].address;
  }
  void pop() noexcept {
    first_ = (first_ + 1U) % heads_.size();
    --count_;
  }

private:
  struct head {
    reloco::net::socket_address address{reloco::net::ipv4_address::any(), 0};
    std::size_t size{0};
  };
  template <typename T>
  [[nodiscard]] static RELOCO_NOINLINE result<void>
  allocate(vector<T> &to, std::size_t count, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(to)) noexcept {
    auto made = vector<T>::try_allocate_sized(alloc, count);
    if (!made) {
      return reloco::unexpected(made.error());
    }
    to = std::move(*made);
    return {};
  }
  [[nodiscard]] span<std::byte> slot(std::size_t i) noexcept RELOCO_LIFETIMEBOUND {
    return span<std::byte>(bytes_).nth_chunk(i, size_);
  }
  vector<std::byte> bytes_{};
  vector<head> heads_{};
  std::size_t size_{0};
  std::size_t first_{0};
  std::size_t count_{0};
};

} // namespace detail

/** @brief The encrypted datagrams of one connection, for its session. */
class RELOCO_OWNER dtls_wire {
public:
  using id_type = array<std::byte, 18>;

  dtls_wire(const reloco::net::socket_address &peer, std::size_t limit,
            detail::dtls_queue &out RELOCO_LIFETIMEBOUND) noexcept
      : peer_(peer), limit_(limit), out_(std::addressof(out)) {}
  dtls_wire(const dtls_wire &) = delete;
  dtls_wire &operator=(const dtls_wire &) = delete;
  ~dtls_wire() = default;

  /** @brief Takes the datagram that has come; 0 if there is none now. What does not fit in @p out is lost. */
  [[nodiscard]] std::size_t take(span<std::byte> out) noexcept {
    const std::size_t n = std::min(in_.size(), out.size());
    out.first(n).copy_from(in_.first(n));
    in_ = {};
    return n;
  }
  /** @brief Sends one datagram. False if there is no room now: the session is called again when there is. */
  [[nodiscard]] bool put(span<const std::byte> data) noexcept {
    RELOCO_UNSAFE("the queue is that of the socket, which outlives its connections, and is used under its lock") {
      blocked_ = out_->full();
      if (!blocked_ && data.size() <= limit_) { // a longer one gets lost, as on the way
        out_->room().first(data.size()).copy_from(data);
        out_->push(peer_, data.size());
      }
    }
    return !blocked_;
  }
  /** @brief The most bytes of one. */
  [[nodiscard]] std::size_t limit() const noexcept { return limit_; }
  /** @brief The time of the reactor, at which the session is called. */
  [[nodiscard]] instant now() const noexcept { return now_; }
  /** @brief A number for the other side's address, to make its cookie from. */
  [[nodiscard]] id_type id() const noexcept {
    id_type out{};
    if (const auto v4 = peer_.ipv4()) {
      const auto octets = v4->octets();
      out.as_span().first(octets.size()).copy_from(span<const std::uint8_t>(octets).as_bytes());
    } else if (const auto v6 = peer_.ipv6()) {
      const auto octets = v6->octets();
      out.as_span().first(octets.size()).copy_from(span<const std::uint8_t>(octets).as_bytes());
    }
    out[16] = static_cast<std::byte>(peer_.port() >> 8U);
    out[17] = static_cast<std::byte>(peer_.port() & 0xFFU);
    return out;
  }
  /** @brief The other side has shown its cookie, so it gets what is sent to its address. */
  void confirm() noexcept { confirmed_ = true; }
  /** @brief Keeps the name of the key that the other side has, for sessions whose library does not. */
  void name(string_view identity) noexcept { name_ = tls_text(identity); }
  [[nodiscard]] string_view name() const noexcept RELOCO_LIFETIMEBOUND { return name_.view(); }

private:
  template <typename, typename> friend class detail::dtls_core;
  reloco::net::socket_address peer_;
  std::size_t limit_;
  value_ptr<detail::dtls_queue> out_;
  span<const std::byte> in_{};
  instant now_{};
  bool blocked_{false}; // the last one had no room
  bool confirmed_{false};
  tls_text name_{};
};

namespace detail {

/** @brief If @p d has the ClientHello of a new connection: its random part, which is the same each time it is sent,
 * also with the cookie. */
[[nodiscard]] inline optional<array<std::byte, 32>> hello_of(span<const std::byte> d) noexcept {
  // A record of a handshake (22), not encrypted (epoch 0), with the beginning (offset 0) of a ClientHello (1).
  if (d.size() < 59 || d[0] != std::byte{22} || d[1] != std::byte{0xFE} || d[3] != std::byte{0} ||
      d[4] != std::byte{0} || d[13] != std::byte{1} || d[19] != std::byte{0} || d[20] != std::byte{0} ||
      d[21] != std::byte{0}) {
    return nullopt;
  }
  array<std::byte, 32> out{};
  out.as_span().copy_from(d.subspan(27, 32));
  return out;
}

/** @brief Whether @p d can be the first answer to a new connection: the first message of a handshake, or an alert. What
 * else comes before that was for an earlier connection from the same address, and libraries may keep it for later. */
[[nodiscard]] inline bool can_be_first_answer(span<const std::byte> d) noexcept {
  if (d.size() < 13 || d[3] != std::byte{0} || d[4] != std::byte{0}) { // encrypted (not epoch 0)
    return false;
  }
  return d[0] == std::byte{21} ||
         (d[0] == std::byte{22} && d.size() >= 25 && d[17] == std::byte{0} && d[18] == std::byte{0});
}

/** @brief The keys that a server or client knows, by the names of who has them. */
class RELOCO_OWNER dtls_keys {
public:
  explicit dtls_keys(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : keys_(alloc) {}
  dtls_keys(const dtls_keys &) = delete;
  dtls_keys &operator=(const dtls_keys &) = delete;
  ~dtls_keys() = default;

  [[nodiscard]] RELOCO_NOINLINE result<void> add(string_view identity, span<const std::byte> key) noexcept {
    if (identity.empty() || identity.size() > 120 || identity.contains('\0') || key.empty() || key.size() > 64 ||
        find(identity)) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto name = string::try_allocate(keys_.get_allocator(), identity);
    if (!name) {
      return reloco::unexpected(name.error());
    }
    RELOCO_RETURN_IF_ERROR(keys_.try_emplace_back(std::move(*name)));
    entry &e = keys_[keys_.size() - 1];
    e.key.as_span().first(key.size()).copy_from(key);
    e.size = key.size();
    return {};
  }
  [[nodiscard]] optional<span<const std::byte>> find(string_view identity) const noexcept RELOCO_LIFETIMEBOUND {
    for (const entry &e : keys_) {
      if (e.identity.view() == identity) {
        return e.key.as_span().first(e.size);
      }
    }
    return nullopt;
  }
  [[nodiscard]] bool empty() const noexcept { return keys_.empty(); }
  /** @brief The name of the first one. Not if `empty()`. */
  [[nodiscard]] const string &first() const noexcept RELOCO_LIFETIMEBOUND { return keys_[0].identity; }

private:
  struct entry {
    explicit entry(string name) noexcept : identity(std::move(name)) {}
    entry(entry &&other) noexcept : identity(std::move(other.identity)), key(other.key), size(other.size) {}
    entry &operator=(entry &&) = delete;
    entry(const entry &) = delete;
    entry &operator=(const entry &) = delete;
    ~entry() { secure_wipe(key.as_span()); }
    string identity;
    array<std::byte, 64> key{};
    std::size_t size{0};
  };
  vector<entry> keys_;
};

/**
 * @brief What a `dtls_socket` points to. Everything is used under lock_, except the operations on the UDP socket and
 * the timer, which are on the strand. An operation that cannot go on joins a queue; while one waits, pump() keeps
 * reading and the timer running.
 */
template <typename Reactor, typename Tls> class RELOCO_OWNER dtls_core {
public:
  using session_type = typename Tls::session_type;
  using datagram = reloco::net::udp_socket::datagram;
  static_assert(session_type::thread_safe || !handlers_cross_threads<Reactor>,
                "io: this TLS library was built without thread support, which a multi-threaded reactor needs");

  dtls_core(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &socket RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), socket_(std::addressof(socket)), stop_read_(r), strand_(r), pump_(r, strand_),
        read_(r, strand_), write_(r, strand_) {
    RELOCO_UNSAFE("a core does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const pinned_self<const dtls_core> self(this);
      pump_.on_run([self]() noexcept { self->pump(); });
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->tick(); });
    }
  }
  dtls_core(const dtls_core &) = delete;
  dtls_core &operator=(const dtls_core &) = delete;
  ~dtls_core() = default;

  [[nodiscard]] result<void> open(const dtls_options &options,
                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    if (options.peers == 0 || options.queue == 0 || options.datagram < 512 || options.datagram > 65000) {
      return reloco::unexpected(error::invalid_argument);
    }
    const guard g(lock_);
    if (!peers_.empty() || reading_ || writing_) {
      return reloco::unexpected(error::invalid_state);
    }
    options_ = options;
    received_.clear();                                                         // until all is there
    const std::size_t largest = std::max(options.datagram, std::size_t{1500}); // the other side may send more
    auto bytes = vector<std::byte>::try_allocate_sized(alloc, largest);
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    RELOCO_RETURN_IF_ERROR(in_.open(options.queue, largest, alloc));
    RELOCO_RETURN_IF_ERROR(out_.open(options.queue, options.datagram, alloc));
    vector<unique_ptr<peer>> peers(alloc);
    RELOCO_RETURN_IF_ERROR(peers.try_reserve(options.peers));
    peers_ = std::move(peers);
    received_ = std::move(*bytes);
    broken_ = nullopt;
    return {};
  }
  void serve(value_ptr<const Tls> tls RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    const guard g(lock_);
    server_ = tls;
  }
  [[nodiscard]] result<void> connect(const reloco::net::socket_address &to, session_type &&session) const noexcept {
    const guard g(lock_);
    if (received_.empty()) {
      return reloco::unexpected(error::not_initialized);
    }
    for (const auto &p : peers()) {
      p->gone = p->gone || p->address == to;
    }
    sweep();
    const auto made = add(to, std::move(session), true);
    if (!made) {
      return reloco::unexpected(made.error());
    }
    advance(*made, time());
    sweep();
    (void)pump_.post();
    return {};
  }
  void disconnect(const reloco::net::socket_address &from) const noexcept {
    const guard g(lock_);
    for (const auto &p : peers()) {
      if (p->address == from) {
        p->wire.now_ = time();
        if (p->ready) {
          p->session.close();
        }
        p->gone = true;
      }
    }
    sweep();
    output_.wake_all();
    (void)pump_.post();
  }
  [[nodiscard]] std::size_t size() const noexcept {
    const guard g(lock_);
    return peers_.size();
  }
  [[nodiscard]] std::size_t max_payload() const noexcept {
    const guard g(lock_);
    return options_.datagram - overhead;
  }
  [[nodiscard]] tls_text identity(const reloco::net::socket_address &of) const noexcept {
    const guard g(lock_);
    const auto p = find(of);
    return p && p->ready ? tls_text(p->session.identity()) : tls_text();
  }
  [[nodiscard]] tls_text failure() const noexcept {
    const guard g(lock_);
    return failure_;
  }

  /** @brief What a step does each time it is woken: tries, and waits if it has to: for a datagram, or for anything
   * else. */
  template <typename Try>
  [[nodiscard]] auto attempt(channel_waiter *self, bool receives, Try &&attempt_once) const noexcept
      -> optional<decltype(attempt_once())> {
    const guard g(lock_);
    auto r = attempt_once();
    const bool waits = !r && r.error() == error::try_again;
    channel_queue &queue = receives ? input_ : output_;
    if (self != nullptr) {
      RELOCO_UNSAFE("a channel_operation gives itself, or null, and leaves before it dies") {
        waits ? queue.join(*self) : queue.leave(*self);
      }
    }
    if ((waits && self != nullptr) || (!writing_ && !out_.empty()) || idle()) {
      (void)pump_.post();
    }
    if (waits) {
      return nullopt;
    }
    return optional<decltype(attempt_once())>(std::move(r));
  }
  void leave(channel_waiter &self, bool receives) const noexcept {
    const guard g(lock_);
    (receives ? input_ : output_).leave(self);
    if (idle()) {
      (void)pump_.post();
    }
  }

  // What the steps try, with the lock held.

  [[nodiscard]] result<void> handshake(const reloco::net::socket_address &with) const noexcept {
    const auto p = find(with);
    if (!p) {
      return reloco::unexpected(error::not_connected);
    }
    if (p->failed || broken_) {
      return reloco::unexpected(p->failed ? *p->failed : *broken_);
    }
    return p->ready ? result<void>() : result<void>(reloco::unexpected(error::try_again));
  }
  [[nodiscard]] result<std::size_t> send(span<const std::byte> data,
                                         const reloco::net::socket_address &to) const noexcept {
    RELOCO_RETURN_IF_ERROR(handshake(to));
    if (data.empty() || data.size() > options_.datagram - overhead) {
      return reloco::unexpected(data.empty() ? error::invalid_argument : error::message_too_large);
    }
    if (out_.full()) {
      return reloco::unexpected(error::try_again);
    }
    const auto p = find(to);
    p->wire.now_ = time();
    p->last = p->wire.now_;
    if (const auto r = p->session.write(data); !r) {
      const error why = r.error();
      if (why != error::try_again) {
        fail(*p, why);
        sweep();
      }
      return reloco::unexpected(why);
    }
    return data.size();
  }
  [[nodiscard]] result<datagram> receive(span<std::byte> out) const noexcept {
    if (in_.empty()) {
      return reloco::unexpected(broken_ ? *broken_ : error::try_again);
    }
    const span<const std::byte> data = in_.front();
    const std::size_t n = std::min(out.size(), data.size());
    out.first(n).copy_from(data.first(n));
    const datagram d{n, in_.address()};
    in_.pop();
    if (!in_.empty()) {
      input_.wake_first();
    }
    return d;
  }

private:
  using guard = lock_holder<channel_mutex<Reactor>>;
  static constexpr std::size_t overhead = 80; // of a record, at most

  struct peer {
    peer(const reloco::net::socket_address &a, session_type &&s, bool out, std::size_t limit,
         dtls_queue &queue RELOCO_LIFETIMEBOUND, instant now) noexcept
        : address(a), begun(now), outgoing(out), session(std::move(s)), wire(a, limit, queue), last(now) {}
    peer(const peer &) = delete;
    peer &operator=(const peer &) = delete;
    ~peer() = default;
    reloco::net::socket_address address;
    const instant begun;
    const bool outgoing; // we began it
    RELOCO_UNSAFE("changed only under the core's lock") mutable session_type session;
    RELOCO_UNSAFE("changed only under the core's lock") mutable dtls_wire wire;
    RELOCO_UNSAFE("changed only under the core's lock") mutable instant last;
    RELOCO_UNSAFE("changed only under the core's lock") mutable optional<error> failed {};
    RELOCO_UNSAFE("changed only under the core's lock") mutable array<std::byte, 32> hello {}; // see hello_of()
    RELOCO_UNSAFE("changed only under the core's lock") mutable bool ready { false };          // the handshake is done
    RELOCO_UNSAFE("changed only under the core's lock") mutable bool gone { false };
    RELOCO_UNSAFE("changed only under the core's lock") mutable bool answered { false }; // only if outgoing
    RELOCO_UNSAFE("changed only under the core's lock") mutable bool refused { false };  // the same
    // Somebody may have begun anew from there, and would take what this sends again for an answer. It may also be a
    // forgery: this goes on as soon as its own client is heard of.
    RELOCO_UNSAFE("changed only under the core's lock") mutable bool quiet { false };
  };

  /** @brief They are changed one by one, through their own fields; only sweep(), evict() and add() change the list. */
  [[nodiscard]] const vector<unique_ptr<peer>> &peers() const noexcept RELOCO_LIFETIMEBOUND { return peers_; }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  [[nodiscard]] bool wanted() const noexcept { return !input_.may_go(nullptr) || !output_.may_go(nullptr); }
  /** @brief Nobody wants what is still going on, which would keep the reactor running. */
  [[nodiscard]] bool idle() const noexcept { return (reading_ || timed_) && !wanted(); }

  /** @brief The connection to @p address: the one in use, or else one that is being made. */
  [[nodiscard]] optional<const peer &> find(const reloco::net::socket_address &address) const noexcept {
    optional<const peer &> out;
    for (const auto &p : peers()) {
      if (p->address == address && !p->gone && (!out || p->ready)) {
        out = *p;
      }
    }
    return out;
  }
  RELOCO_NOINLINE void sweep() const noexcept {
    for (std::size_t i = peers_.size(); i-- != 0;) {
      if (peers()[i]->gone) {
        (void)peers_.try_erase_at(i);
      }
    }
  }
  /** @brief Makes room, if it can: from clients that have not shown their cookie, then from those that are silent. */
  RELOCO_NOINLINE void evict() const noexcept {
    std::size_t victim = peers_.size();
    instant since{};
    unsigned best = 0;
    const instant now = time();
    for (std::size_t i = 0; i < peers_.size(); ++i) {
      const peer &p = *peers()[i];
      const unsigned rank = p.outgoing                                 ? 0U
                            : !p.ready && !p.wire.confirmed_           ? 2U
                            : p.ready && now >= p.last + options_.idle ? 1U
                                                                       : 0U;
      if (rank > best || (rank != 0 && rank == best && p.last < since)) {
        victim = i;
        since = p.last;
        best = rank;
      }
    }
    if (best != 0) {
      (void)peers_.try_erase_at(victim);
    }
  }
  [[nodiscard]] RELOCO_NOINLINE result<const peer &> add(const reloco::net::socket_address &address,
                                                         session_type &&session,
                                                         bool outgoing) const noexcept RELOCO_LIFETIMEBOUND {
    if (peers_.size() == options_.peers) {
      evict();
    }
    if (peers_.size() == options_.peers) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const instant now = time();
    auto made = unique_ptr<peer>::try_allocate(peers_.get_allocator(), address, std::move(session), outgoing,
                                               options_.datagram, out_, now);
    if (!made) {
      return reloco::unexpected(made.error());
    }
    RELOCO_RETURN_IF_ERROR(peers_.try_push_back(std::move(*made)));
    const peer &p = *peers()[peers_.size() - 1];
    p.session.attach(p.wire);
    return p;
  }
  RELOCO_NOINLINE void fail(const peer &p, error why) const noexcept {
    failure_ = tls_text(p.session.failure());
    if (p.outgoing) {
      p.failed = why; // for who sends
    } else {
      p.gone = true;
    }
    output_.wake_all();
  }

  /** @brief Has a session do what it can with what is on its wire. */
  RELOCO_NOINLINE void advance(const peer &p, instant now) const noexcept {
    p.wire.now_ = now;
    if (!p.ready) {
      if (const auto r = p.session.handshake(); !r) {
        if (r.error() != error::try_again) {
          fail(p, r.error());
        }
        return;
      }
      p.ready = true;
      p.last = now;
      for (const auto &other : peers()) { // from before the other side began anew
        other->gone = other->gone || (other->address == p.address && other.get() != std::addressof(p));
      }
      output_.wake_all();
    }
    while (!in_.full()) { // if it is, this one is lost
      const auto n = p.session.read(in_.room());
      if (!n) {
        if (n.error() != error::try_again) {
          fail(p, n.error());
        }
        break;
      }
      p.last = now;
      if (*n == 0) {
        p.session.close();
        p.failed = p.outgoing ? optional<error>(error::connection_reset) : p.failed;
        p.gone = !p.outgoing;
        output_.wake_all();
        break;
      }
      in_.push(p.address, *n);
      input_.wake_first();
    }
  }
  /** @brief A client that is not known yet. */
  RELOCO_NOINLINE void welcome(span<const std::byte> bytes, const reloco::net::socket_address &from,
                               const array<std::byte, 32> &hello, instant now) const noexcept {
    for (const auto &p : peers()) {
      p->gone = p->gone || (p->address == from && !p->outgoing && !p->wire.confirmed_);
      p->quiet = p->quiet || (p->address == from && !p->outgoing);
    }
    sweep();
    RELOCO_UNSAFE("serve()'s settings, which outlive this") {
      if (auto session = server_->server_session()) {
        if (const auto made = add(from, std::move(*session), false)) {
          made->hello = hello;
          feed(*made, bytes, now);
        }
      }
    }
  }
  RELOCO_NOINLINE void take(span<const std::byte> bytes, const reloco::net::socket_address &from) const noexcept {
    const auto hello = hello_of(bytes);
    const instant now = time();
    bool known = false;
    for (const auto &p : peers()) {
      if (p->address != from || p->gone || p->failed) {
        continue;
      }
      if (hello && (p->outgoing || p->hello != *hello)) {
        continue; // the other side begins anew
      }
      if (p->outgoing && !p->answered && !can_be_first_answer(bytes)) {
        continue; // the other side does not know yet that we begin anew
      }
      if (p->outgoing && !p->answered && bytes[0] == std::byte{21} && !p->refused) {
        p->refused = true; // rather the end of an earlier connection, or forged; who means it says so again when asked
        continue;          // again
      }
      p->answered = true;
      known = true;
      if (!hello || !p->ready) {
        feed(*p, bytes, now);
      }
    }
    if (hello && !known && server_) {
      welcome(bytes, from, *hello, now);
    }
    sweep();
  }
  RELOCO_NOINLINE void feed(const peer &p, span<const std::byte> bytes, instant now) const noexcept {
    const bool confirmed = p.wire.confirmed_;
    p.quiet = false;
    RELOCO_UNSAFE("the wire has the bytes only until the call is over") {
      p.wire.in_ = unsafe_unbound(bytes);
      advance(p, now);
      p.wire.in_ = {};
    }
    if (!confirmed && p.wire.confirmed_) { // it is there, so it has given up what it had begun before
      for (const auto &other : peers()) {
        other->gone = other->gone || (other->address == p.address && other.get() != std::addressof(p) &&
                                      !other->outgoing && !other->ready);
      }
    }
  }

  /** @brief When something has to be done again although nothing came. */
  [[nodiscard]] optional<instant> due(instant now) const noexcept {
    optional<instant> out;
    for (const auto &p : peers()) {
      if (p->ready || p->failed) {
        continue;
      }
      const instant limit = p->begun + options_.handshake;
      const auto again = p->quiet ? nullopt : p->session.due(now);
      const instant next = again && *again < limit ? *again : limit;
      out = !out || next < *out ? next : *out;
    }
    return out;
  }

  // On the strand.

  /** @brief Starts what the UDP socket has to do now. */
  void pump() const noexcept {
    span<const std::byte> out;
    reloco::net::socket_address to(reloco::net::ipv4_address::any(), 0);
    span<std::byte> in;
    bool unwanted = false;
    optional<instant> next;
    {
      const guard g(lock_);
      if (!writing_ && !out_.empty()) {
        writing_ = true;
        out = out_.front();
        to = out_.address();
      }
      const bool wants = wanted();
      if (wants && !reading_ && !broken_ && !received_.empty()) {
        in = span<std::byte>(received_);
        reading_ = true;
      }
      unwanted = reading_ && !wants;
      next = wants ? due(time()) : nullopt;
      timed_ = next.has_value();
    }
    start(out, to, in, unwanted, next);
  }
  RELOCO_NOINLINE void start(span<const std::byte> out RELOCO_LIFETIME_CAPTURE_BY_THIS,
                             const reloco::net::socket_address &to, span<std::byte> in RELOCO_LIFETIME_CAPTURE_BY_THIS,
                             bool unwanted, const optional<instant> &next) const noexcept {
    RELOCO_UNSAFE("as in the constructor, whose reactor and socket outlive this; the memory given away here does not "
                  "move, and is left alone until the operation ends") {
      const pinned_self<const dtls_core> self(this);
      if (!out.empty()) {
        async_send_to(write_, *socket_, out, to, [self](result<std::size_t>) noexcept { self->wrote(); });
      }
      if (!in.empty()) {
        stop_read_.reset();
        async_receive_from(read_, *socket_, in, [self](result<datagram> d) noexcept { self->got(d); }, stop_read_);
      } else if (unwanted) {
        (void)stop_read_.emit(); // it would keep the reactor running
      }
      if (next) {
        timer_.start_at(*reactor_, *next);
      } else {
        (void)timer_.cancel();
      }
    }
  }
  /** @brief One was sent, or lost at once: both sides have to live with that. */
  RELOCO_NOINLINE void wrote() const noexcept {
    {
      const guard g(lock_);
      writing_ = false;
      out_.pop();
      output_.wake_all();
      for (const auto &p : peers()) {
        if (p->wire.blocked_ && !p->failed && !p->quiet && !out_.full()) {
          p->wire.blocked_ = false;
          advance(*p, time());
        }
      }
      sweep();
    }
    pump();
  }
  RELOCO_NOINLINE void got(const result<datagram> &d) const noexcept {
    {
      const guard g(lock_);
      reading_ = false;
      if (d) {
        take(span<const std::byte>(received_).first(d->size), d->sender);
      } else if (d.error() != error::operation_canceled && d.error() != error::connection_refused &&
                 d.error() != error::connection_reset) { // these two are about what was sent to somebody
        broken_ = d.error();
        input_.wake_all();
        output_.wake_all();
      }
    }
    pump();
  }
  void tick() const noexcept {
    {
      const guard g(lock_);
      const instant now = time();
      for (const auto &p : peers()) {
        if (p->ready || p->failed) {
          continue;
        }
        const auto again = p->quiet ? nullopt : p->session.due(now);
        if (now >= p->begun + options_.handshake) {
          fail(*p, error::timed_out);
        } else if (again && *again <= now) {
          advance(*p, now);
        }
      }
      sweep();
    }
    pump();
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const reloco::net::udp_socket> socket_;
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable channel_mutex<Reactor> lock_{};
  RELOCO_UNSAFE("changed only under lock_") mutable dtls_options options_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable value_ptr<const Tls> server_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable dtls_queue in_ {};  // plain, for who receives
  RELOCO_UNSAFE("changed only under lock_") mutable dtls_queue out_ {}; // encrypted, for the UDP socket
  RELOCO_UNSAFE("changed only under lock_, or by the read while reading_") mutable vector<std::byte> received_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable vector<unique_ptr<peer>> peers_ {}; // after out_, which they use
  RELOCO_UNSAFE("changed only under lock_") mutable channel_queue input_ {};            // waits for a datagram
  RELOCO_UNSAFE("changed only under lock_") mutable channel_queue output_ {};           // waits for anything else
  RELOCO_UNSAFE("changed only under lock_") mutable optional<error> broken_ {};         // of the UDP socket
  RELOCO_UNSAFE("changed only under lock_") mutable tls_text failure_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable bool reading_ { false };
  RELOCO_UNSAFE("changed only under lock_") mutable bool writing_ { false };
  RELOCO_UNSAFE("changed only under lock_") mutable bool timed_ { false }; // the timer runs
  RELOCO_UNSAFE("reset and emitted only on the strand") mutable typename Reactor::cancel_signal stop_read_;
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  typename Reactor::completion pump_;
  RELOCO_UNSAFE("used only on the strand") mutable receive_from_operation<Reactor> read_;
  RELOCO_UNSAFE("used only on the strand") mutable send_to_operation<Reactor> write_;
  RELOCO_UNSAFE("used only on the strand") mutable typename Reactor::timer timer_ {};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

/** @brief A step of `channel_operation` on a core: @p Do is what it tries. */
template <typename Core, typename Do> class RELOCO_POINTER dtls_step {
public:
  using value_type = typename Do::value_type;
  dtls_step(const Core &core RELOCO_LIFETIMEBOUND, Do what RELOCO_LIFETIMEBOUND) noexcept
      : core_(std::addressof(core)), what_(what) {}
  [[nodiscard]] optional<result<value_type>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE("core_ is that of the socket the operation was started on, which outlives it; self is null or the "
                  "operation's own waiter") {
      const Core &core = *core_;
      return core.attempt(self, Do::receives, [this, &core]() noexcept { return what_(core); });
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("core_ is that of the socket the operation was started on, which outlives it") {
      core_->leave(self, Do::receives);
    }
  }

private:
  value_ptr<const Core> core_;
  Do what_;
};
struct dtls_do_handshake {
  using value_type = void;
  static constexpr bool receives = false;
  reloco::net::socket_address with;
  template <typename Core> [[nodiscard]] result<void> operator()(const Core &c) const noexcept {
    return c.handshake(with);
  }
};
struct RELOCO_POINTER dtls_do_send {
  using value_type = std::size_t;
  static constexpr bool receives = false;
  span<const std::byte> data;
  reloco::net::socket_address to;
  template <typename Core> [[nodiscard]] result<std::size_t> operator()(const Core &c) const noexcept {
    return c.send(data, to);
  }
};
struct RELOCO_POINTER dtls_do_receive {
  using value_type = reloco::net::udp_socket::datagram;
  static constexpr bool receives = true;
  span<std::byte> buf;
  template <typename Core> [[nodiscard]] result<value_type> operator()(const Core &c) const noexcept {
    return c.receive(buf);
  }
};

} // namespace detail

/** @brief Encrypted datagrams over a UDP socket; see the file comment. @p Tls is `openssl_dtls`, for one. It borrows
 * the reactor and the UDP socket, which has no other use then, and stays where it is made. */
template <typename Reactor, typename Tls> class RELOCO_OWNER dtls_socket {
  using core = detail::dtls_core<Reactor, Tls>;
  template <typename Do> using step = detail::dtls_step<core, Do>;

public:
  using reactor_type = Reactor;
  using session_type = typename Tls::session_type;
  using handshake_operation = channel_operation<Reactor, step<detail::dtls_do_handshake>>;
  using send_operation = channel_operation<Reactor, step<detail::dtls_do_send>>;
  using receive_operation = channel_operation<Reactor, step<detail::dtls_do_receive>>;
  using cancel_ref = optional<const typename Reactor::cancel_signal &>;

  dtls_socket(const Reactor &r RELOCO_LIFETIMEBOUND,
              const reloco::net::udp_socket &socket RELOCO_LIFETIMEBOUND) noexcept
      : core_(r, socket) {}
  dtls_socket(const dtls_socket &) = delete;
  dtls_socket &operator=(const dtls_socket &) = delete;
  ~dtls_socket() = default;

  /** @brief Allocates its memory: about `2 * queue + 1` datagrams, and more for each peer. Before anything else. */
  [[nodiscard]] result<void>
  open(const dtls_options &options = {},
       allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) const noexcept {
    return core_.open(options, alloc);
  }
  /** @brief From now on, takes whoever wants to connect, with the certificate or keys of @p tls. */
  void serve(const Tls &tls RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept { core_.serve(std::addressof(tls)); }
  /** @brief Begins a connection to @p server, with a `client_session` of a @p Tls, which must outlive this. It takes
   * the place of an earlier one. `capacity_exceeded` if there are too many. */
  [[nodiscard]] result<void> connect(const reloco::net::socket_address &server,
                                     session_type session RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    return core_.connect(server, std::move(session));
  }
  /** @brief Says goodbye to @p peer, if it is there, and forgets it. */
  void disconnect(const reloco::net::socket_address &peer) const noexcept { core_.disconnect(peer); }

  /** @brief How many connections there are, also unfinished ones. */
  [[nodiscard]] std::size_t size() const noexcept { return core_.size(); }
  /** @brief The most bytes that `async_send_to` takes. */
  [[nodiscard]] std::size_t max_payload() const noexcept { return core_.max_payload(); }
  /** @brief On a server with keys: whose key @p peer has; empty if it is not connected, or has shown a certificate. */
  [[nodiscard]] tls_text identity(const reloco::net::socket_address &peer) const noexcept {
    return core_.identity(peer);
  }
  /** @brief Why the last connection that failed did so, in the library's words, for a log. */
  [[nodiscard]] tls_text failure() const noexcept { return core_.failure(); }

  template <typename Handler>
  void start_handshake(handshake_operation &op, const reloco::net::socket_address &peer,
                       Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                       cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({core_, {peer}}, std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_send(send_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                  const reloco::net::socket_address &to,
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({core_, {data, to}}, std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_receive(receive_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                     cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({core_, {buf}}, std::forward<Handler>(handler), cancel.as_ptr());
  }

#if RELOCO_HAS_COROUTINES
  // For the awaitables below.
  [[nodiscard]] channel_awaiter<Reactor, step<detail::dtls_do_handshake>>
  handshake(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::socket_address &peer,
            cancel_ref cancel RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
    return {r, {core_, {peer}}, cancel.as_ptr()};
  }
  [[nodiscard]] channel_awaiter<Reactor, step<detail::dtls_do_send>>
  send(const Reactor &r RELOCO_LIFETIMEBOUND, span<const std::byte> data RELOCO_LIFETIMEBOUND,
       const reloco::net::socket_address &to,
       cancel_ref cancel RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
    return {r, {core_, {data, to}}, cancel.as_ptr()};
  }
  [[nodiscard]] channel_awaiter<Reactor, step<detail::dtls_do_receive>>
  receive(const Reactor &r RELOCO_LIFETIMEBOUND, span<std::byte> buf RELOCO_LIFETIMEBOUND,
          cancel_ref cancel RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
    return {r, {core_, {buf}}, cancel.as_ptr()};
  }
#endif

private:
  core core_;
};

/** @brief Waits until the connection to @p peer is there: a `result<void>`, with the errors of the file comment. */
template <typename Reactor, typename Tls, typename Handler>
void async_handshake(
    typename dtls_socket<Reactor, Tls>::handshake_operation &op,
    const dtls_socket<Reactor, Tls> &s RELOCO_LIFETIME_CAPTURE_BY(op), const reloco::net::socket_address &peer,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  s.start_handshake(op, peer, std::forward<Handler>(handler), cancel);
}
/** @brief Sends @p data as one datagram: its size. */
template <typename Reactor, typename Tls, typename Handler>
void async_send_to(
    typename dtls_socket<Reactor, Tls>::send_operation &op,
    const dtls_socket<Reactor, Tls> &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op), const reloco::net::socket_address &to,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  s.start_send(op, data, to, std::forward<Handler>(handler), cancel);
}
/** @brief Receives one datagram into @p buf: its size and sender. What does not fit is lost. */
template <typename Reactor, typename Tls, typename Handler>
void async_receive_from(
    typename dtls_socket<Reactor, Tls>::receive_operation &op,
    const dtls_socket<Reactor, Tls> &s RELOCO_LIFETIME_CAPTURE_BY(op),
    span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  s.start_receive(op, buf, std::forward<Handler>(handler), cancel);
}

#if RELOCO_HAS_COROUTINES
// The same with `co_await`.
template <typename Reactor, typename Tls>
[[nodiscard]] auto
async_handshake(const Reactor &r RELOCO_LIFETIMEBOUND, const dtls_socket<Reactor, Tls> &s RELOCO_LIFETIMEBOUND,
                const reloco::net::socket_address &peer,
                optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return s.handshake(r, peer, cancel);
}
template <typename Reactor, typename Tls>
[[nodiscard]] auto
async_send_to(const Reactor &r RELOCO_LIFETIMEBOUND, const dtls_socket<Reactor, Tls> &s RELOCO_LIFETIMEBOUND,
              span<const std::byte> data RELOCO_LIFETIMEBOUND, const reloco::net::socket_address &to,
              optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return s.send(r, data, to, cancel);
}
template <typename Reactor, typename Tls>
[[nodiscard]] auto
async_receive_from(const Reactor &r RELOCO_LIFETIMEBOUND, const dtls_socket<Reactor, Tls> &s RELOCO_LIFETIMEBOUND,
                   span<std::byte> buf RELOCO_LIFETIMEBOUND,
                   optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return s.receive(r, buf, cancel);
}
#endif

} // namespace reloco::io

namespace reloco {
template <typename Reactor, typename Tls>
struct RELOCO_UNSAFE("all but the UDP operations and the timer, which are on the strand, is used under the core's lock")
    is_send<io::detail::dtls_core<Reactor, Tls>> : is_sync<Reactor> {};
template <typename Reactor, typename Tls>
struct RELOCO_UNSAFE("all but the UDP operations and the timer, which are on the strand, is used under the core's lock")
    is_sync<io::detail::dtls_core<Reactor, Tls>> : is_sync<Reactor> {};
template <typename Core, typename Do>
struct RELOCO_UNSAFE("a borrow of the core, which is Sync, and of a buffer the operation has to itself")
    is_send<io::detail::dtls_step<Core, Do>> : is_sync<Core> {};
} // namespace reloco

#endif // RELOCO_IO_HAS_SOCKETS
