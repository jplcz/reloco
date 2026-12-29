// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// A small SSH client, for the tests of ssh.hpp and io/ssh.hpp.

#include <reloco/array.hpp>
#include <reloco/byte_cursor.hpp>
#include <reloco/digest.hpp>
#include <reloco/key_exchange.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/signature.hpp>
#include <reloco/span.hpp>
#include <reloco/ssh.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace ssh_test {

namespace wire = reloco::detail::ssh;
using reloco::span;
using reloco::string_view;
using reloco::detail::pk_kind;
using blob = std::vector<std::byte>;
using cipher = wire::cipher<reloco::aes_256_gcm>;

// Mbed TLS has no Ed25519.
inline constexpr pk_kind host_kind =
    reloco::detail::pk_engine<pk_kind::ed25519>::signs ? pk_kind::ed25519 : pk_kind::ecdsa_p256;
using host_key = reloco::detail::signer<host_kind>;
inline constexpr string_view host_name = wire::names_of(host_kind).key;

inline reloco::result<void> count_up(span<std::byte> out) noexcept { // random enough for a test
  unsigned n = 17;
  for (std::byte &b : out) {
    b = static_cast<std::byte>(n & 0xFFU);
    n += 29;
  }
  return {};
}

inline void append(blob &to, span<const std::byte> bytes) {
  for (const std::byte b : bytes) {
    to.push_back(b);
  }
}
inline void drop(blob &from, std::size_t count) { // its first bytes
  const blob rest = [&] {
    blob out;
    append(out, span<const std::byte>(from).subspan(count));
    return out;
  }();
  from = rest;
}

struct RELOCO_OWNER message {
  blob bytes;
  explicit message(std::uint8_t type) { byte(type); }
  message &byte(unsigned v) RELOCO_LIFETIMEBOUND {
    bytes.push_back(static_cast<std::byte>(v));
    return *this;
  }
  message &number(std::uint32_t v) RELOCO_LIFETIMEBOUND {
    return byte(v >> 24U).byte(v >> 16U & 0xFFU).byte(v >> 8U & 0xFFU).byte(v & 0xFFU);
  }
  message &raw(span<const std::byte> v) RELOCO_LIFETIMEBOUND {
    append(bytes, v);
    return *this;
  }
  message &text(span<const std::byte> v) RELOCO_LIFETIMEBOUND {
    return number(static_cast<std::uint32_t>(v.size())).raw(v);
  }
  message &text(string_view v) RELOCO_LIFETIMEBOUND { return text(v.as_bytes()); }
};

/** @brief Numbers one after the other, each as SSH has it. */
inline blob numbers_of(span<const std::byte> a, span<const std::byte> b = {}) {
  reloco::array<std::byte, 80> room{};
  const std::size_t size = [&room, a, b] {
    wire::writer w(room.as_span());
    w.big_number(a);
    if (!b.empty()) {
      w.big_number(b);
    }
    return w.size();
  }();
  blob out;
  append(out, room.as_span().first(size));
  return out;
}

/**
 * @brief The client's half of SSH, for tests: what the server says is checked on the way. The class derived from it
 * brings the bytes to the server and back.
 */
class ssh_client {
public:
  ssh_client() = default;
  ssh_client(const ssh_client &) = delete;
  ssh_client &operator=(const ssh_client &) = delete;
  virtual ~ssh_client() = default;

  virtual void send_raw(span<const std::byte> bytes) = 0;
  /** @brief Adds what the server has sent to `from_server_`. */
  virtual void read_output() = 0;
  /** @brief Lets the server work. There must be no event. */
  virtual void take_events() = 0;

  void send(const message &m) {
    const std::size_t tag = seals_.has_value() ? 16 : 0;
    const std::size_t block = tag != 0 ? 16 : 8;
    const std::size_t head = tag != 0 ? 1 : 5;
    std::size_t padding = block - (head + m.bytes.size()) % block;
    padding += padding < 4 ? block : 0;
    blob packet;
    message length(0);
    length.bytes.clear();
    length.number(static_cast<std::uint32_t>(1 + m.bytes.size() + padding)).byte(static_cast<unsigned>(padding));
    packet = length.bytes;
    append(packet, m.bytes);
    packet.resize(packet.size() + padding);
    if (tag != 0) {
      const auto made = seals_->seal(span<std::byte>(packet).subspan(4), span<const std::byte>(packet).first(4));
      ASSERT_TRUE(made);
      append(packet, made->as_span());
    }
    send_raw(packet);
  }
  /** @brief The next message of the server; empty if there is none. */
  blob receive() {
    read_output();
    const std::size_t tag = opens_.has_value() ? 16 : 0;
    if (from_server_.size() < 5) {
      return {};
    }
    reloco::byte_reader in(from_server_);
    const auto length = in.try_read_be<std::uint32_t>();
    const std::size_t size = length ? *length : 0;
    EXPECT_GE(from_server_.size(), 4 + size + tag);
    span<std::byte> all = span<std::byte>(from_server_).first(4 + size + tag);
    if (tag != 0) {
      EXPECT_TRUE(opens_->open(all.subspan(4, size), all.first(4), all.subspan(4 + size)));
    }
    const auto padding = std::to_integer<std::size_t>(all[4]);
    EXPECT_GE(padding, 4U);
    EXPECT_EQ((tag != 0 ? size % 16 : (size + 4) % 8), 0U);
    const span<const std::byte> payload = all.subspan(5, size - 1 - padding);
    blob out;
    append(out, payload);
    drop(from_server_, 4 + size + tag);
    return out;
  }
  void expect(std::uint8_t type) {
    last = receive();
    ASSERT_FALSE(last.empty()) << "wanted " << int{type};
    ASSERT_EQ(std::to_integer<int>(last.at(0)), int{type});
  }

  // The steps of a login.

  message hello(string_view exchanges = "curve25519-sha256,kex-strict-c-v00@openssh.com",
                string_view ciphers = wire::cipher_name, unsigned guesses = 0) const {
    message m(wire::msg_kexinit);
    const blob cookie(16);
    m.raw(cookie);
    m.text(exchanges).text(host_name).text(ciphers).text(ciphers).text("none").text("none").text("none").text("none");
    m.text("").text("").byte(guesses).number(0);
    return m;
  }
  void version() {
    read_output();
    const string_view want = "SSH-2.0-reloco\r\n";
    ASSERT_GE(from_server_.size(), want.size());
    EXPECT_TRUE(span<const std::byte>(from_server_).first(want.size()).equals(want.as_bytes()));
    drop(from_server_, want.size());
    send_raw(string_view("SSH-2.0-test\r\n").as_bytes());
    expect(wire::msg_kexinit);
  }
  void exchange(const message &mine) { // the server's hello is in `last`
    const blob theirs = last;
    send(mine);
    finish_exchange(mine, theirs);
  }
  void finish_exchange(const message &mine, const blob &theirs) {
    reloco::array<std::byte, 32> random{};
    random.fill(std::byte{0x33});
    reloco::x25519 me(random.as_span());
    const auto half = me.public_key();
    ASSERT_TRUE(half);
    send(message(wire::msg_kex_init).text(half->as_span()));
    take_events();
    expect(wire::msg_kex_reply);
    const blob reply = last;
    reloco::byte_reader in(reply);
    ASSERT_TRUE(in.try_skip(1));
    const auto host = wire::read_bytes(in);
    const auto their_half = wire::read_bytes(in);
    const auto signature = wire::read_bytes(in);
    ASSERT_TRUE(host && their_half && signature);
    ASSERT_EQ(their_half->size(), 32U);
    reloco::x25519_public_key them{};
    them.as_span().copy_from(*their_half);
    const auto k = me.agree(them);
    ASSERT_TRUE(k);
    const blob shared = numbers_of(k->expose().as_span());

    message all(0);
    all.bytes.clear();
    all.text("SSH-2.0-test").text("SSH-2.0-reloco").text(mine.bytes).text(theirs).text(*host);
    all.text(half->as_span()).text(*their_half).raw(shared);
    const auto h = reloco::sha256(all.bytes);
    ASSERT_TRUE(h);
    EXPECT_TRUE(wire::verify<host_kind>(*host, h->as_span(), *signature));
    if (!session) {
      session = *h;
    }
    expect(wire::msg_newkeys);
    opens_.emplace(material(shared, *h, *session, 'B', 'D').as_span());
    send(message(wire::msg_newkeys));
    seals_.emplace(material(shared, *h, *session, 'A', 'C').as_span());
    take_events();
  }
  static reloco::array<std::byte, cipher::material> material(span<const std::byte> shared,
                                                             const reloco::sha256_digest &h,
                                                             const reloco::sha256_digest &id, char iv, char key) {
    reloco::array<std::byte, cipher::material> made{};
    for (const char letter : {iv, key}) {
      const reloco::array<char, 1> which{letter};
      reloco::sha256_hasher hash;
      hash.update(shared).update(h.as_span()).update(string_view(which.data(), 1)).update(id.as_span());
      const auto digest = hash.finish();
      EXPECT_TRUE(digest);
      const span<std::byte> part = letter == iv ? made.as_span().first(12) : made.as_span().subspan(12);
      part.copy_from(digest->as_span().first(part.size()));
    }
    return made;
  }
  void service() {
    version();
    exchange(hello());
    send(message(wire::msg_service_request).text("ssh-userauth"));
    take_events();
    expect(wire::msg_service_accept);
  }
  static message password(string_view word, string_view user = "admin") {
    return message(wire::msg_login).text(user).text("ssh-connection").text("password").byte(0).text(word);
  }
  static message request(string_view type, bool wants = true) {
    return message(wire::msg_channel_request).number(0).text(type).byte(wants ? 1 : 0);
  }

  reloco::optional<reloco::sha256_digest> session;
  blob last;

protected:
  blob from_server_;

private:
  reloco::optional<cipher> opens_;
  reloco::optional<cipher> seals_;
};

} // namespace ssh_test
