// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// The other side for the tests and the fuzzer of lorawan.hpp: a small AES, which goes both ways and is for tests only,
// and a network that makes sessions, checks what devices send, and answers.

#include <reloco/int_ops.hpp>
#include <reloco/lorawan.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lorawan_test {

namespace lorawan = reloco::lorawan;
using reloco::array;
using reloco::span;

/** @brief Times 2 in the field of AES. */
constexpr unsigned twice(unsigned v) noexcept { return (v << 1U ^ (v >> 7U) * 0x1BU) & 0xFFU; }
constexpr unsigned times(unsigned a, unsigned b) noexcept {
  unsigned sum = 0;
  for (; b != 0; b >>= 1U, a = twice(a)) {
    sum ^= (b & 1U) * a;
  }
  return sum;
}
struct boxes {
  array<std::uint8_t, 256> to{};
  array<std::uint8_t, 256> back{};
};
/** @brief From the definition: one divided by the number, and then some of its bits added to each other. */
constexpr boxes make_boxes() noexcept {
  boxes b;
  unsigned p = 1; // all numbers but 0 are powers of 3
  unsigned q = 1; // and this is 1 / p
  do {
    p ^= twice(p);
    q ^= q << 1U;
    q ^= q << 2U;
    q = (q ^ q << 4U) & 0xFFU;
    q ^= (q >> 7U) * 0x09U;
    const unsigned twofold = q | q << 8U;
    const unsigned s = (q ^ twofold >> 7U ^ twofold >> 6U ^ twofold >> 5U ^ twofold >> 4U ^ 0x63U) & 0xFFU;
    b.to[p] = static_cast<std::uint8_t>(s);
    b.back[s] = static_cast<std::uint8_t>(p);
  } while (p != 1);
  b.to[0] = 0x63;
  b.back[0x63] = 0;
  return b;
}
inline constexpr boxes aes_boxes = make_boxes();

/** @brief AES-128. Slow, and it tells its keys to whoever measures the time: for tests only. */
class small_aes {
public:
  static constexpr bool supported = true;

  [[nodiscard]] bool begin(span<const std::byte> key) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
      keys_[i] = std::to_integer<std::uint8_t>(key[i]);
    }
    unsigned round = 1;
    for (std::size_t i = 16; i < keys_.size(); i += 4) {
      for (std::size_t j = 0; j < 4; ++j) {
        unsigned v = keys_[i - 4U + j];
        if (i % 16U == 0) {
          v = aes_boxes.to[keys_[i - 4U + (j + 1U) % 4U]] ^ (j == 0 ? round : 0U);
        }
        keys_[i + j] = static_cast<std::uint8_t>(keys_[i - 16U + j] ^ v);
      }
      round = i % 16U == 0 ? twice(round) : round;
    }
    return true;
  }
  [[nodiscard]] bool encrypt(span<std::byte> block) noexcept {
    block_type s = load(block);
    add(s, 0);
    for (std::size_t round = 1; round <= 10; ++round) {
      block_type t{};
      for (std::size_t i = 0; i < 16; ++i) {
        t[i] = aes_boxes.to[s[(i + i % 4U * 4U) % 16U]];
      }
      s = round == 10 ? t : mix(t, 2, 3, 1, 1);
      add(s, round);
    }
    store(s, block);
    return true;
  }
  void decrypt(span<std::byte> block) noexcept {
    block_type s = load(block);
    for (std::size_t round = 10; round != 0; --round) {
      add(s, round);
      const block_type t = round == 10 ? s : mix(s, 14, 11, 13, 9);
      for (std::size_t i = 0; i < 16; ++i) {
        s[(i + i % 4U * 4U) % 16U] = aes_boxes.back[t[i]];
      }
    }
    add(s, 0);
    store(s, block);
  }

private:
  using block_type = array<std::uint8_t, 16>;
  static block_type load(span<const std::byte> from) noexcept {
    block_type s{};
    for (std::size_t i = 0; i < 16; ++i) {
      s[i] = std::to_integer<std::uint8_t>(from[i]);
    }
    return s;
  }
  static void store(const block_type &s, span<std::byte> to) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
      to[i] = std::byte{s[i]};
    }
  }
  void add(block_type &s, std::size_t round) const noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
      s[i] = static_cast<std::uint8_t>(s[i] ^ keys_[round * 16U + i]);
    }
  }
  static block_type mix(const block_type &s, unsigned a, unsigned b, unsigned c, unsigned d) noexcept {
    block_type t{};
    for (std::size_t i = 0; i < 16; ++i) {
      const std::size_t column = i / 4U * 4U;
      t[i] = static_cast<std::uint8_t>(times(s[i], a) ^ times(s[column + (i + 1U) % 4U], b) ^
                                       times(s[column + (i + 2U) % 4U], c) ^ times(s[column + (i + 3U) % 4U], d));
    }
    return t;
  }

  array<std::uint8_t, 176> keys_{};
};

/** @brief What a device has sent. */
struct heard {
  bool good{false}; ///< It was made with the right key.
  bool confirmed{false};
  bool acknowledges{false};
  bool asks{false};
  std::uint32_t counter{0};
  std::vector<std::byte> options{};
  int port{-1};
  std::vector<std::byte> payload{};
};
/** @brief What to answer. */
struct answer {
  std::vector<std::byte> options{};
  int port{-1};
  std::vector<std::byte> payload{};
  bool confirmed{false};
  bool acknowledges{false};
  bool more{false};
};

/** @brief A network with one device. */
class network {
public:
  explicit network(const lorawan::aes_key &key) noexcept : key_(key) {}

  std::uint32_t address{0x2601'2E43};
  lorawan::session_keys keys{};
  std::uint32_t down{0};
  std::uint32_t up{0}; ///< The next one.
  std::uint32_t nonce{1};
  int last_join{-1}; ///< The nonce of the device.

  /** @brief Answers a join. @p rates: of the windows; @p list: none, or 16 bytes. Empty if it is no good request. */
  std::vector<std::byte> join(span<const std::byte> request, std::uint8_t rates, std::uint8_t delay,
                              const std::vector<std::byte> &list = {}) {
    if (request.size() != 23 || tag(request.first(19)) != std::vector<std::byte>(request.begin() + 19, request.end())) {
      return {};
    }
    const auto theirs = static_cast<std::uint16_t>(lorawan::detail::get(request.subspan(17, 2)));
    last_join = theirs;
    lorawan::join_accept a;
    a.nonce = nonce++;
    a.network = 0x13;
    array<std::byte, 13> head{};
    const span<std::byte> all = head.as_span();
    all[0] = std::byte{0x20};
    lorawan::detail::put(all.subspan(1, 3), a.nonce);
    lorawan::detail::put(all.subspan(4, 3), a.network);
    lorawan::detail::put(all.subspan(7, 4), address);
    all[11] = std::byte{rates};
    all[12] = std::byte{delay};
    std::vector<std::byte> m;
    append(m, all);
    append(m, span<const std::byte>(list));
    const std::vector<std::byte> proof = tag(span<const std::byte>(m));
    append(m, span<const std::byte>(proof));
    small_aes aes;
    (void)aes.begin(key_.as_span());
    for (std::size_t at = 1; at < m.size(); at += 16) {
      aes.decrypt(span<std::byte>(m).subspan(at, 16));
    }
    keys = lorawan::keys_of<small_aes>(key_, a, theirs).value_or(lorawan::session_keys{});
    down = 0;
    up = 0;
    return m;
  }

  heard hear(span<const std::byte> message) {
    heard h;
    std::vector<std::byte> copy(message.begin(), message.end());
    const auto f = lorawan::frame::parse(span<std::byte>(copy));
    if (!f || f->address != address) {
      return h;
    }
    h.counter = (up & 0xFFFF'0000U) | f->counter;
    h.counter += up != 0 && h.counter < up - 1U ? 0x1'0000U : 0U; // the last one may come again
    h.good = lorawan::is_authentic<small_aes>(keys.network, message, lorawan::direction::up, address, h.counter);
    h.confirmed = f->type == lorawan::frame_type::confirmed_up;
    h.acknowledges = f->acknowledges;
    h.asks = f->asks;
    h.options.assign(f->options.begin(), f->options.end());
    h.port = f->port ? int{*f->port} : -1;
    (void)lorawan::encrypt<small_aes>(keys.application, f->payload, lorawan::direction::up, address, h.counter);
    h.payload.assign(f->payload.begin(), f->payload.end());
    up = h.good ? h.counter + 1U : up;
    return h;
  }

  std::vector<std::byte> say(const answer &a) {
    array<std::byte, 8> first{};
    const span<std::byte> head = first.as_span();
    head[0] = a.confirmed ? std::byte{0xA0} : std::byte{0x60};
    lorawan::detail::put(head.subspan(1, 4), address);
    head[5] = static_cast<std::byte>((a.acknowledges ? 0x20U : 0U) | (a.more ? 0x10U : 0U) | (a.options.size() & 15U));
    lorawan::detail::put(head.subspan(6, 2), down);
    std::vector<std::byte> m;
    append(m, head);
    append(m, span<const std::byte>(a.options));
    if (a.port >= 0) {
      m.push_back(static_cast<std::byte>(a.port));
      std::vector<std::byte> payload = a.payload;
      (void)lorawan::encrypt<small_aes>(a.port == 0 ? keys.network : keys.application, span<std::byte>(payload),
                                        lorawan::direction::down, address, down);
      append(m, span<const std::byte>(payload));
    }
    const auto proof =
        lorawan::proof_of<small_aes>(keys.network, span<const std::byte>(m), lorawan::direction::down, address, down)
            .value_or(array<std::byte, 4>{});
    append(m, proof.as_span());
    ++down;
    return m;
  }

private:
  static void append(std::vector<std::byte> &to, span<const std::byte> from) {
    for (const std::byte b : from) {
      to.push_back(b);
    }
  }
  [[nodiscard]] std::vector<std::byte> tag(span<const std::byte> message) const {
    reloco::detail::cmac<small_aes> h(key_.as_span());
    h.update(message);
    const reloco::cmac_tag all = h.finish().value_or(reloco::cmac_tag{});
    return {all.begin(), all.begin() + 4};
  }

  lorawan::aes_key key_;
};

} // namespace lorawan_test
