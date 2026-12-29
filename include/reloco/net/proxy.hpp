// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file proxy.hpp
 * @brief Asking a proxy for a connection to somewhere else: SOCKS5 (RFC 1928, 1929), and `CONNECT` of HTTP (RFC 9110,
 * 9.3.6). What to send and what to wait for, on any connection; `io/proxy.hpp` does it on a reactor.
 *
 * @code
 * reloco::array<std::byte, 600> memory;                                    // for names up to 255 bytes
 * net::socks5_handshake ask(memory, {"proxy.example.org", 1080}, "example.org", 443);
 * std::size_t received = 0;
 * for (;;) {
 *   auto next = ask.next(received);                                         // result: why the proxy refused
 *   if (!next) return next.error();
 *   received = 0;
 *   if (next->what == net::proxy_action::ready) break;                      // now it is a connection to example.org
 *   if (next->what == net::proxy_action::send) write_all(next->bytes);
 *   else received = read_some(next->bytes);                                  // 0 if the proxy hung up
 * }
 * @endcode
 *
 * - The proxy looks the name up, so that nobody else learns it.
 * - Nothing after the proxy's answer is read, so any protocol may follow.
 * - A name and password, or a `Basic` header, go to the proxy as they are: anybody on the way can read them.
 *
 * Errors: `permission_denied` (not without the right password, or not at all), `connection_refused`,
 * `host_unreachable`, `network_unreachable`, `timed_out` as the proxy says, `connection_reset` if it hangs up,
 * `protocol_error` if it is no such proxy, `invalid_argument` for a name that cannot be, `capacity_exceeded`.
 */

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../secure_wipe.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "address.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::net {

/** @brief What to do next. */
struct RELOCO_POINTER proxy_action {
  enum kind : std::uint8_t {
    send,    ///< All of `bytes`.
    receive, ///< At least one byte, into `bytes`.
    ready,   ///< The connection is there.
  };
  kind what{ready};
  span<std::byte> bytes{};
};

class socks5_handshake;
class http_tunnel_handshake;

/** @brief Where a SOCKS5 proxy is, and who one is there; without a user nobody in particular. */
struct RELOCO_POINTER socks5_proxy {
  string_view host{};
  std::uint16_t port{1080};
  string_view user{};
  string_view password{};
  using handshake = socks5_handshake;
};
/** @brief Where an HTTP proxy is. Many allow only connections to port 443. */
struct RELOCO_POINTER http_proxy {
  string_view host{};
  std::uint16_t port{8080};
  string_view authorization{}; ///< Of the `Proxy-Authorization` header, as `http::write_basic` writes it.
  using handshake = http_tunnel_handshake;
};

namespace detail {
[[nodiscard]] constexpr string_view without_brackets(string_view host RELOCO_LIFETIMEBOUND) noexcept {
  return host.size() > 2 && host[0] == '[' && host[host.size() - 1] == ']' ? host.substr(1, host.size() - 2) : host;
}
/** @brief Fills a message from the front. */
class RELOCO_POINTER proxy_message {
public:
  explicit proxy_message(span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept : memory_(memory) {}
  void put(span<const std::byte> bytes) noexcept {
    if (size_ <= memory_.size() && bytes.size() <= memory_.size() - size_) {
      memory_.subspan(size_, bytes.size()).copy_from(bytes);
      size_ += bytes.size();
    } else {
      size_ = memory_.size() + 1;
    }
  }
  void put(string_view text) noexcept { put(text.as_bytes()); }
  void byte(std::size_t value) noexcept {
    const array<std::byte, 1> one{static_cast<std::byte>(value & 0xFFU)};
    put(one.as_span());
  }
  void octets(span<const std::uint8_t> values) noexcept {
    for (const std::uint8_t v : values) {
      byte(v);
    }
  }
  [[nodiscard]] result<proxy_action> finish() const noexcept {
    if (size_ > memory_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return proxy_action{proxy_action::send, memory_.first(size_)};
  }

private:
  span<std::byte> memory_;
  std::size_t size_{0};
};
} // namespace detail

/** @brief Asks a SOCKS5 proxy; see the file comment. It borrows all that it is given. */
class RELOCO_POINTER socks5_handshake {
public:
  /** @brief 262 bytes of @p memory are always enough without a user, 513 with one. */
  socks5_handshake(span<std::byte> memory RELOCO_LIFETIMEBOUND, const socks5_proxy &proxy,
                   string_view host RELOCO_LIFETIMEBOUND, std::uint16_t port) noexcept
      : memory_(memory), user_(proxy.user), password_(proxy.password), host_(detail::without_brackets(host)),
        port_(port) {}

  /** @brief The next thing to do. @p received is how many bytes came, if the last was `receive`. Do not go on after an
   * error. */
  [[nodiscard]] result<proxy_action> next(std::size_t received = 0) noexcept {
    if (wanted_ != 0) {
      if (received == 0 || received > wanted_ - got_) {
        return reloco::unexpected(received == 0 ? error::connection_reset : error::invalid_argument);
      }
      got_ += received;
      if (got_ < wanted_) {
        return proxy_action{proxy_action::receive, memory_.subspan(got_, wanted_ - got_)};
      }
    }
    switch (at_) {
    case state::begin: {
      if (host_.empty() || host_.size() > 255 || user_.size() > 255 || password_.size() > 255) {
        return reloco::unexpected(error::invalid_argument);
      }
      detail::proxy_message m(memory_);
      m.byte(5);
      m.byte(user_.empty() ? 1 : 2);
      m.byte(0); // nobody in particular
      if (!user_.empty()) {
        m.byte(2); // a name and a password
      }
      at_ = state::greeted;
      return m.finish();
    }
    case state::greeted:
      at_ = state::method;
      return want(2);
    case state::method: {
      const unsigned method = at(1);
      if (at(0) != 5 || (method != 0 && method != 0xFF && (method != 2 || user_.empty()))) {
        return reloco::unexpected(error::protocol_error);
      }
      if (method == 0xFF) {
        return reloco::unexpected(error::permission_denied);
      }
      return method == 2 ? login() : ask();
    }
    case state::sent_login:
      secure_wipe(memory_);
      at_ = state::login;
      return want(2);
    case state::login:
      if (at(0) != 1 || at(1) != 0) {
        return reloco::unexpected(at(0) != 1 ? error::protocol_error : error::permission_denied);
      }
      return ask();
    case state::asked:
      at_ = state::reply;
      return want(5);
    case state::reply: {
      if (at(0) != 5) {
        return reloco::unexpected(error::protocol_error);
      }
      if (at(1) != 0) {
        return reloco::unexpected(reason(at(1)));
      }
      // The address that the proxy uses itself, of no interest here.
      const unsigned type = at(3);
      if (type != 1 && type != 3 && type != 4) {
        return reloco::unexpected(error::protocol_error);
      }
      at_ = state::address;
      return want(type == 1 ? 4 + 1 : type == 4 ? 16 + 1 : at(4) + 2);
    }
    case state::address:
    case state::ready:
      wanted_ = 0;
      at_ = state::ready;
      return proxy_action{};
    }
    return reloco::unexpected(error::invalid_state);
  }

private:
  enum class state : std::uint8_t { begin, greeted, method, sent_login, login, asked, reply, address, ready };

  [[nodiscard]] unsigned at(std::size_t i) const noexcept { return std::to_integer<unsigned>(memory_[i]); }
  [[nodiscard]] result<proxy_action> want(std::size_t n) noexcept {
    if (n > memory_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    wanted_ = n;
    got_ = 0;
    return proxy_action{proxy_action::receive, memory_.first(n)};
  }
  [[nodiscard]] result<proxy_action> login() noexcept {
    wanted_ = 0;
    at_ = state::sent_login;
    detail::proxy_message m(memory_);
    m.byte(1);
    m.byte(user_.size());
    m.put(user_);
    m.byte(password_.size());
    m.put(password_);
    return m.finish();
  }
  [[nodiscard]] result<proxy_action> ask() noexcept {
    wanted_ = 0;
    at_ = state::asked;
    detail::proxy_message m(memory_);
    m.byte(5);
    m.byte(1); // connect
    m.byte(0);
    if (const auto v4 = ipv4_address::parse(host_)) {
      m.byte(1);
      m.octets(v4->octets().as_span());
    } else if (const auto v6 = ipv6_address::parse(host_)) {
      m.byte(4);
      m.octets(v6->octets().as_span());
    } else {
      m.byte(3);
      m.byte(host_.size());
      m.put(host_);
    }
    m.byte(port_ >> 8U);
    m.byte(port_);
    return m.finish();
  }
  [[nodiscard]] static error reason(unsigned code) noexcept {
    switch (code) {
    case 2:
      return error::permission_denied;
    case 3:
      return error::network_unreachable;
    case 4:
      return error::host_unreachable;
    case 5:
      return error::connection_refused;
    case 6:
      return error::timed_out;
    case 7:
      return error::unsupported_operation;
    case 8:
      return error::address_family_not_supported;
    default:
      return error::io_error;
    }
  }

  span<std::byte> memory_;
  string_view user_;
  string_view password_;
  string_view host_;
  std::uint16_t port_;
  state at_{state::begin};
  std::size_t wanted_{0};
  std::size_t got_{0};
};

/** @brief Asks an HTTP proxy for a tunnel; see the file comment. It borrows all that it is given. */
class RELOCO_POINTER http_tunnel_handshake {
public:
  /** @brief The most bytes of an answer. */
  static constexpr std::size_t max_answer = std::size_t{16} * 1024;

  /** @brief Of @p memory, twice the name's length, that of the authorization, and 80 are always enough. */
  http_tunnel_handshake(span<std::byte> memory RELOCO_LIFETIMEBOUND, const http_proxy &proxy,
                        string_view host RELOCO_LIFETIMEBOUND, std::uint16_t port) noexcept
      : memory_(memory), authorization_(proxy.authorization), host_(detail::without_brackets(host)), port_(port) {}

  /** @brief As `socks5_handshake::next`. */
  [[nodiscard]] result<proxy_action> next(std::size_t received = 0) noexcept {
    switch (at_) {
    case state::begin:
      at_ = state::asked;
      return ask();
    case state::asked:
      secure_wipe(memory_);
      at_ = state::answer;
      return want();
    case state::answer:
      if (received == 0 || received > 4U - ending_) {
        return reloco::unexpected(received == 0 ? error::connection_reset : error::invalid_argument);
      }
      for (const std::byte b : memory_.first(received)) {
        if (!take(std::to_integer<char>(b))) {
          return reloco::unexpected(error::protocol_error);
        }
      }
      if (ending_ != 4) {
        return size_ >= max_answer ? result<proxy_action>(reloco::unexpected(error::message_too_large)) : want();
      }
      if (size_ < 16 || status_ < 200 || status_ > 299) {
        return reloco::unexpected(size_ < 16                         ? error::protocol_error
                                  : status_ == 407 || status_ == 403 ? error::permission_denied
                                  : status_ == 504                   ? error::timed_out
                                                                     : error::connection_refused);
      }
      at_ = state::ready;
      return proxy_action{};
    case state::ready:
      return proxy_action{};
    }
    return reloco::unexpected(error::invalid_state);
  }
  /** @brief The status that the proxy answered with; 0 before that. After 407, `authorization` was missing or wrong. */
  [[nodiscard]] unsigned status() const noexcept { return status_; }

private:
  enum class state : std::uint8_t { begin, asked, answer, ready };

  [[nodiscard]] result<proxy_action> ask() const noexcept {
    for (const char c : host_) {
      if (c <= ' ' || c > '~' || c == '/' || c == '@' || c == '?' || c == '#') {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    for (const char c : authorization_) {
      if (c < ' ' || c > '~') {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    if (host_.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    detail::proxy_message m(memory_);
    m.put("CONNECT ");
    authority(m);
    m.put(" HTTP/1.1\r\nHost: ");
    authority(m);
    if (!authorization_.empty()) {
      m.put("\r\nProxy-Authorization: ");
      m.put(authorization_);
    }
    m.put("\r\n\r\n");
    return m.finish();
  }
  void authority(detail::proxy_message &m) const noexcept {
    const bool v6 = host_.find(':') != string_view::npos;
    m.put(v6 ? string_view("[") : string_view());
    m.put(host_);
    m.put(v6 ? string_view("]:") : string_view(":"));
    bool begun = false;
    for (unsigned unit = 10000; unit != 0; unit /= 10U) {
      const unsigned digit = port_ / unit % 10U;
      begun = begun || digit != 0 || unit == 1;
      if (begun) {
        m.byte('0' + digit);
      }
    }
  }
  /** @brief Only what the end of the head still needs, so that nothing behind it is read. */
  [[nodiscard]] result<proxy_action> want() const noexcept {
    if (memory_.size() < 4) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return proxy_action{proxy_action::receive, memory_.first(4U - ending_)};
  }
  /** @brief "HTTP/1.1 200", and then up to an empty line. */
  [[nodiscard]] bool take(char c) noexcept {
    constexpr string_view shape = "HTTP/1.x ddd";
    if (size_ < shape.size()) {
      const char s = shape[size_];
      const bool digit = c >= '0' && c <= '9';
      if (s == 'x' || s == 'd' ? !digit : c != s) {
        return false;
      }
      status_ = s == 'd' ? status_ * 10U + static_cast<unsigned>(c - '0') : status_;
    }
    ++size_;
    const char wanted = ending_ % 2U == 0 ? '\r' : '\n';
    ending_ = c == wanted ? ending_ + 1U : c == '\r' ? 1U : 0U;
    return true;
  }

  span<std::byte> memory_;
  string_view authorization_;
  string_view host_;
  std::uint16_t port_;
  state at_{state::begin};
  unsigned status_{0};
  unsigned ending_{0}; // how much of "\r\n\r\n" there was
  std::size_t size_{0};
};

} // namespace reloco::net
