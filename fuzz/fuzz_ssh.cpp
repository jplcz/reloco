// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ssh.hpp.
//
// Checked: whatever a client sends, before the keys and after them, ends in events or one error that stays; there is
// always a way on; nobody is let in without being allowed; and the server keeps to the client's window.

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

namespace {

namespace wire = reloco::detail::ssh;
using reloco::error;
using reloco::span;
using reloco::ssh_event_kind;
using reloco::string_view;
using bytes = std::vector<std::byte>;
using cipher = wire::cipher<reloco::chacha20_poly1305>;
using host_key = reloco::ed25519_signer;
using server_type = reloco::ssh_server<host_key, false>;

reloco::result<void> no_random(span<std::byte> out) noexcept {
  out.fill(std::byte{0x5A});
  return {};
}
void add(bytes &to, span<const std::byte> v) { to.insert(to.end(), v.begin(), v.end()); }
void add_number(bytes &to, std::uint32_t v) {
  for (const unsigned shift : {24U, 16U, 8U, 0U}) {
    to.push_back(static_cast<std::byte>(v >> shift & 0xFFU));
  }
}
void add_text(bytes &to, span<const std::byte> v) {
  add_number(to, static_cast<std::uint32_t>(v.size()));
  add(to, v);
}
void add_text(bytes &to, string_view v) { add_text(to, v.as_bytes()); }

struct session {
  explicit session(std::size_t room, const reloco::ssh_settings &settings)
      : in(room), out(room), key(secret.as_span()), server(key, reloco::ssh_random(no_random), in, out, settings) {
    RELOCO_FUZZ_CHECK_OK(server.start());
  }

  /** @brief Everything that happens until the server wants more. */
  void run() {
    for (int steps = 0; !over; ++steps) {
      RELOCO_FUZZ_CHECK(steps < 100000);
      const auto n = std::min<std::size_t>(server.output().size(), 777);
      add(sent, server.output().first(n));
      server.sent(n);
      const auto e = server.next();
      if (!e) {
        if (e.error() == error::busy) {
          RELOCO_FUZZ_CHECK(!server.output().empty());
          continue;
        }
        const auto again = server.next();
        RELOCO_FUZZ_CHECK(!again && again.error() == e.error());
        over = true;
        break;
      }
      if (e->kind == ssh_event_kind::none) {
        if (server.output().empty()) {
          return;
        }
        continue;
      }
      on(*e);
    }
  }
  void on(const reloco::ssh_event &e) {
    for (const span<const std::byte> part : {e.user.as_bytes(), e.text.as_bytes(), e.key, e.password, e.data}) {
      for (const std::byte b : part) { // all of it is there to be read
        seen += std::to_integer<unsigned>(b);
      }
    }
    switch (e.kind) {
    case ssh_event_kind::login:
      RELOCO_FUZZ_CHECK(!server.logged_in());
      if (e.user == string_view("a") || replies % 4 == 1) {
        allowed = true;
        RELOCO_FUZZ_CHECK_OK(server.allow());
      }
      break;
    case ssh_event_kind::shell:
    case ssh_event_kind::command:
    case ssh_event_kind::subsystem:
      RELOCO_FUZZ_CHECK(server.logged_in());
      if (replies % 3 != 1) {
        RELOCO_FUZZ_CHECK_OK(server.allow());
        program = true;
      }
      break;
    case ssh_event_kind::data:
      RELOCO_FUZZ_CHECK(program && !e.data.empty());
      echo(e.data);
      break;
    case ssh_event_kind::end_of_input:
      if (program) {
        (void)server.finish(1);
      }
      break;
    case ssh_event_kind::writable: {
      RELOCO_FUZZ_CHECK(program);
      const reloco::array<std::byte, 3> more{};
      if (replies < 500) {
        echo(more.as_span());
      }
      break;
    }
    case ssh_event_kind::closed:
      program = false;
      break;
    case ssh_event_kind::disconnected:
      over = true;
      break;
    default:
      break;
    }
    ++replies;
    RELOCO_FUZZ_CHECK(!server.logged_in() || allowed);
  }
  void echo(span<const std::byte> data) {
    const auto n = server.write(data);
    RELOCO_FUZZ_CHECK(!n || *n <= data.size());
  }
  void receive(span<const std::byte> all) {
    while (!all.empty() && !over) {
      const span<std::byte> room = server.receive_room();
      if (room.empty()) {
        RELOCO_FUZZ_CHECK(false); // it either takes what is there, or says that it is too large
      }
      const std::size_t n = std::min(room.size(), all.size());
      room.first(n).copy_from(all.first(n));
      server.received(n);
      all = all.subspan(n);
      run();
    }
  }

  // The client's half.

  void send(const bytes &payload) {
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
    receive(packet);
  }
  /** @brief The payload of the server's next packet, which has no cipher yet. */
  bytes take() {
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
  void exchange_keys() {
    run();
    at = wire::our_version.size() + 2;
    receive(string_view("SSH-2.0-x\r\n").as_bytes());
    const bytes theirs = take();
    bytes mine;
    mine.push_back(std::byte{wire::msg_kexinit});
    mine.resize(17);
    for (const string_view list : {string_view("curve25519-sha256"), string_view("ssh-ed25519"), wire::cipher_name,
                                   wire::cipher_name, string_view("none"), string_view("none"), string_view("none"),
                                   string_view("none"), string_view(), string_view()}) {
      add_text(mine, list);
    }
    mine.resize(mine.size() + 5);
    send(mine);
    bytes init;
    bytes made;
    reloco::array<std::byte, 32> random{};
    random.fill(std::byte{0x33});
    reloco::x25519 me(random.as_span());
    const auto half = me.public_key();
    RELOCO_FUZZ_CHECK_OK(half);
    init.push_back(std::byte{wire::msg_kex_init});
    add_text(init, half->as_span());
    send(init);
    const bytes reply = take();
    reloco::byte_reader r(reply);
    RELOCO_FUZZ_CHECK_OK(r.try_skip(1));
    const auto host = wire::read_bytes(r);
    const auto other = wire::read_bytes(r);
    const auto signature = wire::read_bytes(r);
    RELOCO_FUZZ_CHECK(host && other && signature && other->size() == 32);
    reloco::x25519_public_key them{};
    them.as_span().copy_from(*other);
    const auto k = me.agree(them);
    RELOCO_FUZZ_CHECK_OK(k);
    reloco::array<std::byte, 40> number{};
    wire::writer w(number.as_span());
    w.big_number(k->expose().as_span());
    bytes all;
    add_text(all, string_view("SSH-2.0-x"));
    add_text(all, wire::our_version);
    add_text(all, mine);
    add_text(all, theirs);
    add_text(all, *host);
    add_text(all, half->as_span());
    add_text(all, *other);
    add(all, number.as_span().first(w.size()));
    const auto h = reloco::sha256(all);
    RELOCO_FUZZ_CHECK_OK(h);
    for (const char letter : {'A', 'C'}) {
      const reloco::array<char, 1> which{letter};
      reloco::sha256_hasher hash;
      hash.update(number.as_span().first(w.size())).update(h->as_span()).update(string_view(which.data(), 1));
      hash.update(h->as_span());
      const auto digest = hash.finish();
      RELOCO_FUZZ_CHECK_OK(digest);
      add(made, digest->as_span().first(letter == 'A' ? 12 : 32));
    }
    send(bytes(1, std::byte{wire::msg_newkeys}));
    seals.emplace(made);
    RELOCO_FUZZ_CHECK(!over);
  }

  reloco::array<std::byte, 32> secret{};
  bytes in;
  bytes out;
  host_key key;
  server_type server;
  reloco::optional<cipher> seals;
  bytes sent;
  std::size_t at{0};
  unsigned seen{0};
  unsigned replies{0};
  bool allowed{false};
  bool program{false};
  bool over{false};
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned how = in.take_byte();
  reloco::ssh_settings settings;
  settings.window = 1U + in.take_byte() * 9U;
  settings.max_attempts = 1 + how / 64;
  settings.passwords = (how & 4U) == 0;
  session s(server_type::min_room + (how & 8U) * 100, settings);
  if ((how & 1U) == 0) { // what is no SSH, or packets without a cipher
    if ((how & 2U) == 0) {
      s.run();
      s.receive(string_view("SSH-2.0-x\r\n").as_bytes());
    }
    s.receive(in.bytes());
    return 0;
  }
  s.exchange_keys();
  span<const std::byte> rest = in.bytes(); // messages, each behind its length
  if ((how & 16U) == 0) {
    bytes service(1, std::byte{wire::msg_service_request});
    add_text(service, string_view("ssh-userauth"));
    s.send(service);
    if ((how & 32U) == 0) {
      bytes login(1, std::byte{wire::msg_login});
      for (const string_view t : {string_view("a"), string_view("ssh-connection"), string_view("password")}) {
        add_text(login, t);
      }
      login.push_back(std::byte{0});
      add_text(login, string_view("p"));
      s.send(login);
    }
  }
  while (!rest.empty() && !s.over) {
    const std::size_t n = std::min(std::to_integer<std::size_t>(rest[0]), rest.size() - 1);
    bytes payload;
    add(payload, rest.subspan(1, n));
    rest = rest.subspan(1 + n);
    if (!payload.empty()) {
      s.send(payload);
    }
  }
  return 0;
}
