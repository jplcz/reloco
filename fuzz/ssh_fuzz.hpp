// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// What the fuzzers of ssh.hpp and ssh_client.hpp share: crypto that costs nothing, and messages.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/detail/crypto/pk_engine.hpp>

// Numbers instead of curves, as those take all the time and are not what is checked here. A signature is good if it
// begins with the key's first byte.
template <> class reloco::detail::soft_pk_engine<reloco::detail::pk_kind::ed25519> {
public:
  static constexpr const char *name = "none";
  static constexpr bool verifies = true;
  static constexpr bool signs = true;
  bool public_key(span<const std::byte> secret, span<std::byte> out) noexcept {
    out.copy_from(secret);
    return true;
  }
  bool sign(span<const std::byte>, span<const std::byte> key, span<const std::byte>, span<std::byte> out) noexcept {
    out.fill(key[0]);
    return true;
  }
  bool verify(span<const std::byte> key, span<const std::byte>, span<const std::byte> signature) noexcept {
    return signature[0] == key[0];
  }
};
template <> class reloco::detail::soft_pk_engine<reloco::detail::pk_kind::x25519> {
public:
  static constexpr const char *name = "none";
  static constexpr bool verifies = false;
  static constexpr bool signs = true;
  bool agree(span<const std::byte> secret, span<const std::byte> key, span<std::byte> out) noexcept {
    std::byte any{0};
    for (std::size_t i = 0; i < out.size(); ++i) {
      any |= key[i];
      out[i] = secret[i] ^ key[i];
    }
    return any != std::byte{0};
  }
};

#include <reloco/digest.hpp>
#include <reloco/key_exchange.hpp>
#include <reloco/signature.hpp>
#include <reloco/ssh.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

// reloco has no AES of its own, but another cipher with a key and nonce of the same size, which is just as good here.
template <> struct reloco::detail::ssh::cipher_for<reloco::detail::pk_kind::ed25519> {
  using type = cipher<chacha20_poly1305>;
};
template <> struct reloco::detail::ssh::cipher_for<reloco::detail::pk_kind::ecdsa_p256> {
  using type = cipher<chacha20_poly1305>;
};

namespace ssh_fuzz {

namespace wire = reloco::detail::ssh;
using reloco::error;
using reloco::span;
using reloco::ssh_event_kind;
using reloco::string_view;
using bytes = std::vector<std::byte>;
using cipher = wire::cipher<reloco::chacha20_poly1305>;

inline reloco::result<void> no_random(span<std::byte> out) noexcept {
  out.fill(std::byte{0x5A});
  return {};
}
inline void add(bytes &to, span<const std::byte> v) { to.insert(to.end(), v.begin(), v.end()); }
inline void add_number(bytes &to, std::uint32_t v) {
  for (const unsigned shift : {24U, 16U, 8U, 0U}) {
    to.push_back(static_cast<std::byte>(v >> shift & 0xFFU));
  }
}
inline void add_text(bytes &to, span<const std::byte> v) {
  add_number(to, static_cast<std::uint32_t>(v.size()));
  add(to, v);
}
inline void add_text(bytes &to, string_view v) { add_text(to, v.as_bytes()); }

/** @brief A message as it is sent, encrypted if there is a cipher. */
inline bytes packet_of(const bytes &payload, reloco::optional<cipher> &seals) {
  const std::size_t head = seals.has_value() ? 1 : 5;
  const std::size_t block = seals.has_value() ? 16 : 8;
  std::size_t padding = block - (head + payload.size()) % block;
  padding += padding < 4 ? block : 0;
  bytes packet;
  add_number(packet, static_cast<std::uint32_t>(1 + payload.size() + padding));
  packet.push_back(static_cast<std::byte>(padding));
  add(packet, payload);
  packet.resize(packet.size() + padding);
  if (seals.has_value()) {
    const auto tag = seals->seal(span<std::byte>(packet).subspan(4), span<const std::byte>(packet).first(4));
    RELOCO_FUZZ_CHECK_OK(tag);
    add(packet, tag->as_span());
  }
  return packet;
}
/** @brief The payload of the packet at @p at, which has no cipher, and goes past it. */
inline bytes payload_at(const bytes &sent, std::size_t &at) {
  RELOCO_FUZZ_CHECK(sent.size() >= at + 5);
  std::size_t size = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    size = size << 8U | std::to_integer<std::size_t>(sent[at + i]);
  }
  const auto padding = std::to_integer<std::size_t>(sent[at + 4]);
  bytes payload;
  add(payload, span<const std::byte>(sent).subspan(at + 5, size - padding - 1));
  at += 4 + size;
  return payload;
}

} // namespace ssh_fuzz
