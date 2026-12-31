// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ssh_client.hpp.
//
// Checked: whatever a server sends, before the keys and after them, ends in events or one error that stays; there is
// always a way on; nobody gets the login before the server's key was looked at; and the client keeps to the window.

#include "ssh_fuzz.hpp"

#include <reloco/ssh_client.hpp>

namespace {

using namespace ssh_fuzz;
using client_type = reloco::basic_ssh_client<false>;

struct session {
  session(std::size_t room, const reloco::ssh_client_settings &settings)
      : in(room), out(room), client(reloco::ssh_random(no_random), in, out, settings) {
    RELOCO_FUZZ_CHECK_OK(client.start());
  }

  /** @brief Everything that happens until the client wants more. */
  void run() {
    for (int steps = 0; !over; ++steps) {
      RELOCO_FUZZ_CHECK(steps < 100000);
      const auto n = std::min<std::size_t>(client.output().size(), 777);
      add(sent, client.output().first(n));
      client.sent(n);
      const auto e = client.next();
      if (!e) {
        if (e.error() == error::busy) {
          RELOCO_FUZZ_CHECK(!client.output().empty());
          continue;
        }
        const auto again = client.next();
        RELOCO_FUZZ_CHECK(!again && again.error() == e.error());
        over = true;
        break;
      }
      if (e->kind == ssh_event_kind::none) {
        if (client.output().empty()) {
          return;
        }
        continue;
      }
      on(*e);
    }
  }
  void on(const reloco::ssh_event &e) {
    for (const span<const std::byte> part : {e.text.as_bytes(), e.key, e.data}) {
      for (const std::byte b : part) { // all of it is there to be read
        seen += std::to_integer<unsigned>(b);
      }
    }
    switch (e.kind) {
    case ssh_event_kind::host:
      RELOCO_FUZZ_CHECK(!host_seen && !e.key.empty());
      host_seen = true;
      RELOCO_FUZZ_CHECK_OK(client.allow());
      break;
    case ssh_event_kind::login:
      RELOCO_FUZZ_CHECK(host_seen && !client.logged_in());
      if (replies < 9) {
        RELOCO_FUZZ_CHECK_OK(client.log_in("a", "b"));
      }
      break;
    case ssh_event_kind::ready:
      RELOCO_FUZZ_CHECK(client.logged_in());
      RELOCO_FUZZ_CHECK_OK(client.subsystem("sftp"));
      break;
    case ssh_event_kind::refused:
      (void)client.shell();
      break;
    case ssh_event_kind::started:
      program = true;
      write(string_view("some input").as_bytes());
      break;
    case ssh_event_kind::data:
    case ssh_event_kind::error_output:
      RELOCO_FUZZ_CHECK(!e.data.empty());
      write(e.data);
      break;
    case ssh_event_kind::end_of_input:
      (void)client.end_input();
      break;
    case ssh_event_kind::writable: {
      RELOCO_FUZZ_CHECK(program);
      const reloco::array<std::byte, 3> more{};
      if (replies < 500) {
        write(more.as_span());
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
  }
  void write(span<const std::byte> data) {
    const auto n = client.write(data);
    RELOCO_FUZZ_CHECK(!n || (program && *n <= data.size()));
  }
  void receive(span<const std::byte> all) {
    while (!all.empty() && !over) {
      const span<std::byte> room = client.receive_room();
      RELOCO_FUZZ_CHECK(!room.empty()); // it either takes what is there, or says that it is too large
      const std::size_t n = std::min(room.size(), all.size());
      room.first(n).copy_from(all.first(n));
      client.received(n);
      all = all.subspan(n);
      run();
    }
  }
  void send(const bytes &payload) {
    const bytes packet = packet_of(payload, seals);
    receive(packet);
  }

  // The server's half.

  void exchange_keys() {
    run();
    at = wire::our_version.size() + 2;
    const bytes theirs = payload_at(sent, at);
    receive(string_view("SSH-2.0-x\r\n").as_bytes());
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
    const bytes init = payload_at(sent, at);
    reloco::byte_reader r(init);
    RELOCO_FUZZ_CHECK_OK(r.try_skip(1));
    const auto other = wire::read_bytes(r);
    RELOCO_FUZZ_CHECK(other && other->size() == 32 && r.at_end());
    reloco::array<std::byte, 32> random{};
    random.fill(std::byte{0x33});
    reloco::x25519 me(random.as_span());
    const auto half = me.public_key();
    RELOCO_FUZZ_CHECK_OK(half);
    reloco::x25519_public_key them{};
    them.as_span().copy_from(*other);
    const auto k = me.agree(them);
    RELOCO_FUZZ_CHECK_OK(k);
    reloco::array<std::byte, 40> number{};
    wire::writer w(number.as_span());
    w.big_number(k->expose().as_span());
    bytes host;
    add_text(host, string_view("ssh-ed25519"));
    add_text(host, random.as_span());
    bytes all;
    add_text(all, wire::our_version);
    add_text(all, string_view("SSH-2.0-x"));
    add_text(all, theirs);
    add_text(all, mine);
    add_text(all, host);
    add_text(all, *other);
    add_text(all, half->as_span());
    add(all, number.as_span().first(w.size()));
    const auto h = reloco::sha256(all);
    RELOCO_FUZZ_CHECK_OK(h);
    bytes signature;
    add_text(signature, string_view("ssh-ed25519"));
    const bytes value(64, std::byte{0x33});
    add_text(signature, value);
    bytes reply(1, std::byte{wire::msg_kex_reply});
    add_text(reply, host);
    add_text(reply, half->as_span());
    add_text(reply, signature);
    send(reply);
    RELOCO_FUZZ_CHECK(host_seen);
    send(bytes(1, std::byte{wire::msg_newkeys}));
    reloco::array<std::byte, cipher::material> made{};
    RELOCO_FUZZ_CHECK_OK(wire::derive_pair(*h, number.as_span().first(w.size()), *h, false, made.as_span()));
    seals.emplace(made.as_span());
    RELOCO_FUZZ_CHECK(!over);
  }

  bytes in;
  bytes out;
  client_type client;
  reloco::optional<cipher> seals;
  bytes sent;
  std::size_t at{0};
  unsigned seen{0};
  unsigned replies{0};
  bool host_seen{false};
  bool program{false};
  bool over{false};
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned how = in.take_byte();
  reloco::ssh_client_settings settings;
  settings.window = 1U + in.take_byte() * 9U;
  session s(client_type::min_room + (how & 8U) * 100, settings);
  if ((how & 1U) == 0) { // what is no SSH, or packets without a cipher
    if ((how & 2U) == 0) {
      s.run();
      s.receive(string_view("SSH-2.0-x\r\n").as_bytes());
    }
    s.receive(in.bytes());
    return 0;
  }
  s.exchange_keys();
  if ((how & 16U) == 0) {
    bytes service(1, std::byte{wire::msg_service_accept});
    add_text(service, string_view("ssh-userauth"));
    s.send(service);
    if ((how & 32U) == 0) {
      s.send(bytes(1, std::byte{wire::msg_login_success}));
      if ((how & 64U) == 0) {
        bytes confirm(1, std::byte{wire::msg_channel_confirm});
        for (const std::uint32_t v : {0U, 5U, 100U, 60U}) {
          add_number(confirm, v);
        }
        s.send(confirm);
        bytes yes(1, std::byte{wire::msg_channel_success});
        add_number(yes, 0);
        s.send(yes);
        RELOCO_FUZZ_CHECK(s.program || settings.window == 0);
      }
    }
  }
  span<const std::byte> rest = in.bytes(); // messages, each behind its length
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
