// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file io/proxy.hpp
 * @brief `http_client` through a proxy: SOCKS5, or `CONNECT` of an HTTP proxy (`net/proxy.hpp`).
 *
 * @code
 * const io::tcp_dialer<io::reactor> tcp(r, pool);
 * const io::proxy_dialer proxy(tcp, reloco::net::socks5_proxy{"localhost", 9050});
 * const io::tls_dialer dialer(proxy, tls);                          // https.hpp; TLS is with the server, not the proxy
 * const io::http_client client(r, dialer);
 *
 * // An HTTP proxy that wants a password
 * auto login = http::write_basic(room, {"ann", password});          // http_auth.hpp; result<string_view>
 * const io::proxy_dialer office(tcp, reloco::net::http_proxy{"proxy.example.org", 3128, *login});
 * @endcode
 *
 * For `http` URLs as well, an HTTP proxy is asked for a tunnel; some allow that only to port 443. Proxies can be behind
 * each other: a `proxy_dialer` is a dialer that another one can use.
 */

#include "../net/proxy.hpp"
#include "../string.hpp"
#include "http_client.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace reloco::io {

template <typename Dialer, typename Proxy> class proxy_dialer;

namespace detail {
/** @brief One connection of a `proxy_dialer`. */
template <typename Dialer, typename Proxy> class proxy_dial {
  using reactor_type = typename Dialer::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using stream = typename Dialer::stream;
  using handler_type = inplace_function<void(result<stream>), RELOCO_IO_HANDLER_CAPACITY>;

public:
  proxy_dial(const reactor_type &r RELOCO_LIFETIMEBOUND,
             const proxy_dialer<Dialer, Proxy> &d RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), dialer_(std::addressof(d)), host_(d.alloc_), refuse_(r), dial_(r, d.dialer()) {}
  proxy_dial(const proxy_dial &) = delete;
  proxy_dial &operator=(const proxy_dial &) = delete;
  ~proxy_dial() = default;

  template <typename Handler>
  void start(string_view scheme, string_view host, std::uint16_t port,
             Handler handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    handler_ = std::move(handler);
    cancel_ = std::addressof(cancel);
    ask_ = nullopt;
    const bool known = scheme.eq_ignore_ascii_case(string_view("http"));
    const result<void> named =
        known ? host_.try_assign(host) : result<void>(reloco::unexpected(error::protocol_not_supported));
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an operation does not move, and what holds its handlers dies with it, so they never run on a dead "
                  "one; dialer_ is the constructor's, which outlives this") {
      const pinned_self<proxy_dial> self(this);
      if (!named) {
        refuse_.start(reloco::unexpected(named.error()), [self](result<void> r) noexcept { self->fail(r.error()); });
        return;
      }
      ask_.emplace(memory_.as_span(), dialer_->proxy(), host_.view(), port);
      dial_.start(
          scheme, dialer_->proxy().host, dialer_->proxy().port,
          [self](result<stream> s) noexcept { self->connected(std::move(s)); }, cancel);
    }
  }

private:
  void connected(result<stream> &&s) noexcept {
    if (!s) {
      fail(s.error());
      return;
    }
    stream_.emplace(std::move(*s));
    RELOCO_UNSAFE("reactor_ is the constructor's, which outlives this") {
      read_.emplace(*reactor_);
      write_.emplace(*reactor_);
    }
    go_on(std::size_t{0});
  }
  void go_on(result<std::size_t> moved) noexcept {
    if (!moved) {
      fail(moved.error());
      return;
    }
    const auto next = ask_->next(*moved);
    if (!next) {
      fail(next.error());
      return;
    }
    RELOCO_UNSAFE("as in start(); cancel_ is the signal that it captured, which outlives this, and stream_ is there "
                  "until the handler is called") {
      const pinned_self<proxy_dial> self(this);
      switch (next->what) {
      case reloco::net::proxy_action::send:
        async_write(
            *write_, *stream_, next->bytes, [self](result<std::size_t> n) noexcept { self->sent(n); }, *cancel_);
        break;
      case reloco::net::proxy_action::receive:
        async_read_some(
            *read_, *stream_, next->bytes, [self](result<std::size_t> n) noexcept { self->go_on(n); }, *cancel_);
        break;
      case reloco::net::proxy_action::ready:
        end();
        break;
      }
    }
  }
  void sent(result<std::size_t> n) noexcept { go_on(n ? result<std::size_t>(std::size_t{0}) : n); }

  /** @brief Ends the operations, of which one may be calling this from its handler. */
  void drop() noexcept {
    read_ = nullopt;
    write_ = nullopt;
  }
  // Nothing of *this is touched after the handler is called.
  void end() noexcept {
    drop();
    optional<stream> s = std::exchange(stream_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(result<stream>(std::move(*s)));
  }
  void fail(error e) noexcept {
    drop();
    stream_ = nullopt;
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(result<stream>(reloco::unexpected(e)));
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const proxy_dialer<Dialer, Proxy>> dialer_;
  value_ptr<const cancel_signal> cancel_{};
  handler_type handler_{};
  string host_;
  array<std::byte, 1024> memory_{};
  optional<typename Proxy::handshake> ask_{};
  optional<stream> stream_{};
  post_operation<reactor_type> refuse_;
  typename Dialer::operation dial_;
  // Destroyed before stream_, and before it is given away: they stay registered for its descriptor until then.
  optional<stream_read_some_operation<stream>> read_{};
  optional<stream_write_operation<stream>> write_{};
};
} // namespace detail

/**
 * @brief Connects through @p Proxy, a `net::socks5_proxy` or `net::http_proxy`, to which @p Dialer connects. It borrows
 * the dialer, and the texts of the proxy.
 */
template <typename Dialer, typename Proxy> class RELOCO_POINTER proxy_dialer {
public:
  using reactor_type = typename Dialer::reactor_type;
  using stream = typename Dialer::stream;
  using cancel_signal = typename reactor_type::cancel_signal;
  using operation = detail::proxy_dial<Dialer, Proxy>;

  proxy_dialer(const Dialer &dialer RELOCO_LIFETIMEBOUND, Proxy proxy RELOCO_LIFETIMEBOUND,
               allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : dialer_(std::addressof(dialer)), proxy_(proxy), alloc_(alloc) {}

private:
  friend operation;
  [[nodiscard]] const Dialer &dialer() const noexcept {
    RELOCO_UNSAFE("the constructor's dialer, which outlives this") { return *dialer_; }
  }
  [[nodiscard]] const Proxy &proxy() const noexcept RELOCO_LIFETIMEBOUND { return proxy_; }
  value_ptr<const Dialer> dialer_;
  Proxy proxy_;
  allocator_ref alloc_;
};

} // namespace reloco::io

namespace reloco {
template <typename Dialer, typename Proxy>
struct RELOCO_UNSAFE("its parts are Send, and its borrows are of what is Sync")
    is_send<io::detail::proxy_dial<Dialer, Proxy>> : is_sync<typename Dialer::reactor_type> {};
template <typename Dialer, typename Proxy>
struct RELOCO_UNSAFE("borrows of a dialer, which is Sync, and of texts that nobody changes")
    is_sync<io::proxy_dialer<Dialer, Proxy>> : is_sync<typename Dialer::reactor_type> {};
} // namespace reloco
