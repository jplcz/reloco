// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file https.hpp
 * @brief HTTPS: `tls_dialer`, which lets an `http_client` fetch `https` URLs, and `serve_https`. The TLS library is the
 * one whose header you include (`tls.hpp`).
 *
 * @code
 * #include <reloco/io/https.hpp>
 * #include <reloco/io/tls_openssl.hpp>
 *
 * auto tls = io::openssl_tls::client();                             // result<openssl_tls>
 * const io::tcp_dialer<reactor> tcp(r, pool);
 * const io::tls_dialer dialer(tcp, *tls);                           // http as before, and https
 * const io::http_client client(r, dialer);
 *
 * auto server = io::openssl_tls::server(chain_pem, key_pem);
 * io::http_router<io::https_connection_of<reactor, io::openssl_tls>> routes;
 * auto ended = co_await io::serve_https(r, listener, *server, options, routes, shutdown);
 * @endcode
 */

#include "http_client.hpp"
#include "http_server.hpp"
#include "tls.hpp"

#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {

/** @brief An operation on either of two streams. */
template <typename Reactor, typename Plain, typename Secure> struct either_operation {
  explicit either_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : plain(r), secure(r) {}
  either_operation(const Reactor &r RELOCO_LIFETIMEBOUND,
                   const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : plain(r, s), secure(r, s) {}
  Plain plain;
  Secure secure;
};

} // namespace detail

/** @brief A stream of a `tls_dialer`: with TLS for `https`, without for `http`. */
template <typename Transport, typename Session> class maybe_tls_stream {
  using secure_stream = tls_stream<Transport, Session>;

public:
  using reactor_type = typename Transport::reactor_type;
  using read_operation = detail::either_operation<reactor_type, typename Transport::read_operation,
                                                  typename secure_stream::read_operation>;
  using write_operation = detail::either_operation<reactor_type, typename Transport::write_operation,
                                                   typename secure_stream::write_operation>;
  using finish_operation = detail::either_operation<reactor_type, typename Transport::finish_operation,
                                                    typename secure_stream::finish_operation>;
  using cancel_ref = optional<const typename reactor_type::cancel_signal &>;

  explicit maybe_tls_stream(Transport plain) noexcept : plain_(std::move(plain)) {}
  explicit maybe_tls_stream(secure_stream secure) noexcept : secure_(std::move(secure)) {}

  /** @brief The encrypted stream, if it is one. */
  [[nodiscard]] optional<const secure_stream &> tls() const noexcept RELOCO_LIFETIMEBOUND { return secure_.as_ref(); }

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    if (secure_.has_value()) {
      secure_->start_read(op.secure, buf, std::forward<Handler>(handler), cancel);
    } else {
      plain_->start_read(op.plain, buf, std::forward<Handler>(handler), cancel);
    }
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    if (secure_.has_value()) {
      secure_->start_write(op.secure, data, std::forward<Handler>(handler), cancel);
    } else {
      plain_->start_write(op.plain, data, std::forward<Handler>(handler), cancel);
    }
  }
  template <typename Handler>
  void start_finish(finish_operation &op,
                    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                    cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    if (secure_.has_value()) {
      secure_->start_finish(op.secure, std::forward<Handler>(handler), cancel);
    } else {
      plain_->start_finish(op.plain, std::forward<Handler>(handler), cancel);
    }
  }

private:
  optional<Transport> plain_{}; // one of the two
  optional<secure_stream> secure_{};
};

template <typename Dialer, typename Tls> class tls_dialer;

namespace detail {
/** @brief One connection of a `tls_dialer`. */
template <typename Dialer, typename Tls> class tls_dial {
  using reactor_type = typename Dialer::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using stream = maybe_tls_stream<typename Dialer::stream, typename Tls::session_type>;
  using secure_stream = tls_stream<typename Dialer::stream, typename Tls::session_type>;
  using handler_type = inplace_function<void(result<stream>), RELOCO_IO_HANDLER_CAPACITY>;

public:
  tls_dial(const reactor_type &r RELOCO_LIFETIMEBOUND, const tls_dialer<Dialer, Tls> &d RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), tls_(d.tls_), alloc_(d.alloc_), refuse_(r), dial_(r, d.dialer()), handshake_(r) {}
  tls_dial(const tls_dial &) = delete;
  tls_dial &operator=(const tls_dial &) = delete;
  ~tls_dial() = default;

  template <typename Handler>
  void start(string_view scheme, string_view host, std::uint16_t port,
             Handler handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    handler_ = std::move(handler);
    cancel_ = std::addressof(cancel);
    session_ = nullopt;
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an operation does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one; tls_ is the dialer's, which outlives this") {
      const pinned_self<tls_dial> self(this);
      if (scheme.eq_ignore_ascii_case(string_view("https"))) {
        auto session = tls_->client_session(host);
        if (!session) {
          refuse_.start(reloco::unexpected(session.error()),
                        [self](result<void> r) noexcept { self->fail(r.error()); });
          return;
        }
        session_.emplace(std::move(*session));
        scheme = string_view("http");
      }
      dial_.start(
          scheme, host, port, [self](result<typename Dialer::stream> s) noexcept { self->connected(std::move(s)); },
          cancel);
    }
  }

private:
  void connected(result<typename Dialer::stream> &&s) noexcept {
    if (!s) {
      fail(s.error());
      return;
    }
    if (!session_.has_value()) {
      end(stream(std::move(*s)));
      return;
    }
    RELOCO_UNSAFE("as in start(); reactor_ is the constructor's and cancel_ start()'s, which outlive this") {
      auto made =
          secure_stream::try_create(*reactor_, std::move(*s), std::move(*session_), tls_stream_options{}, alloc_);
      if (!made) {
        fail(made.error());
        return;
      }
      secure_.emplace(std::move(*made));
      const pinned_self<tls_dial> self(this);
      secure_->start_handshake(handshake_, [self](result<void> r) noexcept { self->agreed(r); }, *cancel_);
    }
  }
  void agreed(result<void> r) noexcept {
    optional<secure_stream> s = std::exchange(secure_, nullopt);
    if (r) {
      end(stream(std::move(*s)));
    } else {
      fail(r.error());
    }
  }
  // Nothing of *this is touched after the handler is called.
  void end(stream s) noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(result<stream>(std::move(s)));
  }
  void fail(error e) noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(result<stream>(reloco::unexpected(e)));
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const Tls> tls_;
  allocator_ref alloc_;
  value_ptr<const cancel_signal> cancel_{};
  handler_type handler_{};
  optional<typename Tls::session_type> session_{};
  optional<secure_stream> secure_{};
  post_operation<reactor_type> refuse_;
  typename Dialer::operation dial_;
  typename secure_stream::handshake_operation handshake_; // destroyed before secure_
};
} // namespace detail

/**
 * @brief Connects an `http_client` with @p Dialer, such as a `tcp_dialer`, and for `https` agrees on TLS with settings
 * of @p Tls, such as `openssl_tls`. It borrows both. @p Dialer is asked for an `http` connection in either case.
 * The buffers of TLS are from the allocator.
 */
template <typename Dialer, typename Tls> class RELOCO_POINTER tls_dialer {
public:
  using reactor_type = typename Dialer::reactor_type;
  using stream = maybe_tls_stream<typename Dialer::stream, typename Tls::session_type>;
  using cancel_signal = typename reactor_type::cancel_signal;

  tls_dialer(const Dialer &dialer RELOCO_LIFETIMEBOUND, const Tls &tls RELOCO_LIFETIMEBOUND,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : dialer_(std::addressof(dialer)), tls_(std::addressof(tls)), alloc_(alloc) {}

  using operation = detail::tls_dial<Dialer, Tls>;

private:
  friend operation;
  [[nodiscard]] const Dialer &dialer() const noexcept {
    RELOCO_UNSAFE("the constructor's dialer, which outlives this") { return *dialer_; }
  }
  value_ptr<const Dialer> dialer_;
  value_ptr<const Tls> tls_;
  allocator_ref alloc_;
};

} // namespace reloco::io

namespace reloco {
template <typename Transport, typename Session>
struct RELOCO_UNSAFE("one of two streams, whose const functions may be called from any thread of the reactor")
    is_sync<io::maybe_tls_stream<Transport, Session>> : is_sync<typename Transport::reactor_type> {};
template <typename Dialer, typename Tls>
struct RELOCO_UNSAFE("its parts are Send, and its borrows are of what is Sync")
    is_send<io::detail::tls_dial<Dialer, Tls>> : is_sync<typename Dialer::reactor_type> {};
template <typename Dialer, typename Tls>
struct RELOCO_UNSAFE("borrows of a dialer and of TLS settings, both Sync")
    is_sync<io::tls_dialer<Dialer, Tls>> : is_sync<typename Dialer::reactor_type> {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_SOCKETS

namespace reloco::io {

/** @brief The connection that `serve_https` gives its handler. @p Socket is that of the listener. */
template <typename Reactor, typename Tls, typename Socket = reloco::net::tcp_stream>
using https_connection_of =
    http_server_connection<tls_stream<socket_stream<Reactor, Socket>, typename Tls::session_type>>;

namespace detail {
template <typename Reactor, typename Socket, typename Tls, typename Handler>
reloco::task<void, !handlers_cross_threads<Reactor>>
serve_https_socket(const Reactor &r, const Socket &socket, const Tls &tls, const http_server_options &options,
                   const Handler &handler, server_signals<Reactor> signals, allocator_ref alloc) {
  using transport = socket_stream<Reactor, Socket>;
  using stream_type = tls_stream<transport, typename Tls::session_type>;
  auto session = tls.server_session();
  if (!session) {
    co_await result<void>(reloco::unexpected(session.error()));
  }
  const auto stream = stream_type::try_create(r, transport(socket), std::move(*session), tls_stream_options{}, alloc);
  if (!stream) {
    co_await result<void>(reloco::unexpected(stream.error()));
  }
  if (options.progress.has_value()) {
    co_await co_await with_timeout(
        r, *options.progress, [&r, &stream](const auto &late) noexcept { return async_handshake(r, *stream, late); },
        signals.stop());
  } else {
    co_await co_await async_handshake(r, *stream, signals.stop());
  }
  co_await co_await run_http_session(r, *stream, options, handler, signals, alloc);
}

template <typename Reactor, typename Peer, typename Tls, typename Handler>
reloco::task<void, !handlers_cross_threads<Reactor>>
serve_https_connection(const Reactor &r, Peer peer, const Tls &tls, const http_server_options &options,
                       const Handler &handler, server_signals<Reactor> signals, allocator_ref alloc) {
  if constexpr (std::is_same_v<Peer, reloco::net::tcp_connection>) {
    (void)peer.stream.set_nodelay(true); // responses are written whole
    co_await co_await serve_https_socket(r, peer.stream, tls, options, handler, signals, alloc);
  } else {
    co_await co_await serve_https_socket(r, peer, tls, options, handler, signals, alloc);
  }
}
} // namespace detail

/** @brief `serve_http` with TLS: @p tls has the server's certificate, for one an `openssl_tls::server`. A client gets
 * `options.progress` for its handshake. */
template <typename Reactor, typename Listener, typename Tls, typename Handler>
reloco::task<void> serve_https(const Reactor &r, const Listener &on, const Tls &tls, http_server_options options,
                               const Handler &handler, const typename Reactor::cancel_signal &shutdown,
                               allocator_ref alloc = default_allocator()) {
  co_await co_await serve(
      r, on, options.connections,
      [&r, &tls, &options, &handler, alloc](auto peer, server_signals<Reactor> signals)
          -> reloco::task<void, !handlers_cross_threads<Reactor>> { // serve() keeps this lambda as long as its tasks
        co_await co_await detail::serve_https_connection(r, std::move(peer), tls, options, handler, signals, alloc);
      },
      shutdown);
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_SOCKETS
