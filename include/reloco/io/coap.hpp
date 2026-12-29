// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file coap.hpp
 * @brief CoAP over UDP on a reactor: `coap_exchange` sends one request and waits for its answer, `coap_server` answers
 * requests. The messages are those of `reloco/coap.hpp`.
 *
 * @code
 * auto socket = io::udp_bind({net::ipv4_address::any(), 0});
 *
 * coap::message_writer w(request);
 * w.begin(coap::type::confirmable, coap::code::get, id, coap::token::of(random));
 * w.uri_path("sensors/temperature");
 *
 * io::coap_exchange<io::reactor> get(r);
 * get.start(*socket, server, *w.finish(), buffer, [](reloco::result<coap::message> m) noexcept { ... });
 * auto m = co_await io::coap_request(r, *socket, server, *w.finish(), buffer);     // C++20
 *
 * io::coap_server<io::reactor> server(r);
 * server.start(*socket, [&](io::coap_call &c) noexcept {
 *   if (!c.request().path_is("sensors/temperature")) return c.respond(coap::code::not_found);
 *   auto &w = c.begin(coap::code::content);
 *   w.content(coap::content_format::cbor);
 *   if (auto n = write_cbor(reading, w.payload_room())) c.finish(*n);
 * }, [](reloco::result<void> end) noexcept { ... }, shutdown);
 * @endcode
 *
 * - A confirmable request is sent again after 2 to 3 seconds, then after twice that, 4 times in all (`coap_options`).
 *   After an acknowledgement alone it waits for the answer without sending again.
 * - Every exchange has to have its own socket, or run after the other: what comes for another one is dropped.
 * - The server keeps its last answers, to give them again to whoever asks twice because one was lost; so a `post` is
 *   done once, unless `Recent` other requests come in between. It works on one request at a time.
 * - Encrypted, with the `dtls_socket` of `dtls.hpp` in place of the UDP socket; then `coap_call::from` with its
 *   `identity` tells who asks. A connection that fails ends the exchange at once, with its error.
 * - Not here: multicast, and sending on its own whenever something changes (observe). Large things go in blocks
 *   that the program asks for: `coap::block_option`.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "../coap.hpp"
#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../array.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../random.hpp"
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

struct coap_options {
  duration acknowledge{duration::from_secs(2)}; ///< The first wait is up to half as long again, at random.
  unsigned retransmissions{4};                  ///< Each after twice the time of the one before.
  duration answer{duration::from_secs(60)};     ///< After an acknowledgement, or for a request that is not confirmable.
};

namespace detail {
/** @brief How datagrams go through @p Socket. */
template <typename Reactor, typename Socket> struct datagram_operations {
  using send = typename Socket::send_operation;
  using receive = typename Socket::receive_operation;
  static constexpr bool connected = true; // what cannot be sent now cannot be sent later
};
template <typename Reactor> struct datagram_operations<Reactor, reloco::net::udp_socket> {
  using send = send_to_operation<Reactor>;
  using receive = receive_from_operation<Reactor>;
  static constexpr bool connected = false;
};
} // namespace detail

/** @brief One request and its answer at a time; see the file comment. @p Socket is a UDP socket or a `dtls_socket`. */
template <typename Reactor, typename Socket = reloco::net::udp_socket> class coap_exchange {
  using operations = detail::datagram_operations<Reactor, Socket>;

public:
  using value_type = coap::message;
  using cancel_signal = typename Reactor::cancel_signal;
  using handler_type = inplace_function<void(result<coap::message>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit coap_exchange(const Reactor &r RELOCO_LIFETIMEBOUND, const coap_options &options = {}) noexcept
      : reactor_(std::addressof(r)), options_(options), strand_(r), stop_(r), send_(r, strand_), receive_(r, strand_),
        step_(r, strand_), done_(r) {
    // The handlers reach this exchange through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an exchange does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one") {
      const detail::pinned_self<coap_exchange> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->tick(); });
      step_.on_run([self]() noexcept { self->step(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  coap_exchange(const coap_exchange &) = delete;
  coap_exchange &operator=(const coap_exchange &) = delete;
  /** @brief The handler does not run. */
  ~coap_exchange() = default;

  /**
   * @brief Sends @p request, a whole message, to @p server; @p handler gets the answer, whose views are into @p buffer,
   * on the reactor. The code of the answer may well be an error: that is for the program. Errors: `timed_out`,
   * `connection_reset` if the server does not want to hear of it, `invalid_argument` if @p request is none. Not while
   * `busy()`. Ends with `operation_canceled` when @p cancel is emitted.
   */
  template <typename Handler>
  void start(const Socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS, const reloco::net::socket_address &server,
             span<const std::byte> request RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<std::byte> buffer RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(socket, server, request, buffer, std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, unless it has its answer. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      cancel_requested_.store(true, std::memory_order_release);
      (void)step_.post();
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = detail::pinned_self<coap_exchange>;

  template <typename Handler>
  void begin(const Socket &socket, const reloco::net::socket_address &server,
             span<const std::byte> request RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<std::byte> buffer RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler,
             value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<coap::message>>,
                  "io: the handler must be callable noexcept with result<coap::message>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    socket_ = std::addressof(socket);
    server_ = server;
    request_ = request;
    buffer_ = buffer;
    handler_ = std::forward<Handler>(handler);
    outcome_ = reloco::unexpected(error::invalid_argument);
    cancel_requested_.store(false, std::memory_order_relaxed);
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
      const auto m = coap::message::parse(request_);
      if (!m || !coap::is_request(m->code())) {
        end(reloco::unexpected(error::invalid_argument));
      } else {
        id_ = m->id();
        token_ = m->token();
        waits_ = m->type() == coap::type::confirmable;
        left_ = waits_ ? options_.retransmissions : 0;
        // Between once and one and a half times: devices that wake up together do not all send again together.
        splitmix64 random(time().abs_diff(instant()).as_nanos() ^ id_);
        const std::uint64_t whole = options_.acknowledge.as_nanos();
        pause_ = waits_ ? duration::from_nanos(whole + uniform_below(random, whole / 2 + 1)) : options_.answer;
        receive();
        send();
        wait(pause_);
      }
    }
    if (active_ && cancel_requested_.load(std::memory_order_acquire)) {
      end(reloco::unexpected(error::operation_canceled));
    }
    settle();
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  void wait(duration d) noexcept {
    due_ = time() + d;
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_at(*reactor_, due_); }
  }
  void tick() noexcept {
    if (!active_ || ending_ || time() < due_) {
      return; // from before
    }
    if (left_ == 0) {
      end(reloco::unexpected(error::timed_out));
      settle();
      return;
    }
    --left_;
    pause_ = pause_ + pause_;
    if (!sending_) {
      send();
    }
    wait(pause_);
  }

  void send() noexcept {
    sending_ = true;
    RELOCO_UNSAFE("as in the constructor; the socket and the request are those of start(), which outlive this") {
      const self_pointer self(this);
      async_send_to(
          send_, *socket_, request_, server_, [self](result<std::size_t> n) noexcept { self->sent(n); }, stop_);
    }
  }
  void sent(const result<std::size_t> &n) noexcept {
    sending_ = false;
    if (!n && !ending_ && (left_ == 0 || operations::connected)) {
      end(reloco::unexpected(n.error())); // or else it may work the next time
    }
    settle();
  }
  void receive() noexcept {
    receiving_ = true;
    RELOCO_UNSAFE("as in the constructor; the socket and the buffer are those of start(), which outlive this") {
      const self_pointer self(this);
      async_receive_from(
          receive_, *socket_, buffer_,
          [self](result<reloco::net::udp_socket::datagram> d) noexcept { self->received(d); }, stop_);
    }
  }
  void received(const result<reloco::net::udp_socket::datagram> &d) noexcept {
    receiving_ = false;
    if (!ending_ && d && d->sender == server_) { // others have no say
      read(coap::message::parse(buffer_.first(d->size)));
    } else if (!ending_ && !d && d.error() != error::connection_refused && d.error() != error::connection_reset) {
      end(reloco::unexpected(d.error())); // these two are about what was sent: it is sent again
    }
    if (!ending_) {
      receive();
    }
    settle();
  }
  void read(const result<coap::message> &m) noexcept {
    if (!m) {
      return;
    }
    const bool about = m->id() == id_;
    if (m->type() == coap::type::reset) {
      if (about) {
        end(reloco::unexpected(error::connection_reset));
      }
    } else if (coap::is_response(m->code()) && m->token() == token_ &&
               (about || m->type() != coap::type::acknowledgement)) {
      outcome_ = *m;
      if (m->type() == coap::type::confirmable) { // the server wants to know that we have it
        last_word_ = coap::empty_message(coap::type::acknowledgement, m->id());
        acknowledges_ = true;
      }
      end(result<coap::message>(*m));
    } else if (m->type() == coap::type::acknowledgement && m->code() == coap::code::empty && about && waits_) {
      waits_ = false; // the answer comes later
      left_ = 0;
      wait(options_.answer);
    }
  }

  void end(result<coap::message> how RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (!ending_) {
      ending_ = true;
      outcome_ = std::move(how);
      (void)timer_.cancel();
      (void)stop_.emit();
    }
  }
  /** @brief At the end of each handler: once nothing runs any more, that is all. */
  void settle() noexcept {
    if (!active_ || !ending_ || sending_ || receiving_) {
      return;
    }
    if (acknowledges_) {
      acknowledges_ = false;
      sending_ = true;
      RELOCO_UNSAFE("as in send()") {
        const self_pointer self(this);
        async_send_to(send_, *socket_, last_word_.as_span(), server_, [self](result<std::size_t> n) noexcept {
          (void)n; // if it is lost, the server asks again, in vain
          self->sending_ = false;
          self->settle();
        });
      }
      return;
    }
    active_ = false;
    (void)done_.post(); // nothing of *this after this line
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    result<coap::message> outcome =
        std::exchange(outcome_, result<coap::message>(reloco::unexpected(error::invalid_argument)));
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(std::move(outcome));
  }

  value_ptr<const Reactor> reactor_;
  coap_options options_;
  value_ptr<const Socket> socket_{};
  reloco::net::socket_address server_{reloco::net::ipv4_address::any(), 0};
  span<const std::byte> request_{};
  span<std::byte> buffer_{};
  handler_type handler_{};
  result<coap::message> outcome_{reloco::unexpected(error::invalid_argument)};
  coap::token token_{};
  std::uint16_t id_{0};
  array<std::byte, 4> last_word_{};
  unsigned left_{0};
  duration pause_{};
  instant due_{};
  bool waits_{false}; // for an acknowledgement
  bool acknowledges_{false};
  bool active_{false};
  bool ending_{false};
  bool sending_{false};
  bool receiving_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;              // ends the two operations
  typename operations::send send_;
  typename operations::receive receive_;
  typename Reactor::timer timer_{};
  typename Reactor::completion step_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

/** @brief A request that the server has got, and the answer to it. */
class RELOCO_POINTER coap_call {
public:
  coap_call(const coap::message &request RELOCO_LIFETIMEBOUND, const reloco::net::socket_address &from,
            coap::message_writer writer RELOCO_LIFETIMEBOUND, std::uint16_t own_id) noexcept
      : request_(request), from_(from), writer_(writer), own_id_(own_id) {}

  [[nodiscard]] const coap::message &request() const noexcept RELOCO_LIFETIMEBOUND { return request_; }
  [[nodiscard]] const reloco::net::socket_address &from() const noexcept RELOCO_LIFETIMEBOUND { return from_; }

  /** @brief Begins the answer: add options to it, and what `payload_room` holds; then `finish`. */
  [[nodiscard]] coap::message_writer &begin(coap::code c) noexcept RELOCO_LIFETIMEBOUND {
    const bool confirmed = request_.type() == coap::type::confirmable;
    writer_.begin(confirmed ? coap::type::acknowledgement : coap::type::non_confirmable, c,
                  confirmed ? request_.id() : own_id_, request_.token());
    return writer_;
  }
  /** @brief The answer is complete, with @p size bytes in its `payload_room`. If it did not fit, the client gets
   * `internal_server_error`. */
  void finish(std::size_t size = 0) noexcept {
    const auto whole = writer_.finish(size);
    size_ = whole ? whole->size() : 0;
  }
  /** @brief All of that for an answer without options. */
  void respond(coap::code c, span<const std::byte> payload = {}) noexcept {
    const auto whole = begin(c).finish(payload);
    size_ = whole ? whole->size() : 0;
  }
  /** @brief The size of the answer; 0 if there is none. */
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  coap::message request_;
  reloco::net::socket_address from_;
  coap::message_writer writer_;
  std::uint16_t own_id_;
  std::size_t size_{0};
};

/** @brief Answers requests; see the file comment. The object holds `Recent` + 1 messages of up to @p MaxMessage bytes,
 * which is a little more than what goes through any network in one piece. @p Socket is a UDP socket or a `dtls_socket`.
 */
template <typename Reactor, std::size_t Recent = 4, std::size_t MaxMessage = 1152,
          typename Socket = reloco::net::udp_socket>
class coap_server {
  using operations = detail::datagram_operations<Reactor, Socket>;
  static_assert(Recent > 0 && MaxMessage >= 32, "coap_server: too small");

public:
  using value_type = void;
  using cancel_signal = typename Reactor::cancel_signal;
  using callback_type = inplace_function<void(coap_call &), RELOCO_IO_HANDLER_CAPACITY>;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit coap_server(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), strand_(r), stop_(r), send_(r, strand_), receive_(r, strand_), step_(r, strand_),
        quit_(r, strand_), done_(r) {
    // The handlers reach this server through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a server does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<coap_server> self(this);
      step_.on_run([self]() noexcept { self->step(); });
      quit_.on_run([self]() noexcept {
        self->canceled_ = true;
        self->step();
      });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  coap_server(const coap_server &) = delete;
  coap_server &operator=(const coap_server &) = delete;
  /** @brief Neither function runs again. */
  ~coap_server() = default;

  /**
   * @brief Calls @p on_request with a `coap_call &` for each request that comes to @p socket, until @p cancel is
   * emitted or the socket fails; then @p handler with success or that error. Both run on the reactor. A confirmable
   * request that
   * @p on_request does not answer gets `internal_server_error`.
   */
  template <typename OnRequest, typename Handler>
  void start(const Socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS,
             OnRequest &&on_request RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(socket, std::forward<OnRequest>(on_request), std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it, with success. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      (void)quit_.post(); // that alone, as the handler may destroy this as soon as anything can be seen
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = detail::pinned_self<coap_server>;

  /** @brief An answer that somebody may ask for again. */
  struct answer {
    reloco::net::socket_address to{reloco::net::ipv4_address::any(), 0};
    std::uint16_t id{0};
    instant when{};
    std::size_t size{0}; // 0: none, as also for a request that got no answer
    bool used{false};
    array<std::byte, MaxMessage> bytes{};
  };

  template <typename OnRequest, typename Handler>
  void begin(const Socket &socket, OnRequest &&on_request, Handler &&handler,
             value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<OnRequest &, coap_call &>,
                  "io: the function for requests must be callable noexcept with coap_call &");
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: the handler must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    socket_ = std::addressof(socket);
    on_request_ = std::forward<OnRequest>(on_request);
    handler_ = std::forward<Handler>(handler);
    outcome_ = {};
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

  // Everything from here to deliver() runs on the strand, one at a time. While it is active, one operation runs.

  void step() noexcept {
    const bool canceled = canceled_;
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      if (canceled) {
        end({});
      } else {
        receive();
      }
    } else if (active_ && canceled) {
      (void)stop_.emit(); // the handler of what runs does the rest
    }
  }
  void end(result<void> how) noexcept {
    active_ = false;
    outcome_ = std::move(how);
    (void)done_.post(); // nothing of *this after this line
  }
  [[nodiscard]] bool canceled() const noexcept { return canceled_; }

  void receive() noexcept {
    if (canceled()) {
      end({});
      return;
    }
    RELOCO_UNSAFE("as in the constructor; the socket is that of start(), which outlives this") {
      const self_pointer self(this);
      async_receive_from(
          receive_, *socket_, in_.as_span(),
          [self](result<reloco::net::udp_socket::datagram> d) noexcept { self->received(d); }, stop_);
    }
  }
  void received(const result<reloco::net::udp_socket::datagram> &d) noexcept {
    if (!d) {
      if (canceled()) {
        end({});
      } else if (d.error() == error::connection_refused || d.error() == error::connection_reset) {
        receive(); // a client is gone: not our business
      } else {
        end(reloco::unexpected(d.error()));
      }
      return;
    }
    from_ = d->sender;
    const auto m = coap::message::parse(in_.as_span().first(d->size));
    const bool asks = m && (m->type() == coap::type::confirmable || m->type() == coap::type::non_confirmable);
    if (!asks) {
      receive();
    } else if (!coap::is_request(m->code())) { // "are you there?", or an answer that nobody has asked for
      if (m->type() == coap::type::confirmable) {
        short_ = coap::empty_message(coap::type::reset, m->id());
        send(nullopt);
      } else {
        receive();
      }
    } else {
      respond(d->size);
    }
  }
  /** @brief Answers the request in the first @p size bytes of `in_`. */
  void respond(std::size_t size) noexcept {
    const auto parsed = coap::message::parse(in_.as_span().first(size));
    if (!parsed) {
      return; // it was one before
    }
    const coap::message &m = *parsed;
    const instant now = time();
    for (std::size_t i = 0; i < Recent; ++i) {
      const answer &a = answers_[i];
      if (a.used && a.id == m.id() && a.to == from_ && now < a.when + duration::from_secs(247)) { // EXCHANGE_LIFETIME
        send_answer(i);
        return;
      }
    }
    const std::size_t at = next_;
    next_ = (next_ + 1U) % Recent;
    answer &a = answers_[at];
    a.to = from_;
    a.id = m.id();
    a.when = now;
    a.used = true;
    a.size = 0;
    ++own_id_;
    const bool confirmed = m.type() == coap::type::confirmable;
    coap_call call(m, from_, coap::message_writer(a.bytes.as_span()), own_id_);
    if (m.has_unknown_critical()) {
      if (confirmed) {
        call.respond(coap::code::bad_option);
      }
    } else {
      on_request_(call);
      if (call.size() == 0 && confirmed) {
        call.respond(coap::code::internal_server_error);
      }
    }
    a.size = call.size();
    send_answer(at);
  }
  void send_answer(std::size_t i) noexcept {
    if (answers_[i].size == 0) {
      receive();
    } else {
      send(i);
    }
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  /** @brief Sends one of `answers_`, or `short_`, which stay as they are until then. */
  void send(optional<std::size_t> which) noexcept {
    RELOCO_UNSAFE("as in the constructor; the socket is that of start(), and the bytes are in *this") {
      const self_pointer self(this);
      span<const std::byte> what = short_.as_span();
      if (which.has_value()) {
        what = answers_[*which].bytes.as_span().first(answers_[*which].size);
      }
      async_send_to(
          send_, *socket_, what, from_,
          [self](result<std::size_t> n) noexcept {
            (void)n; // who does not get it asks again
            self->receive();
          },
          stop_);
    }
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    on_request_ = callback_type{};
    const result<void> outcome = outcome_;
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(outcome);
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const Socket> socket_{};
  callback_type on_request_{};
  handler_type handler_{};
  result<void> outcome_{};
  reloco::net::socket_address from_{reloco::net::ipv4_address::any(), 0};
  array<std::byte, 4> short_{};
  array<std::byte, MaxMessage> in_{};
  array<answer, Recent> answers_{};
  std::size_t next_{0};
  std::uint16_t own_id_{0};
  bool active_{false};
  std::atomic<bool> begun_{false};
  bool canceled_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;
  typename operations::send send_;
  typename operations::receive receive_;
  typename Reactor::completion step_;
  typename Reactor::completion quit_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io

namespace reloco {
template <typename Platform, typename Socket>
struct RELOCO_UNSAFE("under a multi-threaded reactor the callbacks run one at a time, on the exchange's strand, which "
                     "begun_ and done_ order with its owner; the handler is Send (start requires it), and the reactor "
                     "and the socket are Sync and outlive it")
    is_send<io::coap_exchange<io::basic_reactor<Platform, io::multi_threaded>, Socket>> : std::true_type {};
template <typename Platform, typename Socket>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::coap_exchange<io::basic_reactor<Platform, io::multi_threaded>, Socket>> : std::true_type {};
template <typename Platform, std::size_t Recent, std::size_t MaxMessage, typename Socket>
struct RELOCO_UNSAFE("as for coap_exchange")
    is_send<io::coap_server<io::basic_reactor<Platform, io::multi_threaded>, Recent, MaxMessage, Socket>>
    : std::true_type {};
template <typename Platform, std::size_t Recent, std::size_t MaxMessage, typename Socket>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::coap_server<io::basic_reactor<Platform, io::multi_threaded>, Recent, MaxMessage, Socket>>
    : std::true_type {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Reactor, typename Socket> struct RELOCO_POINTER start_coap {
  const Socket &socket;
  reloco::net::socket_address server;
  span<const std::byte> request;
  span<std::byte> buffer;
  template <typename Handler>
  void operator()(coap_exchange<Reactor, Socket> &op, Handler handler,
                  value_ptr<const typename Reactor::cancel_signal> cancel) noexcept {
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null, and is the signal of coap_request, which outlives the operation") {
        op.start(socket, server, request, buffer, handler, *cancel);
      }
    } else {
      op.start(socket, server, request, buffer, handler);
    }
  }
};
} // namespace detail

/** @brief `co_await`: sends @p request and yields the `coap::message` that answers it, whose views are into @p buffer
 * (see `coap_exchange::start`). Ends with `operation_canceled` when @p cancel is emitted. */
template <typename Reactor, typename Socket>
detail::operation_awaiter<Reactor, coap_exchange<Reactor, Socket>, detail::start_coap<Reactor, Socket>>
coap_request(const Reactor &r RELOCO_LIFETIMEBOUND, const Socket &socket RELOCO_LIFETIMEBOUND,
             const reloco::net::socket_address &server, span<const std::byte> request RELOCO_LIFETIMEBOUND,
             span<std::byte> buffer RELOCO_LIFETIMEBOUND,
             optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt,
             const coap_options &options = {}) noexcept {
  return {r, options, {socket, server, request, buffer}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS
