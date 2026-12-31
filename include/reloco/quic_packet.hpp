// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

/** @file quic_packet.hpp
 * @brief The packets of QUIC version 1 (RFC 9000 and 9001): their heads, their numbers, and how they are protected.
 * `quic.hpp` makes connections of them.
 *
 * @code
 * auto head = quic::packet_head::parse(datagram, 8);            // our connection IDs have 8 bytes
 * auto secrets = quic::initial_secrets(head->to);
 * quic::packet_keys theirs(secrets->client);
 * auto p = theirs.open(datagram.first(head->size), head->number_at, largest_so_far);   // number and content, in place
 * @endcode
 *
 * Only the cipher that every implementation has, AES-128-GCM with SHA-256, which needs a crypto library: define one of
 * the `RELOCO_CRYPTO_*` macros (`digest.hpp`).
 */

#include "aead.hpp"
#include "array.hpp"
#include "constant_time.hpp"
#include "detail/crypto/block_engine.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hkdf.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "saturating.hpp"
#include "secret.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::quic {

inline constexpr std::uint32_t version_1 = 1;
/** @brief The largest number that a varint has: 2^62 - 1. */
inline constexpr std::uint64_t max_varint = 0x3FFF'FFFF'FFFF'FFFF;

[[nodiscard]] constexpr std::size_t varint_size(std::uint64_t v) noexcept {
  return v < 0x40 ? 1U : v < 0x4000 ? 2U : v < 0x4000'0000 ? 4U : 8U;
}

/** @brief Writes what QUIC and HTTP/3 are made of. Once something does not fit, `good()` is false. */
class RELOCO_POINTER writer {
public:
  explicit writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  [[nodiscard]] std::size_t size() const noexcept { return at_; }
  [[nodiscard]] std::size_t room() const noexcept { return good_ ? out_.size() - at_ : 0U; }
  [[nodiscard]] bool good() const noexcept { return good_; }

  void raw(span<const std::byte> b) noexcept {
    if (room() < b.size()) {
      good_ = false;
      return;
    }
    out_.subspan(at_).first(b.size()).copy_from(b);
    at_ += b.size();
  }
  /** @brief The low @p n bytes, the high one first. */
  void number(std::uint64_t v, std::size_t n) noexcept {
    array<std::byte, 8> b{};
    for (std::size_t i = 0; i < 8; ++i) {
      b[7U - i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
    }
    raw(b.as_span().last(n < 8 ? n : 8));
  }
  void u8(std::uint8_t v) noexcept { number(v, 1); }
  void varint(std::uint64_t v) noexcept {
    const std::size_t n = varint_size(v);
    const std::uint64_t mark = n == 1 ? 0U : n == 2 ? 1U : n == 4 ? 2U : 3U;
    good_ = good_ && v <= max_varint;
    number(v | mark << (8U * n - 2U), n);
  }
  /** @brief In two bytes, whatever it is: for a length that is filled in later. */
  void varint_2(std::uint64_t v) noexcept {
    good_ = good_ && v < 0x4000;
    number(v | 0x4000U, 2);
  }

private:
  span<std::byte> out_;
  std::size_t at_{0};
  bool good_{true};
};

/** @brief Reads them. After the end everything is 0 and `good()` is false. */
class RELOCO_POINTER reader {
public:
  explicit reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  [[nodiscard]] bool good() const noexcept { return good_; }
  [[nodiscard]] bool empty() const noexcept { return rest_.empty() || !good_; }
  [[nodiscard]] span<const std::byte> rest() const noexcept { return rest_; }

  [[nodiscard]] span<const std::byte> raw(std::uint64_t n) noexcept {
    if (!good_ || rest_.size() < n) {
      good_ = false;
      return {};
    }
    const auto size = static_cast<std::size_t>(n);
    const span<const std::byte> b = rest_.first(size);
    rest_ = rest_.subspan(size);
    return b;
  }
  [[nodiscard]] std::uint64_t number(std::size_t n) noexcept {
    std::uint64_t v = 0;
    for (const std::byte b : raw(n)) {
      v = v << 8U | std::to_integer<std::uint64_t>(b);
    }
    return v;
  }
  [[nodiscard]] std::uint64_t varint() noexcept {
    const auto first = number(1);
    const std::size_t more = (std::size_t{1} << (first >> 6U)) - 1U;
    const std::uint64_t others = number(more);
    return good_ ? (first & 0x3FU) << (8U * more) | others : 0U;
  }

private:
  span<const std::byte> rest_;
  bool good_{true};
};

/** @brief What a connection is known by, instead of addresses: up to 20 bytes that each side chooses for itself. */
class connection_id {
public:
  static constexpr std::size_t max_size = 20;

  constexpr connection_id() noexcept = default;
  /** @brief The first 20 bytes of @p b, if it has more. */
  explicit connection_id(span<const std::byte> b) noexcept
      : size_(static_cast<std::uint8_t>(b.size() < max_size ? b.size() : max_size)) {
    bytes_.as_span().first(size_).copy_from(b.first(size_));
  }
  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return bytes_.as_span().first(size_);
  }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  friend bool operator==(const connection_id &a, const connection_id &b) noexcept {
    return a.size_ == b.size_ && a.bytes_ == b.bytes_;
  }
  friend bool operator!=(const connection_id &a, const connection_id &b) noexcept { return !(a == b); }

private:
  array<std::byte, max_size> bytes_{};
  std::uint8_t size_{0};
};

enum class packet_kind : std::uint8_t { initial, early, handshake, retry, version_negotiation, short_head };

/** @brief What of a packet can be read by everybody. */
struct RELOCO_POINTER packet_head {
  /** @brief The first packet of @p datagram. Short heads do not say how long the connection ID is: @p id_size.
   * `bad_message` if it is no packet. One of an unknown version has only `version`, `to` and `from`. */
  [[nodiscard]] static result<packet_head> parse(span<const std::byte> datagram RELOCO_LIFETIMEBOUND,
                                                 std::size_t id_size) noexcept {
    reader r(datagram);
    packet_head h;
    const auto first = static_cast<std::uint8_t>(r.number(1));
    if ((first & 0x80U) == 0) {
      h.to = connection_id(r.raw(id_size));
      h.number_at = datagram.size() - r.rest().size();
      h.size = datagram.size();
      return h.checked(r.good() && (first & 0x40U) != 0 && id_size <= connection_id::max_size);
    }
    h.version = static_cast<std::uint32_t>(r.number(4));
    const std::uint64_t to = r.number(1);
    h.to = connection_id(r.raw(to));
    const std::uint64_t from = r.number(1);
    h.from = connection_id(r.raw(from));
    h.size = datagram.size();
    if (h.version == 0) {
      h.kind = packet_kind::version_negotiation;
      h.token = r.rest();
      return h.checked(r.good() && to <= connection_id::max_size && from <= connection_id::max_size);
    }
    if (h.version != version_1) {
      h.kind = packet_kind::initial;
      return h.checked(r.good());
    }
    constexpr array<packet_kind, 4> kinds{packet_kind::initial, packet_kind::early, packet_kind::handshake,
                                          packet_kind::retry};
    h.kind = kinds[static_cast<std::size_t>(first >> 4U & 3U)];
    bool good = (first & 0x40U) != 0 && to <= connection_id::max_size && from <= connection_id::max_size;
    if (h.kind == packet_kind::retry) {
      h.token = r.rest();
      return h.checked(good && r.good() && h.token.size() > 16);
    }
    if (h.kind == packet_kind::initial) {
      const std::uint64_t n = r.varint();
      h.token = r.raw(n);
    }
    const std::uint64_t length = r.varint();
    h.number_at = datagram.size() - r.rest().size();
    good = good && r.good() && length <= r.rest().size();
    h.size = good ? h.number_at + static_cast<std::size_t>(length) : 0U;
    return h.checked(good);
  }

  packet_kind kind{packet_kind::short_head};
  std::uint32_t version{version_1};
  connection_id to{};
  connection_id from{};
  span<const std::byte> token{}; ///< Of an initial packet; of a retry with its tag; the versions of a negotiation.
  std::size_t number_at{0};      ///< Where the protected part begins.
  std::size_t size{0};           ///< Of this packet: another may follow in the datagram.

private:
  [[nodiscard]] result<packet_head> checked(bool good) const noexcept {
    if (!good) {
      return reloco::unexpected(error::bad_message);
    }
    return *this;
  }
};

/** @brief Fills @p out with HKDF-Expand-Label of TLS 1.3, without a context. */
[[nodiscard]] inline result<void> expand_label(const sha256_digest &secret, string_view label,
                                               span<std::byte> out) noexcept {
  array<std::byte, 48> info{};
  writer w(info.as_span());
  w.number(out.size(), 2);
  w.u8(static_cast<std::uint8_t>(saturating_sum(label.size(), 6U) & 0xFFU));
  w.raw(string_view("tls13 ").as_bytes());
  w.raw(label.as_bytes());
  w.u8(0);
  if (!w.good()) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::size_t size = w.size();
  return hkdf_expand(secret, info.as_span().first(size), out);
}

struct secret_pair {
  sha256_digest client{};
  sha256_digest server{};
};
/** @brief The secrets of the first packets, which everybody can make: they only keep out noise. @p to is the connection
 * ID that the client chose for the server. */
[[nodiscard]] inline result<secret_pair> initial_secrets(const connection_id &to) noexcept {
  constexpr array<std::uint8_t, 20> salt{0x38, 0x76, 0x2C, 0xF7, 0xF5, 0x59, 0x34, 0xB3, 0x4D, 0x17,
                                         0x9A, 0xE6, 0xA4, 0xC8, 0x0C, 0xAD, 0xCC, 0xBB, 0x7F, 0x0A};
  RELOCO_ASSIGN_OR_RETURN(const sha256_digest common, hkdf_extract(salt.as_span().as_bytes(), to.bytes()));
  secret_pair s;
  RELOCO_RETURN_IF_ERROR(expand_label(common, "client in", s.client.as_span()));
  RELOCO_RETURN_IF_ERROR(expand_label(common, "server in", s.server.as_span()));
  return s;
}
/** @brief The secret after this one, when the keys change. */
[[nodiscard]] inline result<sha256_digest> next_secret(const sha256_digest &secret) noexcept {
  sha256_digest next{};
  RELOCO_RETURN_IF_ERROR(expand_label(secret, "quic ku", next.as_span()));
  return next;
}

/** @brief The number of a packet whose low @p bits are @p low, when @p expected is the next one (RFC 9000, A.3). */
[[nodiscard]] constexpr std::uint64_t full_number(std::uint64_t low, unsigned bits, std::uint64_t expected) noexcept {
  const std::uint64_t window = std::uint64_t{1} << bits;
  const std::uint64_t half = window / 2U;
  const std::uint64_t v = (expected & ~(window - 1U)) | low;
  constexpr std::uint64_t end = std::uint64_t{1} << 62U;
  if (v < expected && expected - v >= half && v < end && window < end - v) {
    return v + window;
  }
  return v > expected && v - expected > half && v >= window ? v - window : v;
}

struct RELOCO_POINTER opened_packet {
  std::uint64_t number{0};
  std::uint8_t first{0}; ///< The first byte without its mask: bit 2 of a short head is the phase of the keys.
  span<const std::byte> content{};
};

namespace detail {
/** @brief The cipher, looked for only where it is used: this file can be included without a crypto library. */
template <typename> struct packet_aead {
  using type = reloco::aes_128_gcm;
};
} // namespace detail

/** @brief Whether the crypto library has what QUIC needs: AES-128 and AES-128-GCM. CommonCrypto has only the first. */
template <typename Block>
inline constexpr bool has_ciphers =
    Block::supported && reloco::detail::aead_engine::supports(reloco::detail::aead_kind::aes_128_gcm);

/** @brief Seals the packets of one side, or opens them; as `packet_keys`. */
template <typename Block> class basic_packet_keys {
  static_assert(has_ciphers<Block>, "QUIC needs AES-128 and AES-128-GCM of a crypto library: define one of the "
                                    "RELOCO_CRYPTO_* macros (see digest.hpp), but not CommonCrypto, which has no GCM");

public:
  static constexpr std::size_t tag_size = 16;
  /** @brief So many bytes after the number begins there must be: a mask is made of them. */
  static constexpr std::size_t sample_end = 20;

  explicit basic_packet_keys(const sha256_digest &secret) noexcept
      : basic_packet_keys(expanded<16>(secret, "quic key"), expanded<12>(secret, "quic iv"),
                          expanded<16>(secret, "quic hp")) {}
  /** @brief After a change of keys: from the next secret, but the heads are masked as with the first, @p head. */
  basic_packet_keys(const sha256_digest &secret, const sha256_digest &head) noexcept
      : basic_packet_keys(expanded<16>(secret, "quic key"), expanded<12>(secret, "quic iv"),
                          expanded<16>(head, "quic hp")) {}
  basic_packet_keys(const basic_packet_keys &) = delete;
  basic_packet_keys &operator=(const basic_packet_keys &) = delete;
  ~basic_packet_keys() { secure_wipe(iv_); }

  /** @brief Seals @p packet: its head up to @p number_at, @p number in @p number_size bytes, and the content, after
   * which there is room for the tag. */
  [[nodiscard]] result<void> seal(span<std::byte> packet, std::size_t number_at, std::size_t number_size,
                                  std::uint64_t number) noexcept {
    const std::size_t begin = saturating_sum(number_at, number_size);
    if (number_size == 0 || number_size > 4 || number_at == 0 ||
        packet.size() < saturating_sum(number_at, sample_end)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const span<std::byte> content = packet.first(packet.size() - tag_size).subspan(begin);
    RELOCO_ASSIGN_OR_RETURN(const aead_tag tag, aead_.seal(nonce(number), content, packet.first(begin)));
    packet.last(tag_size).copy_from(tag.as_span());
    RELOCO_ASSIGN_OR_RETURN(const mask_type m, mask(packet.subspan(number_at).subspan(4).first(16)));
    apply_first(packet, m);
    for (std::size_t i = 0; i < number_size; ++i) {
      packet.subspan(number_at)[i] ^= m[i + 1U];
    }
    return {};
  }
  /** @brief Reads the head of @p packet only: the number, if @p expected is the next one, and the first byte. Changes
   * nothing. */
  [[nodiscard]] result<opened_packet> peek(span<const std::byte> packet, std::size_t number_at,
                                           std::uint64_t expected) noexcept {
    if (number_at == 0 || packet.size() < saturating_sum(number_at, sample_end)) {
      return reloco::unexpected(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(const mask_type m, mask(packet.subspan(number_at).subspan(4).first(16)));
    opened_packet p;
    const auto first = std::to_integer<std::uint8_t>(packet[0]);
    p.first = static_cast<std::uint8_t>(first ^ (std::to_integer<unsigned>(m[0]) & ((first & 0x80U) != 0 ? 15U : 31U)));
    const std::size_t size = (p.first & 3U) + std::size_t{1};
    std::uint64_t low = 0;
    for (std::size_t i = 0; i < size; ++i) {
      low = low << 8U | std::to_integer<std::uint64_t>(packet.subspan(number_at)[i] ^ m[i + 1U]);
    }
    p.number = full_number(low, static_cast<unsigned>(8U * size), expected);
    return p;
  }
  /** @brief Opens @p packet in place. `security_violation` if nobody with these keys made it: ignore it then. */
  [[nodiscard]] result<opened_packet> open(span<std::byte> packet RELOCO_LIFETIMEBOUND, std::size_t number_at,
                                           std::uint64_t expected) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const opened_packet head, peek(packet, number_at, expected));
    return open_with(*this, packet, number_at, head);
  }
  /** @brief The same after `peek`, whose @p head is given, when the content has other keys than the head: after a
   * change of keys, @p with. */
  [[nodiscard]] static result<opened_packet> open_with(basic_packet_keys &with,
                                                       span<std::byte> packet RELOCO_LIFETIMEBOUND,
                                                       std::size_t number_at, const opened_packet &head) noexcept {
    const std::size_t size = (head.first & 3U) + std::size_t{1};
    const std::size_t begin = saturating_sum(number_at, size);
    if (packet.size() < saturating_sum(begin, tag_size)) {
      return reloco::unexpected(error::bad_message);
    }
    packet[0] = static_cast<std::byte>(head.first);
    for (std::size_t i = 0; i < size; ++i) {
      packet.first(begin)[begin - 1U - i] = static_cast<std::byte>(head.number >> (8U * i) & 0xFFU);
    }
    aead_tag tag{};
    tag.as_span().copy_from(packet.last(tag_size));
    const span<std::byte> content = packet.first(packet.size() - tag_size).subspan(begin);
    RELOCO_RETURN_IF_ERROR(with.aead_.open(with.nonce(head.number), content, packet.first(begin), tag));
    opened_packet p = head;
    p.content = content;
    return p;
  }

private:
  using mask_type = array<std::byte, 16>;

  template <std::size_t N>
  [[nodiscard]] static secret<array<std::byte, N>> expanded(const sha256_digest &from, string_view label) noexcept {
    secret<array<std::byte, N>> out{};
    if (!expand_label(from, label, out.expose_mut().as_span())) {
      secure_wipe(out.expose_mut());
    }
    return out;
  }
  basic_packet_keys(const secret<array<std::byte, 16>> &key, const secret<array<std::byte, 12>> &iv,
                    const secret<array<std::byte, 16>> &head) noexcept
      : aead_(key.expose().as_span()), iv_(iv.expose()) {
    ok_ = head_.begin(head.expose().as_span());
  }
  [[nodiscard]] aead_nonce nonce(std::uint64_t number) const noexcept {
    aead_nonce n = iv_;
    for (std::size_t i = 0; i < 8; ++i) {
      n[11U - i] ^= static_cast<std::byte>(number >> (8U * i) & 0xFFU);
    }
    return n;
  }
  [[nodiscard]] result<mask_type> mask(span<const std::byte> sample) noexcept {
    mask_type m{};
    m.as_span().copy_from(sample);
    if (!ok_ || !head_.encrypt(m.as_span())) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return m;
  }
  static void apply_first(span<std::byte> packet, const mask_type &m) noexcept {
    const bool is_long = (packet[0] & std::byte{0x80}) != std::byte{0};
    packet[0] ^= m[0] & (is_long ? std::byte{15} : std::byte{31});
  }

  typename detail::packet_aead<Block>::type aead_;
  Block head_{};
  aead_nonce iv_;
  bool ok_{false};
};

using packet_keys = basic_packet_keys<reloco::detail::block_engine>;

/** @brief The tag at the end of a retry packet, over @p packet without it, for a client that had chosen @p original as
 * the server's connection ID. */
template <typename Aead = void>
[[nodiscard]] result<aead_tag> retry_tag(const connection_id &original, span<const std::byte> packet) noexcept {
  constexpr array<std::uint8_t, 16> key{0xBE, 0x0C, 0x69, 0x0B, 0x9F, 0x66, 0x57, 0x5A,
                                        0x1D, 0x76, 0x6B, 0x54, 0xE3, 0x68, 0xC8, 0x4E};
  constexpr array<std::uint8_t, 12> fixed{0x46, 0x15, 0x99, 0xD3, 0x5D, 0x63, 0x2B, 0xF2, 0x23, 0x98, 0x25, 0xBB};
  array<std::byte, 600> text{};
  writer w(text.as_span());
  w.u8(static_cast<std::uint8_t>(original.size()));
  w.raw(original.bytes());
  w.raw(packet);
  if (!w.good()) {
    return reloco::unexpected(error::message_too_large);
  }
  typename detail::packet_aead<Aead>::type aead(key.as_span().as_bytes());
  aead_nonce n{};
  n.as_span().copy_from(fixed.as_span().as_bytes());
  const std::size_t size = w.size();
  return aead.seal(n, {}, text.as_span().first(size));
}

} // namespace reloco::quic
