// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ssh.hpp, with a small client of its own. It needs a crypto library with AES-GCM, X25519 and signatures.

#if !defined(RELOCO_CRYPTO_CNG) && !defined(RELOCO_CRYPTO_COMMONCRYPTO)

#include "ssh_test_client.hpp"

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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using namespace ssh_test;
using reloco::error;
using reloco::ssh_event_kind;

/** @brief A server, and the client that it talks to. */
class connection : public ssh_client {
public:
  explicit connection(const reloco::ssh_settings &settings = {}, std::size_t room = 4096)
      : in_(room), out_(room), key_(secret_.as_span()),
        server(key_, reloco::ssh_random(count_up), in_, out_, settings) {}

  void send_raw(span<const std::byte> bytes) override {
    while (!bytes.empty()) {
      const span<std::byte> room = server.receive_room();
      ASSERT_FALSE(room.empty());
      const std::size_t n = std::min(room.size(), bytes.size());
      room.first(n).copy_from(bytes.first(n));
      server.received(n);
      bytes = bytes.subspan(n);
      if (!bytes.empty()) {
        take_events();
      }
    }
  }
  /** @brief The next event, after what the server has to send was read. */
  reloco::result<reloco::ssh_event> next() {
    read_output();
    return server.next();
  }
  /** @brief For between the pieces of something long. */
  void take_events() override {
    const auto e = next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::none);
  }
  void read_output() override {
    while (!server.output().empty()) {
      const std::size_t n = std::min<std::size_t>(server.output().size(), 100);
      append(from_server_, server.output().first(n));
      server.sent(n);
    }
  }
  void begin() {
    ASSERT_TRUE(server.start());
    version();
  }
  void login() {
    ASSERT_TRUE(server.start());
    service();
    send(password("secret"));
    const auto e = next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::login);
    EXPECT_EQ(e->user, "admin");
    EXPECT_TRUE(e->password.equals(string_view("secret").as_bytes()));
    EXPECT_TRUE(e->key.empty());
    EXPECT_FALSE(server.logged_in());
    ASSERT_TRUE(server.allow());
    EXPECT_TRUE(server.logged_in());
    expect(wire::msg_login_success);
  }
  void shell(std::uint32_t window = 1000, std::uint32_t max_packet = 100) {
    login();
    send(message(wire::msg_channel_open).text("session").number(7).number(window).number(max_packet));
    take_events();
    expect(wire::msg_channel_confirm);
    send(request("shell"));
    const auto e = next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::shell);
    ASSERT_TRUE(server.allow());
    expect(wire::msg_channel_success);
  }
  /** @brief The error that ends the connection; the client is told. */
  void expect_end(error why) {
    const auto e = next();
    ASSERT_FALSE(e);
    EXPECT_EQ(e.error(), why);
    expect(wire::msg_disconnect);
    const auto again = next();
    ASSERT_FALSE(again);
    EXPECT_EQ(again.error(), why);
  }

private:
  static constexpr reloco::array<std::byte, 32> make_secret() {
    reloco::array<std::byte, 32> s{};
    s.fill(std::byte{0x42});
    return s;
  }
  reloco::array<std::byte, 32> secret_ = make_secret();
  blob in_;
  blob out_;
  host_key key_;

public:
  reloco::ssh_server<host_key> server;
};

TEST(Ssh, ShellFromStartToEnd) {
  connection c;
  c.shell();
  const auto wrote = c.server.write(string_view("hello").as_bytes());
  ASSERT_TRUE(wrote);
  EXPECT_EQ(*wrote, 5U);
  c.expect(wire::msg_data);
  EXPECT_EQ(c.last, message(wire::msg_data).number(7).text("hello").bytes);
  ASSERT_TRUE(c.server.write_error(string_view("no").as_bytes()));
  c.expect(wire::msg_more_data);
  EXPECT_EQ(c.last, message(wire::msg_more_data).number(7).number(1).text("no").bytes);

  c.send(message(wire::msg_data).number(0).text("ls\n"));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::data);
    EXPECT_TRUE(e->data.equals(string_view("ls\n").as_bytes()));
  }
  c.send(message(wire::msg_eof).number(0));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    EXPECT_EQ(e->kind, ssh_event_kind::end_of_input);
  }
  ASSERT_TRUE(c.server.finish(3));
  EXPECT_EQ(c.server.finish(3).error(), error::invalid_state);
  EXPECT_EQ(c.server.write({}).error(), error::invalid_state);
  c.expect(wire::msg_channel_request);
  EXPECT_EQ(c.last, message(wire::msg_channel_request).number(7).text("exit-status").byte(0).number(3).bytes);
  c.expect(wire::msg_eof);
  c.expect(wire::msg_close);
  c.send(message(wire::msg_close).number(0));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    EXPECT_EQ(e->kind, ssh_event_kind::closed);
  }
  c.send(message(wire::msg_disconnect).number(11).text("").text(""));
  const auto e = c.next();
  ASSERT_TRUE(e);
  EXPECT_EQ(e->kind, ssh_event_kind::disconnected);
}
TEST(Ssh, TerminalCommandAndSignal) {
  connection c;
  c.login();
  c.send(message(wire::msg_channel_open).text("session").number(7).number(1000).number(100));
  c.take_events();
  c.expect(wire::msg_channel_confirm);
  c.send(connection::request("pty-req").text("xterm").number(80).number(24).number(0).number(0).text(""));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::terminal);
    EXPECT_EQ(e->text, "xterm");
    EXPECT_EQ(e->columns, 80U);
    EXPECT_EQ(e->rows, 24U);
  }
  c.expect(wire::msg_channel_success);
  c.send(connection::request("env").text("A").text("B"));
  c.take_events();
  c.expect(wire::msg_channel_failure);
  EXPECT_EQ(c.server.write({}).error(), error::invalid_state); // there is no program yet
  c.send(connection::request("subsystem").text("sftp"));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::subsystem);
    EXPECT_EQ(e->text, "sftp");
  }
  c.take_events(); // not allowed, so refused
  c.expect(wire::msg_channel_failure);
  c.send(connection::request("exec").text("reboot"));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::command);
    EXPECT_EQ(e->text, "reboot");
  }
  ASSERT_TRUE(c.server.allow());
  EXPECT_EQ(c.server.allow().error(), error::invalid_state);
  c.expect(wire::msg_channel_success);
  c.send(connection::request("shell"));
  c.take_events();
  c.expect(wire::msg_channel_failure); // one program
  c.send(connection::request("signal", false).text("INT"));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::signal);
    EXPECT_EQ(e->text, "INT");
  }
  c.send(connection::request("window-change", false).number(100).number(30).number(0).number(0));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::resized);
    EXPECT_EQ(e->columns, 100U);
  }
  EXPECT_TRUE(c.receive().empty());
}
TEST(Ssh, OutputWaitsForTheClient) {
  connection c;
  c.shell(12, 8);
  const string_view text = "0123456789abcdefghij";
  auto n = c.server.write(text.as_bytes());
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 8U); // the largest message
  n = c.server.write(text.as_bytes().subspan(8));
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 4U); // the window
  n = c.server.write(text.as_bytes().subspan(12));
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 0U);
  c.take_events();
  c.send(message(wire::msg_window).number(0).number(50));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    EXPECT_EQ(e->kind, ssh_event_kind::writable);
  }
  c.take_events(); // once
  n = c.server.write(text.as_bytes().subspan(12));
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 8U);
  c.take_events();
  c.send(message(wire::msg_window).number(0).number(0xFFFFFFFFU)); // more than fits
  c.expect(wire::msg_data);
  c.expect(wire::msg_data);
  c.expect(wire::msg_data);
  c.expect_end(error::bad_message);
}
TEST(Ssh, InputGivesTheWindowBack) {
  reloco::ssh_settings settings;
  settings.window = 10;
  connection c(settings);
  c.shell();
  c.send(message(wire::msg_data).number(0).text("123456"));
  {
    const auto e = c.next();
    ASSERT_TRUE(e);
    ASSERT_EQ(e->kind, ssh_event_kind::data);
  }
  c.take_events();
  c.expect(wire::msg_window);
  EXPECT_EQ(c.last, message(wire::msg_window).number(7).number(6).bytes);
  c.send(message(wire::msg_data).number(0).text("12345678901")); // 11
  c.expect_end(error::bad_message);
}
TEST(Ssh, NewKeysInBetween) {
  connection c;
  c.shell();
  const auto first = *c.session;
  const message mine = c.hello();
  c.send(mine);
  c.take_events();
  const auto held = c.server.write(string_view("x").as_bytes());
  ASSERT_TRUE(held);
  EXPECT_EQ(*held, 0U); // not while keys are made
  EXPECT_EQ(c.server.finish(0).error(), error::try_again);
  c.expect(wire::msg_kexinit);
  const blob theirs = c.last;
  reloco::array<std::byte, 32> random{};
  c.send(message(wire::msg_kex_init).text(random.as_span())); // no key at all
  c.expect_end(error::security_violation);

  connection d;
  d.shell();
  const message again = d.hello();
  d.send(again);
  d.take_events();
  d.expect(wire::msg_kexinit);
  const blob hello = d.last;
  d.finish_exchange(again, hello);
  EXPECT_EQ(first, *d.session); // it keeps its name
  ASSERT_TRUE(d.server.write(string_view("on").as_bytes()));
  d.expect(wire::msg_data);
}
TEST(Ssh, KeysThatLogIn) {
  if constexpr (reloco::detail::pk_engine<pk_kind::ecdsa_p256>::signs) {
    connection c;
    ASSERT_TRUE(c.server.start());
    c.service();
    reloco::array<std::byte, 32> secret{};
    secret.fill(std::byte{5});
    reloco::ecdsa_p256_signer me(secret.as_span());
    const auto point = me.public_key();
    ASSERT_TRUE(point);
    message key(0);
    key.bytes.clear();
    key.text("ecdsa-sha2-nistp256").text("nistp256").text(point->as_span());
    const auto begin = [&key](bool is_signed) {
      message m(wire::msg_login);
      m.text("root").text("ssh-connection").text("publickey").byte(is_signed ? 1 : 0);
      m.text("ecdsa-sha2-nistp256").text(key.bytes);
      return m;
    };
    const reloco::sha256_digest id = *c.session;
    auto end = [&me, &id](message m, bool good) {
      message all(0);
      all.bytes.clear();
      all.text(id.as_span()).raw(m.bytes);
      const auto made = me.sign(all.bytes);
      EXPECT_TRUE(made);
      blob numbers = numbers_of(made->as_span().first(32), made->as_span().subspan(32));
      numbers.at(20) ^= good ? std::byte{0} : std::byte{1};
      message signature(0);
      signature.bytes.clear();
      signature.text("ecdsa-sha2-nistp256").text(numbers);
      m.text(signature.bytes);
      return m;
    };
    c.send(begin(false)); // would it do?
    {
      const auto e = c.next();
      ASSERT_TRUE(e);
      ASSERT_EQ(e->kind, ssh_event_kind::login);
      EXPECT_TRUE(e->key.equals(key.bytes));
    }
    ASSERT_TRUE(c.server.allow());
    EXPECT_FALSE(c.server.logged_in());
    c.expect(wire::msg_login_key_ok);
    c.send(end(begin(true), false)); // a wrong signature is not asked about
    c.take_events();
    c.expect(wire::msg_login_failure);
    c.send(end(begin(true), true));
    {
      const auto e = c.next();
      ASSERT_TRUE(e);
      ASSERT_EQ(e->kind, ssh_event_kind::login);
      EXPECT_EQ(e->user, "root");
      EXPECT_TRUE(e->key.equals(key.bytes));
    }
    c.take_events(); // not allowed
    c.expect(wire::msg_login_failure);
    c.send(end(begin(true), true));
    ASSERT_TRUE(c.next());
    ASSERT_TRUE(c.server.allow());
    EXPECT_TRUE(c.server.logged_in());
    c.expect(wire::msg_login_success);
  }
}
TEST(Ssh, TooManyLogins) {
  reloco::ssh_settings settings;
  settings.max_attempts = 3;
  connection c(settings);
  ASSERT_TRUE(c.server.start());
  c.service();
  c.send(message(wire::msg_login).text("admin").text("ssh-connection").text("none"));
  c.take_events();
  c.expect(wire::msg_login_failure);
  EXPECT_EQ(c.last, message(wire::msg_login_failure).text("publickey,password").byte(0).bytes);
  c.send(connection::password("wrong"));
  ASSERT_TRUE(c.next());
  c.take_events(); // refused, as nobody allowed it
  c.expect(wire::msg_login_failure);
  c.send(connection::password("wrong"));
  ASSERT_TRUE(c.next());
  c.expect_end(error::security_violation);
}
TEST(Ssh, NothingBeforeTheLogin) {
  connection c;
  ASSERT_TRUE(c.server.start());
  c.service();
  c.send(message(wire::msg_channel_open).text("session").number(7).number(1000).number(100));
  c.expect_end(error::security_violation);
}
TEST(Ssh, NothingInCommon) {
  connection c;
  c.begin();
  c.send(c.hello("curve25519-sha256", "aes128-cbc"));
  c.expect_end(error::unsupported_operation);
  connection d;
  d.begin();
  d.send(d.hello("diffie-hellman-group14-sha256"));
  d.expect_end(error::unsupported_operation);
}
TEST(Ssh, WrongGuessIsSkipped) {
  connection c;
  c.begin();
  const message mine = c.hello("other,curve25519-sha256", wire::cipher_name, 1);
  const blob theirs = c.last;
  c.send(mine);
  c.send(message(wire::msg_kex_init).text("a guess"));
  c.finish_exchange(mine, theirs);
}
TEST(Ssh, NothingSlipsInBeforeTheKeys) { // Terrapin
  connection c;
  c.begin();
  c.send(message(wire::msg_ignore).text("x"));
  c.take_events(); // who is strict is not known yet
  c.send(c.hello());
  c.expect_end(error::security_violation);
}
TEST(Ssh, WhatIsNoSsh) {
  {
    connection c;
    ASSERT_TRUE(c.server.start());
    c.send_raw(string_view("GET / HTTP/1.1\r\n").as_bytes());
    const auto e = c.next();
    ASSERT_FALSE(e);
    EXPECT_EQ(e.error(), error::bad_message);
  }
  for (const std::uint32_t length : {0U, 5U, 13U, 1U << 20U, 0xFFFFFFFFU}) {
    connection c;
    c.begin();
    c.send_raw(message(0).number(length).number(0).number(0).number(0).bytes);
    const auto e = c.next();
    ASSERT_FALSE(e) << length;
  }
  connection c;
  c.shell();
  blob junk(48, std::byte{0});
  junk.at(3) = std::byte{16};
  c.send_raw(junk); // no valid tag
  c.expect_end(error::security_violation);
}
TEST(Ssh, OtherChannelsAreRefused) {
  connection c;
  c.shell();
  c.send(message(wire::msg_channel_open).text("direct-tcpip").number(8).number(1).number(1).text("x"));
  c.take_events();
  c.expect(wire::msg_channel_refuse);
  c.send(message(wire::msg_channel_open).text("session").number(8).number(1).number(1));
  c.take_events();
  c.expect(wire::msg_channel_refuse);
  c.send(message(wire::msg_global_request).text("keepalive@openssh.com").byte(1));
  c.take_events();
  c.expect(wire::msg_request_failure);
  c.send(message(200));
  c.expect_end(error::bad_message);
}
TEST(Ssh, HasToBeSentFirst) {
  connection c({}, reloco::ssh_server<host_key>::min_room);
  c.shell(100000, 100000);
  blob much(10000, std::byte{'x'});
  const auto n = c.server.write(much);
  ASSERT_TRUE(n);
  EXPECT_LT(*n, much.size());
  EXPECT_GT(*n, 500U);
  EXPECT_EQ(c.server.next().error(), error::busy);
  c.read_output();
  const auto e = c.server.next();
  ASSERT_TRUE(e);
  EXPECT_EQ(e->kind, ssh_event_kind::writable);
}

} // namespace

#endif
