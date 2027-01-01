// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lorawan_frame.hpp
 * @brief The messages of LoRaWAN 1.0: how they are encrypted and proven, for devices and for what listens to them.
 *
 * @code
 * auto f = lorawan::frame::parse(received);                                   // result; nothing of it is proven yet
 * if (!lorawan::is_authentic<Blocks>(keys.network, received, lorawan::direction::down, f->address, counter)) return;
 * lorawan::encrypt<Blocks>(keys.application, f->payload, lorawan::direction::down, f->address, counter);    // or back
 * @endcode
 *
 * `lorawan.hpp` does all this for a device. @p Blocks is AES as in `detail/crypto/block_engine.hpp`.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/cmac_of.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "optional.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::lorawan {

using aes_key = array<std::byte, 16>;

/** @brief The keys of a session: what comes from the network, and what is for the application. */
struct session_keys {
  aes_key network{};
  aes_key application{};
};

enum class direction : std::uint8_t { up = 0, down = 1 };
/** @brief The first three bits of a message. */
enum class frame_type : std::uint8_t {
  join_request = 0,
  join_accept = 1,
  unconfirmed_up = 2,
  unconfirmed_down = 3,
  confirmed_up = 4,
  confirmed_down = 5,
  rejoin_request = 6,
  proprietary = 7,
};
/** @brief How many bytes a message has besides the payload and the options. */
inline constexpr std::size_t frame_overhead = 13;

namespace detail {

/** @brief Writes @p value in @p to.size() bytes, the lowest first, as all numbers here. */
inline void put(span<std::byte> to, std::uint64_t value) noexcept {
  for (std::byte &b : to) {
    b = static_cast<std::byte>(value);
    value >>= 8U;
  }
}
[[nodiscard]] inline std::uint64_t get(span<const std::byte> from) noexcept {
  std::uint64_t value = 0;
  for (std::size_t i = from.size(); i-- != 0;) {
    value = value << 8U | std::to_integer<std::uint64_t>(from[i]);
  }
  return value;
}
/** @brief A block that says which message it is about. */
[[nodiscard]] inline array<std::byte, 16> about(std::uint8_t first, direction d, std::uint32_t address,
                                                std::uint32_t counter, std::size_t last) noexcept {
  array<std::byte, 16> b{};
  b[0] = static_cast<std::byte>(first);
  b[5] = static_cast<std::byte>(d);
  put(b.as_span().subspan(6, 4), address);
  put(b.as_span().subspan(10, 4), counter);
  b[15] = static_cast<std::byte>(last);
  return b;
}

} // namespace detail

/** @brief A message with data, taken apart. Nothing in it is proven. */
struct RELOCO_POINTER frame {
  frame_type type{frame_type::proprietary};
  std::uint32_t address{0};
  bool adaptive{false};     ///< The network may choose the rate.
  bool asks{false};         ///< Up: does anybody hear me? (ADRACKReq)
  bool acknowledges{false}; ///< The last one that wanted it came.
  bool more{false};         ///< Down: more is waiting.
  std::uint16_t counter{0}; ///< The lower half of it.
  span<std::byte> options{};
  optional<std::uint8_t> port{};
  span<std::byte> payload{}; ///< Encrypted.

  /** @brief `bad_message` if it is no message with data, of version 1. */
  [[nodiscard]] static result<frame> parse(span<std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    if (bytes.size() < 12 || bytes.size() > 255) {
      return reloco::unexpected(error::bad_message);
    }
    const auto head = std::to_integer<std::uint8_t>(bytes[0]);
    const auto control = std::to_integer<std::uint8_t>(bytes[5]);
    const std::size_t options_size = control & 0x0FU;
    const auto type = static_cast<frame_type>(head >> 5U);
    const span<std::byte> body = bytes.subspan(8, bytes.size() - 12U); // without the proof
    if ((head & 3U) != 0 || type < frame_type::unconfirmed_up || type > frame_type::confirmed_down ||
        options_size > body.size()) {
      return reloco::unexpected(error::bad_message);
    }
    frame f;
    f.type = type;
    f.address = static_cast<std::uint32_t>(detail::get(bytes.subspan(1, 4)));
    f.adaptive = (control & 0x80U) != 0;
    f.asks = (control & 0x40U) != 0;
    f.acknowledges = (control & 0x20U) != 0;
    f.more = (control & 0x10U) != 0;
    f.counter = static_cast<std::uint16_t>(detail::get(bytes.subspan(6, 2)));
    f.options = body.first(options_size);
    const span<std::byte> rest = body.subspan(options_size);
    if (!rest.empty()) {
      f.port = std::to_integer<std::uint8_t>(rest[0]);
      f.payload = rest.subspan(1);
    }
    return f;
  }
};

/** @brief Encrypts @p payload, or decrypts it, which is the same. False if the crypto library refused. */
template <typename Blocks>
[[nodiscard]] bool encrypt(const aes_key &key, span<std::byte> payload, direction d, std::uint32_t address,
                           std::uint32_t counter) noexcept {
  Blocks blocks{};
  bool good = blocks.begin(key.as_span());
  std::size_t number = 1;
  for (; good && !payload.empty(); ++number) {
    array<std::byte, 16> mask = detail::about(1, d, address, counter, number);
    good = blocks.encrypt(mask.as_span());
    const std::size_t n = std::min(payload.size(), mask.size());
    for (std::size_t i = 0; i < n; ++i) {
      payload[i] ^= mask[i];
    }
    payload = payload.subspan(n);
  }
  return good;
}
/** @brief The 4 bytes that prove @p message, which is without them. */
template <typename Blocks>
[[nodiscard]] result<array<std::byte, 4>> proof_of(const aes_key &key, span<const std::byte> message, direction d,
                                                   std::uint32_t address, std::uint32_t counter) noexcept {
  reloco::detail::cmac<Blocks> h(key.as_span());
  const array<std::byte, 16> first = detail::about(0x49, d, address, counter, message.size());
  h.update(first).update(message);
  RELOCO_ASSIGN_OR_RETURN(const cmac_tag tag, h.finish());
  return array<std::byte, 4>{tag[0], tag[1], tag[2], tag[3]};
}
/** @brief Whether @p message, whose last 4 bytes are the proof, was made by somebody with the key. */
template <typename Blocks>
[[nodiscard]] bool is_authentic(const aes_key &key, span<const std::byte> message, direction d, std::uint32_t address,
                                std::uint32_t counter) noexcept {
  if (message.size() < 4) {
    return false;
  }
  const auto right = proof_of<Blocks>(key, message.first(message.size() - 4U), d, address, counter);
  return right && ct_eq(right->as_span(), message.last(4)).declassify();
}

/** @brief Who a device is, as its maker and the network know it. */
struct identity {
  std::uint64_t device{0}; ///< DevEUI, as it is printed: 0x70B3D57ED0000001.
  std::uint64_t join{0};   ///< JoinEUI, or AppEUI. Often 0.
  aes_key key{};           ///< AppKey, in the order in which it is printed.
};

inline constexpr std::size_t join_request_size = 23;
/** @brief Asks a network for a session. @p nonce: one that this device has never used. */
template <typename Blocks>
[[nodiscard]] result<array<std::byte, join_request_size>> make_join_request(const identity &me,
                                                                            std::uint16_t nonce) noexcept {
  array<std::byte, join_request_size> m{};
  const span<std::byte> all = m.as_span();
  detail::put(all.subspan(1, 8), me.join);
  detail::put(all.subspan(9, 8), me.device);
  detail::put(all.subspan(17, 2), nonce);
  reloco::detail::cmac<Blocks> h(me.key.as_span());
  h.update(all.first(19));
  RELOCO_ASSIGN_OR_RETURN(const cmac_tag tag, h.finish());
  all.last(4).copy_from(tag.as_span().first(4));
  return m;
}

/** @brief What the network says to a new device. */
struct join_accept {
  std::uint32_t nonce{0};   ///< Of the network, 24 bits.
  std::uint32_t network{0}; ///< 24 bits.
  std::uint32_t address{0};
  std::uint8_t offset{0};      ///< Of the rate in the first window.
  std::uint8_t second_rate{0}; ///< In the second window.
  std::uint8_t delay{1};       ///< Seconds until the first window.
  optional<array<std::byte, 16>> channels{};
};
/** @brief Reads it, and decrypts it where it is. `bad_message` if it is none, `security_violation` if it was not made
 * for this device. */
template <typename Blocks>
[[nodiscard]] result<join_accept> read_join_accept(const aes_key &key, span<std::byte> message) noexcept {
  if ((message.size() != 17 && message.size() != 33) || (message[0] & std::byte{0xE3}) != std::byte{0x20}) {
    return reloco::unexpected(error::bad_message);
  }
  Blocks blocks{}; // the network decrypts, so that devices only need to encrypt
  bool good = blocks.begin(key.as_span());
  for (std::size_t at = 1; good && at < message.size(); at += 16) {
    good = blocks.encrypt(message.subspan(at, 16));
  }
  const std::size_t size = message.size() - 4U;
  reloco::detail::cmac<Blocks> h(key.as_span());
  h.update(message.first(size));
  RELOCO_ASSIGN_OR_RETURN(const cmac_tag tag, h.finish());
  if (!good || !ct_eq(tag.as_span().first(4), message.last(4)).declassify()) {
    return reloco::unexpected(error::security_violation);
  }
  const span<const std::byte> m = message;
  join_accept a;
  a.nonce = static_cast<std::uint32_t>(detail::get(m.subspan(1, 3)));
  a.network = static_cast<std::uint32_t>(detail::get(m.subspan(4, 3)));
  a.address = static_cast<std::uint32_t>(detail::get(m.subspan(7, 4)));
  const auto rates = std::to_integer<unsigned>(m[11]);
  a.offset = static_cast<std::uint8_t>(rates >> 4U & 7U);
  a.second_rate = static_cast<std::uint8_t>(rates & 15U);
  a.delay = static_cast<std::uint8_t>(std::max(std::to_integer<unsigned>(m[12]) & 15U, 1U));
  if (size > 13) {
    array<std::byte, 16> list{};
    list.as_span().copy_from(m.subspan(13, 16));
    a.channels = list;
  }
  return a;
}
/** @brief The keys of the session that @p a begins, after a request with @p nonce. */
template <typename Blocks>
[[nodiscard]] result<session_keys> keys_of(const aes_key &key, const join_accept &a, std::uint16_t nonce) noexcept {
  session_keys keys;
  Blocks blocks{};
  bool good = blocks.begin(key.as_span());
  const auto make = [&a, nonce](span<std::byte> out, std::uint8_t which) noexcept {
    out.fill(std::byte{0});
    out[0] = static_cast<std::byte>(which);
    detail::put(out.subspan(1, 3), a.nonce);
    detail::put(out.subspan(4, 3), a.network);
    detail::put(out.subspan(7, 2), nonce);
  };
  make(keys.network.as_span(), 1);
  make(keys.application.as_span(), 2);
  good = good && blocks.encrypt(keys.network.as_span()) && blocks.encrypt(keys.application.as_span());
  if (!good) {
    return reloco::unexpected(error::unsupported_operation);
  }
  return keys;
}

} // namespace reloco::lorawan
