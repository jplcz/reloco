// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file stun.hpp
 * @brief STUN (RFC 8489): a device behind a router asks a server on the internet by which address others see it. The
 * messages, without any I/O. The question on a reactor is `io/stun.hpp`.
 *
 * @code
 * reloco::array<std::byte, 64> room;
 * auto question = stun::write_request(room, id);                 // id: 12 random bytes
 * // send it from the socket that others will talk to, receive a datagram
 * auto me = stun::read_response(datagram, id);                   // result<net::socket_address>
 *
 * if (stun::is_message(datagram)) ...                            // and not DTLS or something else on the same socket
 * auto message = stun::message::parse(datagram);                 // a server, or the checks of ICE
 * if (message && message->type() == stun::message_type::binding_request) send(*stun::write_response(room, *message,
 * from));
 * @endcode
 *
 * - The address is good only for this socket, and only as long as something is sent now and then: every 15 seconds,
 * say. Behind some routers ("symmetric NAT") each destination sees another one; then only a relay helps.
 * - An answer can be forged by anybody on the way. What must not be is to be signed: `writer::sign` and
 *   `message::is_signed_by`, with a password that both sides know.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code signs. It is NOT meant for security: nobody reviewed
 * it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that fallback
 * (see `digest.hpp`).
 */

#include "../array.hpp"
#include "../constant_time.hpp"
#include "../crc.hpp"
#include "../digest.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "address.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::net::stun {

inline constexpr std::uint16_t port = 3478;
inline constexpr std::size_t header_size = 20;
/** @brief Of 12 unpredictable bytes: all that keeps strangers from answering. */
using transaction_id = array<std::byte, 12>;

enum class message_type : std::uint16_t {
  binding_request = 0x0001,
  binding_indication = 0x0011, ///< Wants no answer; keeps an address alive.
  binding_response = 0x0101,
  binding_error = 0x0111,
};
enum class attribute : std::uint16_t {
  mapped_address = 0x0001,
  username = 0x0006,
  message_integrity = 0x0008,
  error_code = 0x0009,
  xor_mapped_address = 0x0020,
  priority = 0x0024, ///< These four are for ICE (RFC 8445).
  use_candidate = 0x0025,
  ice_controlled = 0x8029,
  ice_controlling = 0x802A,
  software = 0x8022,
  fingerprint = 0x8028,
};

namespace detail {
inline constexpr array<std::byte, 4> cookie{{std::byte{0x21}, std::byte{0x12}, std::byte{0xA4}, std::byte{0x42}}};
inline constexpr std::uint32_t fingerprint_xor = 0x5354554E;

[[nodiscard]] constexpr std::uint32_t load(span<const std::byte> m, std::size_t at, std::size_t size) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < size; ++i) {
    v = v << 8U | std::to_integer<std::uint32_t>(m[at + i]);
  }
  return v;
}
constexpr void store(span<std::byte> m, std::size_t at, std::uint32_t v, std::size_t size) noexcept {
  for (std::size_t i = 0; i < size; ++i) {
    m[at + i] = static_cast<std::byte>(v >> (8U * (size - 1U - i)) & 0xFFU);
  }
}
/** @brief The first @p size bytes of a message, with a length as if it ended @p end bytes from its beginning. */
template <typename Hash> void hash_as_if(Hash &hash, span<const std::byte> m, std::size_t size, std::size_t end) {
  array<std::byte, 2> length{};
  store(length.as_span(), 0, static_cast<std::uint32_t>(end - header_size), 2);
  hash.update(m.first(2));
  hash.update(span<const std::byte>(length.as_span()));
  hash.update(m.subspan(4, size - 4));
}
[[nodiscard]] inline result<sha1_digest> signature(span<const std::byte> m, std::size_t size,
                                                   span<const std::byte> password) noexcept {
  hmac_sha1_hasher h(password);
  hash_as_if(h, m, size, size + 24);
  return h.finish();
}
[[nodiscard]] inline std::uint32_t fingerprint(span<const std::byte> m, std::size_t size) noexcept {
  crc32 c;
  hash_as_if(c, m, size, size + 8);
  return c.value() ^ fingerprint_xor;
}
/** @brief Turns the bytes of an address into those of XOR-MAPPED-ADDRESS, and back; the port is before them. */
constexpr void turn(span<std::byte> address, span<const std::byte> id) noexcept {
  for (std::size_t i = 0; i < address.size(); ++i) {
    address[i] ^= i < 4 ? cookie[i] : id[i - 4];
  }
}
} // namespace detail

/** @brief Whether @p datagram begins as a STUN message: nothing else that shares a socket with it does (RFC 7983). */
[[nodiscard]] constexpr bool is_message(span<const std::byte> datagram) noexcept {
  return datagram.size() >= header_size && std::to_integer<unsigned>(datagram[0]) < 4 &&
         datagram.subspan(4, 4).equals(detail::cookie.as_span()) &&
         detail::load(datagram, 2, 2) == datagram.size() - header_size && datagram.size() % 4 == 0;
}

/** @brief A message that came. It borrows the datagram. */
class RELOCO_POINTER message {
public:
  /** @brief `bad_message` if @p datagram is none, its attributes do not fit in it, or its fingerprint is wrong. */
  [[nodiscard]] static result<message> parse(span<const std::byte> datagram RELOCO_LIFETIMEBOUND) noexcept {
    if (!is_message(datagram)) {
      return reloco::unexpected(error::bad_message);
    }
    for (std::size_t at = header_size; at < datagram.size();) {
      const std::size_t size = detail::load(datagram, at + 2, 2); // there are at least 4 bytes, as all is in fours
      if (size > datagram.size() - at - 4) {
        return reloco::unexpected(error::bad_message);
      }
      const auto type = static_cast<attribute>(detail::load(datagram, at, 2));
      if (type == attribute::fingerprint && (size != 4 || at + 8 != datagram.size() ||
                                             detail::load(datagram, at + 4, 4) != detail::fingerprint(datagram, at))) {
        return reloco::unexpected(error::bad_message);
      }
      at += 4 + (size + 3) / 4 * 4;
    }
    return message(datagram);
  }

  [[nodiscard]] message_type type() const noexcept { return static_cast<message_type>(detail::load(bytes_, 0, 2)); }
  [[nodiscard]] span<const std::byte> id() const noexcept { return bytes_.subspan(8, 12); }
  /** @brief What the first attribute @p a says. Those after the signature do not count, as anybody could add them. */
  [[nodiscard]] optional<span<const std::byte>> find(attribute a) const noexcept {
    const auto at = place(a);
    return at ? optional<span<const std::byte>>(bytes_.subspan(*at).subspan(4, detail::load(bytes_, *at + 2, 2)))
              : nullopt;
  }
  /** @brief The address in @p a, which is `xor_mapped_address`, `mapped_address` or another of these two forms. */
  [[nodiscard]] result<socket_address> address(attribute a) const noexcept {
    const auto v = find(a);
    if (!v) {
      return reloco::unexpected(error::not_found);
    }
    const bool plain = a == attribute::mapped_address;
    const bool v6 = v->size() == 20 && (*v)[1] == std::byte{2};
    if (!v6 && (v->size() != 8 || (*v)[1] != std::byte{1})) {
      return reloco::unexpected(error::bad_message);
    }
    const auto number = static_cast<std::uint16_t>(detail::load(*v, 2, 2) ^ (plain ? 0U : 0x2112U));
    array<std::uint8_t, 16> octets{};
    for (std::size_t i = 0; i < v->size() - 4; ++i) {
      const std::byte key = plain ? std::byte{0} : i < 4 ? detail::cookie[i] : id()[i - 4];
      octets[i] = std::to_integer<std::uint8_t>((*v)[4 + i] ^ key);
    }
    return v6 ? socket_address(ipv6_address(octets), number)
              : socket_address(ipv4_address(octets[0], octets[1], octets[2], octets[3]), number);
  }
  /** @brief Of a `binding_error`: 300 to 699, as in HTTP; 0 if it does not say. */
  [[nodiscard]] unsigned error_code() const noexcept {
    const auto v = find(attribute::error_code);
    return v && v->size() >= 4 ? (std::to_integer<unsigned>((*v)[2]) & 7U) * 100U + std::to_integer<unsigned>((*v)[3])
                               : 0;
  }
  /** @brief Whether somebody who knows @p password wrote it, and nobody changed it. */
  [[nodiscard]] bool is_signed_by(span<const std::byte> password) const noexcept {
    const auto at = place(attribute::message_integrity);
    if (!at || detail::load(bytes_, *at + 2, 2) != 20) {
      return false;
    }
    const auto wanted = detail::signature(bytes_, *at, password);
    return wanted && ct_eq(bytes_.subspan(*at).subspan(4, 20), span<const std::byte>(wanted->as_span())).declassify();
  }

private:
  explicit message(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept : bytes_(bytes) {}
  [[nodiscard]] optional<std::size_t> place(attribute a) const noexcept {
    for (std::size_t at = header_size; at < bytes_.size();) {
      const auto type = static_cast<attribute>(detail::load(bytes_, at, 2));
      if (type == a) {
        return at;
      }
      if (type == attribute::message_integrity && a != attribute::fingerprint) {
        break;
      }
      at += 4 + next_multiple_of<std::size_t>(detail::load(bytes_, at + 2, 2), 4);
    }
    return nullopt;
  }

  span<const std::byte> bytes_;
};

/** @brief Writes a message, one attribute after another; what does not fit is told by `finish`. */
class RELOCO_POINTER writer {
public:
  writer(span<std::byte> out RELOCO_LIFETIMEBOUND, message_type type, span<const std::byte> id) noexcept : out_(out) {
    if (out.size() < header_size || id.size() != 12) {
      good_ = false;
      return;
    }
    detail::store(out, 0, static_cast<std::uint32_t>(type), 2);
    out.subspan(4, 4).copy_from(detail::cookie.as_span());
    out.subspan(8, 12).copy_from(id);
  }
  void add(attribute a, span<const std::byte> value) noexcept {
    const std::size_t padded = (value.size() + 3) / 4 * 4;
    if (!good_ || value.size() > 0xFFF0 || out_.size() - size_ < 4 + padded) {
      good_ = false;
      return;
    }
    detail::store(out_, size_, static_cast<std::uint32_t>(a), 2);
    detail::store(out_, size_ + 2, static_cast<std::uint32_t>(value.size()), 2);
    const span<std::byte> to = out_.subspan(size_ + 4, padded);
    to.first(value.size()).copy_from(value);
    for (std::byte &b : to.subspan(value.size())) {
      b = std::byte{0};
    }
    size_ += 4 + padded;
  }
  /** @brief For `xor_mapped_address`, or `mapped_address`, which some routers damage. */
  void add(attribute a, const socket_address &address) noexcept {
    array<std::byte, 20> v{};
    const bool v6 = address.is_ipv6();
    const std::size_t size = v6 ? 20 : 8;
    v[1] = v6 ? std::byte{2} : std::byte{1};
    if (const auto six = address.ipv6()) {
      put(v, six->octets().as_span());
    } else if (const auto four = address.ipv4()) {
      put(v, four->octets().as_span());
    }
    const bool plain = a == attribute::mapped_address;
    detail::store(v.as_span(), 2, address.port() ^ (plain ? 0U : 0x2112U), 2);
    if (good_ && !plain) {
      detail::turn(v.as_span().subspan(4, size - 4), span<const std::byte>(out_).subspan(8, 12));
    }
    add(a, span<const std::byte>(v.as_span()).first(size));
  }
  /** @brief The last attribute but for `add_fingerprint`. */
  void sign(span<const std::byte> password) noexcept {
    if (good_) {
      const auto s = detail::signature(out_, size_, password);
      good_ = s.has_value();
      if (s) {
        add(attribute::message_integrity, span<const std::byte>(s->as_span()));
      }
    }
  }
  /** @brief The very last one: tells other protocols on the same socket apart. */
  void add_fingerprint() noexcept {
    if (good_) {
      array<std::byte, 4> v{};
      detail::store(v.as_span(), 0, detail::fingerprint(out_, size_), 4);
      add(attribute::fingerprint, span<const std::byte>(v.as_span()));
    }
  }
  /** @brief The message; `capacity_exceeded` if it did not fit. */
  [[nodiscard]] result<span<const std::byte>> finish() noexcept {
    if (!good_ || size_ - header_size > 0xFFFF) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    detail::store(out_, 2, static_cast<std::uint32_t>(size_ - header_size), 2);
    return span<const std::byte>(out_).first(size_);
  }

private:
  static void put(array<std::byte, 20> &v, span<const std::uint8_t> octets) noexcept {
    for (std::size_t i = 0; i < octets.size(); ++i) {
      v[4 + i] = static_cast<std::byte>(octets[i]);
    }
  }

  span<std::byte> out_;
  std::size_t size_{header_size};
  bool good_{true};
};

/** @brief The question for one's own address, in @p out, of 28 bytes or more. */
[[nodiscard]] inline result<span<const std::byte>> write_request(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                                 const transaction_id &id) noexcept {
  writer w(out, message_type::binding_request, id.as_span());
  w.add_fingerprint();
  return w.finish();
}
/** @brief What a server answers to @p request, which came from @p from, in @p out, of 52 bytes or more. */
[[nodiscard]] inline result<span<const std::byte>>
write_response(span<std::byte> out RELOCO_LIFETIMEBOUND, const message &request, const socket_address &from) noexcept {
  writer w(out, message_type::binding_response, request.id());
  w.add(attribute::xor_mapped_address, from);
  w.add_fingerprint();
  return w.finish();
}
/**
 * @brief The address in the answer to the question with @p id. `bad_message` if @p datagram is no answer to that: go
 * on waiting. Else the server refused: `permission_denied` (it wants a password), `busy`, or `unsupported_operation`.
 */
[[nodiscard]] inline result<socket_address> read_response(span<const std::byte> datagram,
                                                          const transaction_id &id) noexcept {
  const auto m = message::parse(datagram);
  if (!m || !m->id().equals(id.as_span())) {
    return reloco::unexpected(error::bad_message);
  }
  if (m->type() == message_type::binding_error) {
    const unsigned code = m->error_code();
    return reloco::unexpected(code == 401 || code == 403 ? error::permission_denied
                              : code >= 500              ? error::busy
                                                         : error::unsupported_operation);
  }
  if (m->type() != message_type::binding_response) {
    return reloco::unexpected(error::bad_message);
  }
  auto a = m->address(attribute::xor_mapped_address);
  if (!a && a.error() == error::not_found) {
    a = m->address(attribute::mapped_address); // of a server of the old kind
  }
  return a ? a : result<socket_address>(reloco::unexpected(error::bad_message));
}

} // namespace reloco::net::stun
