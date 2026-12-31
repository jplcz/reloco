// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ssh_client.hpp, with the server of ssh.hpp at the other end. It needs a crypto library, as that does.

#if !defined(RELOCO_CRYPTO_CNG) && !defined(RELOCO_CRYPTO_COMMONCRYPTO)

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/optional.hpp>
#include <reloco/signature.hpp>
#include <reloco/span.hpp>
#include <reloco/ssh.hpp>
#include <reloco/ssh_client.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace wire = reloco::detail::ssh;
using reloco::error;
using reloco::span;
using reloco::ssh_client_settings;
using reloco::ssh_event;
using reloco::ssh_event_kind;
using reloco::string_view;
using reloco::detail::pk_kind;
using bytes = std::vector<std::byte>;

// Mbed TLS has no Ed25519.
constexpr pk_kind host_kind =
    reloco::detail::pk_engine<pk_kind::ed25519>::signs ? pk_kind::ed25519 : pk_kind::ecdsa_p256;
using host_key = reloco::detail::signer<host_kind>;

reloco::result<void> count_up(span<std::byte> out) noexcept { // random enough for a test
  unsigned n = 17;
  for (std::byte &b : out) {
    b = static_cast<std::byte>(n & 0xFFU);
    n += 29;
  }
  return {};
}
reloco::array<std::byte, 32> secret_of(unsigned v) {
  reloco::array<std::byte, 32> s{};
  s.fill(static_cast<std::byte>(v));
  return s;
}
void append(bytes &to, span<const std::byte> what) {
  for (const std::byte b : what) {
    to.push_back(b);
  }
}
std::string text_of(span<const std::byte> b) {
  std::string s;
  for (const std::byte v : b) {
    s.push_back(std::to_integer<char>(v));
  }
  return s;
}

/** @brief An event that may be kept. */
struct happened {
  explicit happened(const ssh_event &e)
      : kind(e.kind), text(text_of(e.text.as_bytes())), columns(e.columns), rows(e.rows), status(e.status) {
    append(key, e.key);
    append(password, e.password);
    append(data, e.data);
  }
  ssh_event_kind kind;
  std::string text;
  bytes key{};
  bytes password{};
  bytes data{};
  std::uint32_t columns;
  std::uint32_t rows;
  std::uint32_t status;
};

/** @brief A client and a server, whose events go to the class derived from this. */
template <bool PostQuantum> class both {
public:
  explicit both(const ssh_client_settings &settings = {}, std::size_t room = 4096)
      : server_in_(room), server_out_(room), client_in_(room), client_out_(room), secret_(secret_of(0x42)),
        key_(secret_.as_span()), server(key_, reloco::ssh_random(count_up), server_in_, server_out_),
        client(reloco::ssh_random(count_up), client_in_, client_out_, settings) {}
  both(const both &) = delete;
  both &operator=(const both &) = delete;
  virtual ~both() = default;

  virtual void on_server(const happened &e) = 0;
  virtual void on_client(const happened &e) = 0;
  /** @brief May change what the server sends. */
  virtual bytes on_the_way(bytes b) { return b; }

  /** @brief Until nothing happens any more. */
  void run() {
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(client.start());
    go_on();
  }
  void go_on() {
    for (int quiet = 0; quiet < 3; ++quiet) {
      quiet = carry() ? 0 : quiet;
      if (const auto e = next_of(server, server_end)) {
        on_server(*e);
        quiet = 0;
      }
      if (const auto e = next_of(client, client_end)) {
        on_client(*e);
        quiet = 0;
      }
    }
  }

  reloco::optional<error> server_end{};
  reloco::optional<error> client_end{};

private:
  template <typename Side> static reloco::optional<happened> next_of(Side &side, reloco::optional<error> &end) {
    if (end) {
      return reloco::nullopt;
    }
    const auto e = side.next();
    if (!e) {
      end = e.error() == error::busy ? end : e.error();
    } else if (e->kind == ssh_event_kind::disconnected) {
      end = error::connection_reset;
    } else if (e->kind != ssh_event_kind::none) {
      return happened(*e);
    }
    return reloco::nullopt;
  }
  bool carry() {
    const std::size_t up = std::min(client.output().size(), server.receive_room().size());
    server.receive_room().first(up).copy_from(client.output().first(up));
    server.received(up);
    client.sent(up);
    append(way_, server.output());
    server.sent(server.output().size());
    const bytes sent = std::exchange(way_, bytes());
    way_ = on_the_way(sent);
    const std::size_t down = std::min<std::size_t>(way_.size(), client.receive_room().size());
    client.receive_room().first(down).copy_from(span<const std::byte>(way_).first(down));
    client.received(down);
    bytes rest;
    append(rest, span<const std::byte>(way_).subspan(down));
    way_ = rest;
    return up + down != 0;
  }

  bytes server_in_;
  bytes server_out_;
  bytes client_in_;
  bytes client_out_;
  bytes way_{};
  reloco::array<std::byte, 32> secret_;
  host_key key_;

public:
  reloco::ssh_server<host_key, PostQuantum> server;
  reloco::basic_ssh_client<PostQuantum> client;
};

/** @brief Runs a command that says all of its input again. */
template <bool PostQuantum> class echo : public both<PostQuantum> {
public:
  using both<PostQuantum>::both;
  using both<PostQuantum>::server;
  using both<PostQuantum>::client;

  void on_server(const happened &e) override {
    switch (e.kind) {
    case ssh_event_kind::login:
      ++asked;
      if (!e.key.empty() ? asked >= key_from : text_of(e.password) == "right") {
        EXPECT_TRUE(server.allow());
      }
      break;
    case ssh_event_kind::terminal:
      terminal = e.text + std::to_string(e.columns) + "x" + std::to_string(e.rows);
      break;
    case ssh_event_kind::command:
      command = e.text;
      if (command != "no") {
        EXPECT_TRUE(server.allow());
        EXPECT_TRUE(server.write_error(string_view("hm").as_bytes()));
      }
      break;
    case ssh_event_kind::data:
      append(back_, e.data);
      write_back();
      break;
    case ssh_event_kind::end_of_input:
      ended_ = true;
      write_back();
      break;
    case ssh_event_kind::writable:
      write_back();
      break;
    default:
      break;
    }
  }
  void on_client(const happened &e) override {
    switch (e.kind) {
    case ssh_event_kind::host:
      host = text_of(e.key);
      EXPECT_EQ(e.text, text_of(wire::names_of(host_kind).key.as_bytes()));
      if (knows_host) {
        EXPECT_TRUE(client.allow());
      }
      break;
    case ssh_event_kind::login:
      ways.push_back(e.text);
      log_in(ways.size());
      break;
    case ssh_event_kind::ready:
      EXPECT_TRUE(client.logged_in());
      EXPECT_EQ(client.write(string_view("x").as_bytes()).error(), error::invalid_state);
      EXPECT_TRUE(client.terminal("xterm", 80, 25));
      EXPECT_TRUE(client.run(first_command));
      EXPECT_EQ(client.run("another").error(), error::invalid_state);
      break;
    case ssh_event_kind::refused:
      ++refused;
      EXPECT_TRUE(client.run("yes"));
      break;
    case ssh_event_kind::started:
    case ssh_event_kind::writable:
      type();
      break;
    case ssh_event_kind::data:
      append(got, e.data);
      break;
    case ssh_event_kind::error_output:
      errors += text_of(e.data);
      break;
    case ssh_event_kind::exited:
      status = e.status;
      break;
    case ssh_event_kind::closed:
      client.disconnect();
      break;
    default:
      break;
    }
  }
  virtual void log_in(std::size_t) { EXPECT_TRUE(client.log_in("me", "right")); }

  void type() {
    while (!input.empty()) {
      const auto n = client.write(input);
      ASSERT_TRUE(n);
      if (*n == 0) {
        return;
      }
      input = input.subspan(*n);
    }
    if (!done_ && client.end_input()) {
      done_ = true;
    }
  }

  span<const std::byte> input{};
  string_view first_command = "yes";
  bool knows_host{true};
  int key_from{1};
  int asked{0};
  int refused{0};
  std::vector<std::string> ways{};
  std::string host{};
  std::string terminal{};
  std::string command{};
  std::string errors{};
  bytes got{};
  reloco::optional<std::uint32_t> status{};

private:
  void write_back() {
    while (!back_.empty()) {
      const auto n = server.write(back_);
      ASSERT_TRUE(n);
      if (*n == 0) {
        return;
      }
      bytes rest;
      append(rest, span<const std::byte>(back_).subspan(*n));
      back_ = rest;
    }
    if (ended_ && server.finish(7)) {
      ended_ = false;
    }
  }
  bytes back_{};
  bool ended_{false};
  bool done_{false};
};

template <typename T> class SshClient : public ::testing::Test {};
using exchanges = ::testing::Types<std::bool_constant<false>, std::bool_constant<reloco::can_use_ml_kem>>;
TYPED_TEST_SUITE(SshClient, exchanges, );

TYPED_TEST(SshClient, CommandFromStartToEnd) {
  bytes much;
  for (unsigned i = 0; i < 300000; ++i) {
    much.push_back(static_cast<std::byte>((i * 7U) >> 3U & 0xFFU));
  }
  echo<TypeParam::value> c;
  c.input = much;
  c.run();
  EXPECT_EQ(c.got, much);
  EXPECT_EQ(c.errors, "hm");
  EXPECT_EQ(c.status, 7U);
  EXPECT_EQ(c.command, "yes");
  EXPECT_EQ(c.terminal, "xterm80x25");
  EXPECT_EQ(c.ways, std::vector<std::string>{""});
  EXPECT_EQ(c.client_end, error::connection_reset); // by itself
  EXPECT_EQ(c.server_end, error::connection_reset);
}
TYPED_TEST(SshClient, AnotherCommandAfterOneThatIsRefused) {
  echo<TypeParam::value> c;
  c.first_command = "no";
  c.run();
  EXPECT_EQ(c.refused, 1);
  EXPECT_EQ(c.command, "yes");
  EXPECT_EQ(c.status, 7U);
}

template <pk_kind Kind> class with_key : public echo<false> {
public:
  void log_in(std::size_t n) override {
    if (n == 1) {
      EXPECT_TRUE(client.log_in("me", "wrong"));
    } else {
      EXPECT_TRUE(client.log_in("me", key_));
    }
  }

private:
  reloco::array<std::byte, 32> secret_ = secret_of(0x17);
  reloco::detail::signer<Kind> key_{secret_.as_span()};
};
template <pk_kind Kind> void check_key() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs && wire::can_verify<Kind>()) {
    with_key<Kind> c;
    c.key_from = 3; // the server refuses it the first time
    c.run();
    ASSERT_EQ(c.ways.size(), 3U);
    EXPECT_EQ(c.ways.at(1), "publickey,password");
    EXPECT_EQ(c.status, 7U);
  }
}
TEST(SshClientLogin, WithKeysAndMoreThanOnce) {
  check_key<pk_kind::ed25519>();
  check_key<pk_kind::ecdsa_p256>();
}

class silent : public echo<false> {
public:
  void log_in(std::size_t) override {}
};
TEST(SshClientLogin, WithoutAnAnswer) {
  silent c;
  c.run();
  EXPECT_EQ(c.client_end, error::permission_denied);
  EXPECT_EQ(c.server_end, error::connection_reset); // it was told
}
TEST(SshClientHost, IsNotTheOneMeant) {
  echo<false> c;
  c.knows_host = false;
  c.run();
  EXPECT_FALSE(c.host.empty());
  EXPECT_EQ(c.client_end, error::permission_denied);
  EXPECT_EQ(c.asked, 0);
}
TEST(SshClientHost, HasAnotherKindOfKey) {
  ssh_client_settings settings;
  settings.host_key = host_kind == pk_kind::ed25519 ? "ecdsa-sha2-nistp256" : "ssh-ed25519";
  echo<false> c(settings);
  c.run();
  EXPECT_EQ(c.client_end, error::unsupported_operation);
}

/** @brief Changes one message that the server sends without encryption. */
class changed : public echo<false> {
public:
  explicit changed(bool slips_in) : slips_in_(slips_in) {}
  bytes on_the_way(bytes b) override {
    if (done_ || b.size() < 40) {
      return b;
    }
    if (slips_in_) { // SSH_MSG_IGNORE between the server's version and its first message
      bytes all;
      bool said = false;
      for (const std::byte v : b) {
        all.push_back(v);
        if (!said && v == std::byte{'\n'}) {
          said = true;
          for (const unsigned x : {0U, 0U, 0U, 12U, 6U, 2U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U}) {
            all.push_back(static_cast<std::byte>(x));
          }
        }
      }
      done_ = true;
      return all;
    }
    if (b.at(5) == static_cast<std::byte>(wire::msg_kex_reply)) {
      b.at(10 + 4 + 15) ^= std::byte{1}; // of the key
      done_ = true;
    }
    return b;
  }

private:
  bool slips_in_;
  bool done_{false};
};
TEST(SshClientHost, CannotProveWhoItIs) {
  changed c(false);
  c.run();
  EXPECT_TRUE(c.client_end == error::security_violation || c.client_end == error::bad_message);
  EXPECT_TRUE(c.host.empty());
}
TEST(SshClientHost, NothingSlipsInBeforeTheKeys) { // Terrapin
  changed c(true);
  c.run();
  EXPECT_EQ(c.client_end, error::security_violation);
  EXPECT_TRUE(c.host.empty());
}

/** @brief What becomes of a client that hears only this. */
reloco::optional<error> after(string_view said) {
  bytes in(4096);
  bytes out(4096);
  reloco::ssh_client client(reloco::ssh_random(count_up), in, out);
  EXPECT_TRUE(client.start());
  client.sent(client.output().size());
  client.receive_room().first(said.size()).copy_from(said.as_bytes());
  client.received(said.size());
  reloco::optional<error> why;
  if (const auto e = client.next(); !e) {
    why = e.error();
  }
  return why;
}
TEST(SshClientHost, SaysSomethingFirst) {
  EXPECT_EQ(after("Welcome\r\n\nSSH-2.0-x y\r\n"), reloco::nullopt);
  EXPECT_EQ(after("SSH-1.99-x\n"), reloco::nullopt);
  EXPECT_EQ(after("SSH-1.5-x\n"), error::unsupported_operation);
  const std::string lines(60, '\n');
  EXPECT_EQ(after(string_view(lines.data(), lines.size())), error::bad_message);
  EXPECT_EQ(after("SSH-2.0-x\r\nHTTP/1.1 400 Bad"), error::message_too_large);
}

} // namespace

#endif
