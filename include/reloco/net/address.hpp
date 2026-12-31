// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file address.hpp
 * @brief `ipv4_address`, `ipv6_address` and `socket_address` (Rust's `Ipv4Addr`, `Ipv6Addr`, `SocketAddr`): plain
 * values, with their text forms. Needs no operating system, so kernels and boards can use it too.
 *
 * `posix/socket.hpp` and `windows/socket.hpp` use these types under their own names as well.
 */

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../string.hpp"
#include "../string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::net {

namespace detail {

/** @brief Dotted decimal, as `inet_pton` takes it: four numbers up to 255, without leading zeros. */
[[nodiscard]] inline result<array<std::uint8_t, 4>> parse_ipv4(string_view text) noexcept {
  array<std::uint8_t, 4> out{};
  std::size_t at = 0;
  for (std::size_t i = 0; i < out.size(); ++i) {
    if (i != 0 && (at == text.size() || text[at++] != '.')) {
      return reloco::unexpected(error::invalid_argument);
    }
    unsigned value = 0;
    const std::size_t first = at;
    for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at) {
      value = value * 10U + static_cast<unsigned>(text[at] - '0');
      if (value > 255U || (at != first && text[first] == '0')) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    if (at == first) {
      return reloco::unexpected(error::invalid_argument);
    }
    out[i] = static_cast<std::uint8_t>(value);
  }
  if (at != text.size()) {
    return reloco::unexpected(error::invalid_argument);
  }
  return out;
}

[[nodiscard]] constexpr int hex_digit(char c) noexcept {
  return c >= '0' && c <= '9'   ? c - '0'
         : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                : -1;
}

/** @brief The forms of RFC 4291, section 2.2, as `inet_pton` takes them. */
[[nodiscard]] inline result<array<std::uint8_t, 16>> parse_ipv6(string_view text) noexcept {
  array<std::uint8_t, 16> out{};
  std::size_t filled = 0;           // bytes of out
  std::size_t gap = out.size() + 1; // where "::" was
  std::size_t at = 0;
  if (text.starts_with("::")) {
    gap = 0;
    at = 2;
  }
  while (at < text.size()) {
    const string_view rest = text.substr(at);
    if (rest.find('.') != string_view::npos && rest.find(':') == string_view::npos) { // the last 32 bits as IPv4
      const auto tail = parse_ipv4(rest);
      if (!tail || filled + tail->size() > out.size()) {
        return reloco::unexpected(error::invalid_argument);
      }
      for (const std::uint8_t b : *tail) {
        out[filled++] = b;
      }
      break;
    }
    unsigned group = 0;
    std::size_t digits = 0;
    for (; at < text.size() && hex_digit(text[at]) >= 0; ++at, ++digits) {
      group = group * 16U + static_cast<unsigned>(hex_digit(text[at]));
      if (digits == 4) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    if (digits == 0 || filled == out.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    out[filled++] = static_cast<std::uint8_t>(group >> 8U);
    out[filled++] = static_cast<std::uint8_t>(group & 0xFFU);
    if (at == text.size()) {
      break;
    }
    if (text[at++] != ':' || at == text.size()) { // a single ':' at the end
      return reloco::unexpected(error::invalid_argument);
    }
    if (text[at] == ':') {
      if (gap <= out.size()) {
        return reloco::unexpected(error::invalid_argument);
      }
      gap = filled;
      ++at;
    }
  }
  if (gap > out.size()) {
    return filled == out.size() ? result<array<std::uint8_t, 16>>(out) : reloco::unexpected(error::invalid_argument);
  }
  if (filled == out.size()) { // "::" stands for at least one group
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t tail = filled - gap;
  for (std::size_t i = 1; i <= tail; ++i) {
    out[out.size() - i] = out[filled - i];
    out[filled - i] = 0;
  }
  return out;
}

/** @brief Text of an address as it is put together: the longest is 45 characters. */
class address_text {
public:
  constexpr void put(char c) noexcept { text_[size_++] = c; }
  constexpr void put_decimal(unsigned value) noexcept {
    if (value >= 100U) {
      put(static_cast<char>('0' + value / 100U));
    }
    if (value >= 10U) {
      put(static_cast<char>('0' + value / 10U % 10U));
    }
    put(static_cast<char>('0' + value % 10U));
  }
  constexpr void put_hex(unsigned value) noexcept {
    bool begun = false;
    for (unsigned shift = 16; shift != 0;) {
      shift -= 4;
      const unsigned digit = (value >> shift) & 0xFU;
      if (begun || digit != 0 || shift == 0) {
        put(static_cast<char>(digit < 10U ? '0' + digit : 'a' + (digit - 10U)));
        begun = true;
      }
    }
  }
  [[nodiscard]] result<string> finish() const noexcept {
    return string::try_create(string_view(span<const char>(text_).first(size_)));
  }

private:
  array<char, 48> text_{};
  std::size_t size_{0};
};

[[nodiscard]] inline result<string> format_ipv4(const array<std::uint8_t, 4> &octets) noexcept {
  address_text text;
  for (std::size_t i = 0; i < octets.size(); ++i) {
    if (i != 0) {
      text.put('.');
    }
    text.put_decimal(octets[i]);
  }
  return text.finish();
}

/** @brief The form of RFC 5952: lower case, and "::" for the longest run of zero groups, the first if there are
 * several. */
[[nodiscard]] inline result<string> format_ipv6(const array<std::uint8_t, 16> &octets) noexcept {
  constexpr std::size_t groups = 8;
  const auto group = [&octets](std::size_t i) noexcept {
    return static_cast<unsigned>(octets[2 * i]) << 8U | octets[2 * i + 1];
  };
  std::size_t best = groups;
  std::size_t best_length = 1; // a single zero group is written out
  for (std::size_t i = 0; i < groups;) {
    std::size_t end = i;
    while (end < groups && group(end) == 0) {
      ++end;
    }
    if (end - i > best_length) {
      best = i;
      best_length = end - i;
    }
    i = end + 1;
  }
  address_text text;
  const bool holds_ipv4 = best == 0 && (best_length == 6 || (best_length == 5 && group(5) == 0xFFFFU));
  for (std::size_t i = 0; i < groups; ++i) {
    if (i == best) {
      text.put(':');
      i += best_length - 1;
      if (i == groups - 1) {
        text.put(':');
      }
      continue;
    }
    if (i != 0) {
      text.put(':');
    }
    if (i == 6 && holds_ipv4) {
      for (std::size_t b = 12; b < octets.size(); ++b) {
        if (b != 12) {
          text.put('.');
        }
        text.put_decimal(octets[b]);
      }
      break;
    }
    text.put_hex(group(i));
  }
  return text.finish();
}

} // namespace detail

/** @brief An IPv4 address, matching Rust's `Ipv4Addr`. */
class ipv4_address {
public:
  constexpr ipv4_address(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) noexcept
      : octets_{{a, b, c, d}} {}
  constexpr explicit ipv4_address(const array<std::uint8_t, 4> &octets) noexcept : octets_(octets) {}

  /** @brief 0.0.0.0: every address of this machine, for binding. */
  [[nodiscard]] static constexpr ipv4_address any() noexcept { return {0, 0, 0, 0}; }
  /** @brief 127.0.0.1. */
  [[nodiscard]] static constexpr ipv4_address loopback() noexcept { return {127, 0, 0, 1}; }
  /** @brief From dotted decimal, such as "192.0.2.1". */
  [[nodiscard]] static result<ipv4_address> parse(string_view text) noexcept {
    const auto octets = detail::parse_ipv4(text);
    if (!octets) {
      return reloco::unexpected(octets.error());
    }
    return ipv4_address(*octets);
  }

  /** @brief The bytes in the order they are written. */
  [[nodiscard]] constexpr const array<std::uint8_t, 4> &octets() const noexcept RELOCO_LIFETIMEBOUND { return octets_; }
  [[nodiscard]] result<string> try_to_string() const noexcept { return detail::format_ipv4(octets_); }

  [[nodiscard]] friend constexpr bool operator==(const ipv4_address &a, const ipv4_address &b) noexcept {
    return a.octets_ == b.octets_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const ipv4_address &a, const ipv4_address &b) noexcept {
    return !(a == b);
  }

private:
  array<std::uint8_t, 4> octets_;
};

/** @brief An IPv6 address, matching Rust's `Ipv6Addr`. */
class ipv6_address {
public:
  constexpr explicit ipv6_address(const array<std::uint8_t, 16> &octets) noexcept : octets_(octets) {}

  /** @brief `::`: every address of this machine, for binding. */
  [[nodiscard]] static constexpr ipv6_address any() noexcept { return ipv6_address(array<std::uint8_t, 16>{}); }
  /** @brief `::1`. */
  [[nodiscard]] static constexpr ipv6_address loopback() noexcept {
    return ipv6_address(array<std::uint8_t, 16>{{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}});
  }
  /** @brief From text such as "2001:db8::1", without brackets or a zone. */
  [[nodiscard]] static result<ipv6_address> parse(string_view text) noexcept {
    const auto octets = detail::parse_ipv6(text);
    if (!octets) {
      return reloco::unexpected(octets.error());
    }
    return ipv6_address(*octets);
  }

  /** @brief The bytes in the order they are written. */
  [[nodiscard]] constexpr const array<std::uint8_t, 16> &octets() const noexcept RELOCO_LIFETIMEBOUND {
    return octets_;
  }
  [[nodiscard]] result<string> try_to_string() const noexcept { return detail::format_ipv6(octets_); }

  [[nodiscard]] friend constexpr bool operator==(const ipv6_address &a, const ipv6_address &b) noexcept {
    return a.octets_ == b.octets_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const ipv6_address &a, const ipv6_address &b) noexcept {
    return !(a == b);
  }

private:
  array<std::uint8_t, 16> octets_;
};

/** @brief An IP address and a port, matching Rust's `SocketAddr`. */
class socket_address {
public:
  constexpr socket_address(const ipv4_address &ip, std::uint16_t port) noexcept : v4_(ip), port_(port) {}
  /** @brief @p scope is the interface index, which link-local addresses need. */
  constexpr socket_address(const ipv6_address &ip, std::uint16_t port, std::uint32_t scope = 0) noexcept
      : v6_(ip), scope_(scope), port_(port), is_v6_(true) {}

  /** @brief From text such as "192.0.2.1:80" or "[2001:db8::1]:80". */
  [[nodiscard]] static result<socket_address> parse(string_view text) noexcept {
    const std::size_t colon = text.rfind(':');
    if (colon == string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    const result<std::uint16_t> port = text.substr(colon + 1).try_parse<std::uint16_t>();
    if (!port) {
      return reloco::unexpected(error::invalid_argument);
    }
    const string_view host = text.substr(0, colon);
    if (host.starts_with('[') && host.ends_with(']') && host.size() > 2) {
      const result<ipv6_address> ip = ipv6_address::parse(host.substr(1, host.size() - 2));
      if (!ip) {
        return reloco::unexpected(ip.error());
      }
      return socket_address(*ip, *port);
    }
    const result<ipv4_address> ip = ipv4_address::parse(host);
    if (!ip) {
      return reloco::unexpected(ip.error());
    }
    return socket_address(*ip, *port);
  }

  [[nodiscard]] constexpr std::uint16_t port() const noexcept { return port_; }
  /** @brief The same address with another port. */
  [[nodiscard]] constexpr socket_address with_port(std::uint16_t port) const noexcept {
    socket_address a = *this;
    a.port_ = port;
    return a;
  }
  [[nodiscard]] constexpr bool is_ipv4() const noexcept { return !is_v6_; }
  [[nodiscard]] constexpr bool is_ipv6() const noexcept { return is_v6_; }
  /** @brief The address, if it is an IPv4 one. */
  [[nodiscard]] optional<ipv4_address> ipv4() const noexcept {
    return is_v6_ ? optional<ipv4_address>() : optional<ipv4_address>(v4_);
  }
  /** @brief The address, if it is an IPv6 one. */
  [[nodiscard]] optional<ipv6_address> ipv6() const noexcept {
    return is_v6_ ? optional<ipv6_address>(v6_) : optional<ipv6_address>();
  }
  /** @brief The interface index of an IPv6 address; 0 if there is none. */
  [[nodiscard]] constexpr std::uint32_t scope() const noexcept { return scope_; }

  [[nodiscard]] friend constexpr bool operator==(const socket_address &a, const socket_address &b) noexcept {
    return a.is_v6_ == b.is_v6_ && a.v4_ == b.v4_ && a.v6_ == b.v6_ && a.scope_ == b.scope_ && a.port_ == b.port_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const socket_address &a, const socket_address &b) noexcept {
    return !(a == b);
  }

private:
  ipv4_address v4_ = ipv4_address::any(); // any() unless it is the one in use
  ipv6_address v6_ = ipv6_address::any();
  std::uint32_t scope_ = 0;
  std::uint16_t port_;
  bool is_v6_ = false;
};

/** @brief Which directions `shutdown` closes. */
enum class shutdown_mode : unsigned char { read, write, both };

} // namespace reloco::net
