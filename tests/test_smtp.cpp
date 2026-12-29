// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// mail.hpp, smtp.hpp and io/smtp.hpp. Built as C++17 and as C++20.

#include "test_cell.hpp"

#include <reloco/array.hpp>
#include <reloco/civil_time.hpp>
#include <reloco/error.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/mail.hpp>
#include <reloco/smtp.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
namespace mail = reloco::mail;
namespace smtp = reloco::smtp;

std::string text_of(span<const std::byte> bytes) {
  std::string s;
  for (const std::byte b : bytes) {
    s += std::to_integer<char>(b);
  }
  return s;
}
std::string text_of(string_view s) { return text_of(s.as_bytes()); }
string_view view_of(const std::string &s RELOCO_LIFETIMEBOUND) noexcept { return string_view(span<const char>(s)); }
bool has(const std::string &s, string_view part) noexcept { return view_of(s).find(part) != string_view::npos; }

/** A server that says what it was told to, one reply for each line that comes. */
class script {
public:
  explicit script(const std::vector<string_view> &replies) {
    for (const string_view one : replies) {
      replies_.push_back(text_of(one));
    }
    answer();
  }

  void take(span<const std::byte> bytes) {
    for (const char c : text_of(bytes)) {
      line_ += c;
      if (line_.size() < 2 || line_.compare(line_.size() - 2, 2, "\r\n") != 0) {
        continue;
      }
      heard += line_;
      if (in_data_ && line_ != ".\r\n") {
        line_.clear();
        continue;
      }
      in_data_ = line_ == "DATA\r\n";
      line_.clear();
      answer();
    }
  }
  /** At most @p out bytes of what there is to say; 0 at the end. */
  std::size_t give(span<std::byte> out) {
    const std::size_t n = std::min(out.size(), said_.size());
    out.first(n).copy_from(view_of(said_).substr(0, n).as_bytes());
    said_.erase(0, n);
    return n;
  }
  std::string heard;

private:
  void answer() {
    if (at_ < replies_.size()) {
      said_ += replies_.at(at_++);
    }
  }
  std::vector<std::string> replies_;
  std::size_t at_{0};
  std::string said_;
  std::string line_;
  bool in_data_{false};
};

/** Does what the client says, in pieces of at most @p most bytes. */
result<void> run(result<void> told, smtp::client &c, script &s, std::size_t most = 100000) {
  if (!told) {
    return told;
  }
  for (int i = 0; i < 100000; ++i) {
    const auto step = c.next();
    if (!step) {
      return reloco::unexpected(step.error());
    }
    if (*step == smtp::step::done) {
      return {};
    }
    if (*step == smtp::step::send) {
      const std::size_t n = std::min(most, c.output().size());
      s.take(c.output().first(n));
      c.sent(n);
    } else {
      const span<std::byte> room = c.receive_room();
      EXPECT_FALSE(room.empty());
      c.received(s.give(room.first(std::min(most, room.size()))));
    }
  }
  return reloco::unexpected(error::timed_out);
}

constexpr string_view greeting("220 mail.example.org ready\r\n");
constexpr string_view abilities("250-mail.example.org greets you\r\n250-SIZE 1000\r\n250-8BITMIME\r\n250-STARTTLS\r\n"
                                "250 AUTH LOGIN PLAIN XOAUTH2\r\n");

using memory = array<std::byte, 1024>;
constexpr array<string_view, 2> two{{string_view("ann@example.org"), string_view("bob@example.org")}};

smtp::envelope to_two() {
  smtp::envelope e;
  e.from = "device@example.org";
  e.receivers = two;
  return e;
}

TEST(Smtp, SendsAMessage) {
  for (const std::size_t most : {std::size_t{1}, std::size_t{7}, std::size_t{100000}}) {
    memory m{};
    script s({greeting, abilities, "235 ok\r\n", "250 ok\r\n", "250 ok\r\n", "251 forwarded\r\n", "354 go on\r\n",
              "250 queued as 17\r\n", "221 bye\r\n"});
    smtp::client c(m, "device.example.org", smtp::privacy::encrypted);
    ASSERT_TRUE(run(c.greet(), c, s, most));
    EXPECT_EQ(c.max_size(), 1000U);
    EXPECT_TRUE(c.can_encrypt());
    EXPECT_TRUE(c.can_log_in());
    ASSERT_TRUE(run(c.login({"ann", "secret", {}}), c, s, most));
    smtp::envelope e = to_two();
    e.size = 30;
    ASSERT_TRUE(run(c.begin(e), c, s, most));
    ASSERT_TRUE(run(c.write(string_view("Subject: x\r\n\r\n.dot\n..\r").as_bytes()), c, s, most));
    ASSERT_TRUE(run(c.write(string_view("\nbare\rend").as_bytes()), c, s, most));
    ASSERT_TRUE(run(c.end(), c, s, most));
    EXPECT_EQ(c.last_reply().code, 250U);
    EXPECT_EQ(text_of(c.last_reply().text), "queued as 17");
    ASSERT_TRUE(run(c.quit(), c, s, most));
    EXPECT_EQ(s.heard, "EHLO device.example.org\r\nAUTH PLAIN AGFubgBzZWNyZXQ=\r\n"
                       "MAIL FROM:<device@example.org> BODY=8BITMIME SIZE=30\r\n"
                       "RCPT TO:<ann@example.org>\r\nRCPT TO:<bob@example.org>\r\nDATA\r\n"
                       "Subject: x\r\n\r\n..dot\r\n...\r\nbare\r\nend\r\n.\r\nQUIT\r\n");
  }
}

TEST(Smtp, OtherLogins) {
  memory m{};
  {
    script s({greeting, "250-x\r\n250 AUTH LOGIN\r\n", "334 VXNlcm5hbWU6\r\n", "334 UGFzc3dvcmQ6\r\n",
              "535 5.7.8 wrong\r\n"});
    smtp::client c(m, "d", smtp::privacy::encrypted);
    ASSERT_TRUE(run(c.greet(), c, s));
    EXPECT_EQ(run(c.login({"ann", "secret", {}}), c, s).error(), error::permission_denied);
    EXPECT_EQ(text_of(c.last_reply().text), "5.7.8 wrong");
    EXPECT_EQ(s.heard, "EHLO d\r\nAUTH LOGIN\r\nYW5u\r\nc2VjcmV0\r\n");
  }
  {
    script s({greeting, abilities, "334 eyJzdGF0dXMiOiI0MDAifQ==\r\n", "535 no\r\n"});
    const std::string long_token(900, 'x');
    smtp::client c(m, "d", smtp::privacy::encrypted);
    ASSERT_TRUE(run(c.greet(), c, s));
    EXPECT_EQ(run(c.login({"a@b", {}, "tok"}), c, s).error(), error::permission_denied);
    EXPECT_EQ(s.heard, "EHLO d\r\nAUTH XOAUTH2 dXNlcj1hQGIBYXV0aD1CZWFyZXIgdG9rAQE=\r\n\r\n");
    EXPECT_EQ(c.login({"a@b", {}, view_of(long_token)}).error(), error::capacity_exceeded);
  }
}

TEST(Smtp, Encryption) {
  memory m{};
  script s({greeting, abilities, "220 go ahead\r\n", "250-x\r\n250 AUTH PLAIN\r\n"});
  smtp::client c(m, "d");
  ASSERT_TRUE(run(c.greet(), c, s));
  EXPECT_EQ(c.login({"ann", "secret", {}}).error(), error::security_violation);
  ASSERT_TRUE(run(c.start_tls(), c, s));
  EXPECT_EQ(c.quit().error(), error::invalid_state);
  ASSERT_TRUE(run(c.encrypted(), c, s));
  EXPECT_FALSE(c.can_encrypt());
  EXPECT_EQ(c.max_size(), 0U); // forgotten
  EXPECT_EQ(s.heard, "EHLO d\r\nSTARTTLS\r\nEHLO d\r\n");

  script without({greeting, "250 x\r\n"});
  memory m2{};
  smtp::client c2(m2, "d");
  ASSERT_TRUE(run(c2.greet(), c2, without));
  EXPECT_EQ(c2.start_tls().error(), error::unsupported_operation);

  // Somebody put a command's reply in front of the encrypted ones.
  script injected({greeting, abilities, "220 go ahead\r\n250 AUTH PLAIN\r\n"});
  memory m3{};
  smtp::client c3(m3, "d");
  ASSERT_TRUE(run(c3.greet(), c3, injected));
  EXPECT_EQ(run(c3.start_tls(), c3, injected).error(), error::protocol_error);
  EXPECT_EQ(c3.next().error(), error::protocol_error);
}

TEST(Smtp, Refusals) {
  memory m{};
  {
    script s({greeting, abilities, "250 ok\r\n", "250 ok\r\n", "550-no such\r\n550 user\r\n", "250 reset\r\n",
              "250 ok\r\n", "250 ok\r\n", "450 later\r\n", "354 go\r\n", "452 full\r\n"});
    const test_cell<array<std::uint16_t, 2>> codes{};
    smtp::client c(m, "d");
    ASSERT_TRUE(run(c.greet(), c, s));
    EXPECT_EQ(run(c.begin(to_two()), c, s).error(), error::permission_denied);
    EXPECT_EQ(c.refused(), reloco::optional<std::size_t>(1));
    EXPECT_EQ(c.last_reply().code, 550U);
    EXPECT_EQ(text_of(c.last_reply().text), "no such\nuser");
    // Now to whoever is accepted.
    smtp::envelope e = to_two();
    e.codes = *codes;
    ASSERT_TRUE(run(c.begin(e), c, s));
    EXPECT_EQ(*codes, (array<std::uint16_t, 2>{{250, 450}}));
    ASSERT_TRUE(run(c.write({}), c, s));
    EXPECT_EQ(run(c.end(), c, s).error(), error::try_again);
    e.size = 1001;
    EXPECT_EQ(c.begin(e).error(), error::message_too_large);
    EXPECT_TRUE(has(s.heard, "RSET\r\nMAIL FROM"));
  }
  {
    script s({greeting, "502 what?\r\n", "250 hello\r\n", "421 going down\r\n"});
    smtp::client c(m, "d");
    ASSERT_TRUE(run(c.greet(), c, s));
    EXPECT_EQ(s.heard, "EHLO d\r\nHELO d\r\n");
    EXPECT_EQ(run(c.begin(to_two()), c, s).error(), error::try_again);
    EXPECT_FALSE(c.next()); // and that was it
  }
  constexpr array<string_view, 5> wrongs{{string_view("hello\r\n"), string_view("999 x\r\n"),
                                          string_view("220-a\r\n250 b\r\n"), string_view("22\r\n"),
                                          string_view("2200 x\r\n")}};
  for (const string_view wrong : wrongs) {
    script s({wrong});
    smtp::client c(m, "d");
    EXPECT_EQ(run(c.greet(), c, s).error(), error::protocol_error) << text_of(wrong);
  }
  const std::string no_end = "220 " + std::string(5000, 'x');
  script endless({view_of(no_end)});
  smtp::client c(m, "d");
  EXPECT_EQ(run(c.greet(), c, endless).error(), error::message_too_large);
  script silent({});
  memory m2{};
  smtp::client c2(m2, "d");
  EXPECT_EQ(run(c2.greet(), c2, silent).error(), error::connection_reset);
}

TEST(Smtp, LongRepliesAndWrongArguments) {
  memory m{};
  std::string many = "250-x\r\n";
  for (int i = 0; i < 200; ++i) {
    many += "250-XTHING" + std::to_string(i) + "\r\n";
  }
  many += "250 starttls\r\n";
  const array<string_view, 6> addresses{{string_view(), string_view("a b@c"), string_view("a>@c"),
                                         string_view("a@b\r\nRSET"), string_view("a\x7f@b"),
                                         string_view("ann@bücher.example")}};
  script s({greeting, view_of(many)});
  smtp::client c(m, "d");
  ASSERT_TRUE(run(c.greet(), c, s, 13));
  EXPECT_TRUE(c.can_encrypt());
  EXPECT_LE(c.last_reply().text.size(), 512U);

  for (std::size_t i = 0; i < addresses.size(); ++i) {
    smtp::envelope e;
    e.receivers = addresses.as_span().subspan(i, 1);
    EXPECT_EQ(c.begin(e).error(), i < 5 ? error::invalid_argument : error::unsupported_operation) << i;
  }
  EXPECT_EQ(c.begin({}).error(), error::invalid_argument);
  EXPECT_EQ(c.end().error(), error::invalid_state);
  EXPECT_EQ(c.greet().error(), error::invalid_state);
  memory m2{};
  smtp::client c2(m2, "two words");
  EXPECT_EQ(c2.greet().error(), error::invalid_argument);
}

TEST(Mail, WritesAMessage) {
  array<std::byte, 2048> m{};
  const auto now = reloco::civil_time::from_unix(784111777);
  ASSERT_TRUE(now);
  mail::writer w(m);
  w.from({"Greenhouse \"3\"", "greenhouse@example.org"}).to({"Zażółć gęślą jaźń", "ann@example.org"});
  w.subject("Too hot").date(*now).message_id("17", "example.org");
  w.text("41 °C = hot \n.\n");
  w.attach("dziennik 1.csv", "text/csv", string_view("a,b\n").as_bytes());
  const auto done = w.finish();
  ASSERT_TRUE(done);
  EXPECT_EQ(text_of(*done),
            "From: \"Greenhouse \\\"3\\\"\" <greenhouse@example.org>\r\n"
            "To: =?utf-8?B?WmHFvMOzxYLEhyBnxJnFm2zEhSBqYcW6xYQ=?= <ann@example.org>\r\n"
            "Subject: Too hot\r\nDate: Sun, 06 Nov 1994 08:49:37 +0000\r\nMessage-ID: <17@example.org>\r\n"
            "MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=\"=_reloco_part\"\r\n\r\n"
            "--=_reloco_part\r\nContent-Type: text/plain; charset=utf-8\r\n"
            "Content-Transfer-Encoding: quoted-printable\r\n\r\n41 =C2=B0C =3D hot=20\r\n.\r\n"
            "\r\n--=_reloco_part\r\nContent-Type: text/csv\r\nContent-Transfer-Encoding: base64\r\n"
            "Content-Disposition: attachment;\r\n filename*=utf-8''dziennik%201.csv\r\n\r\nYSxiCg==\r\n"
            "--=_reloco_part--\r\n");
}

TEST(Mail, InPieces) {
  std::vector<std::byte> file(1000);
  std::size_t value = 0;
  for (std::byte &b : file) {
    b = static_cast<std::byte>(value += 7);
  }
  std::string whole;
  for (const std::size_t size :
       {std::size_t{1000}, std::size_t{1}, std::size_t{20}, std::size_t{57}, std::size_t{58}}) {
    array<std::byte, 4096> m{};
    mail::writer w(m);
    w.from({{}, "a@b"}).to({{}, "c@d"}).text("x", "<b>x</b>").attach("f", "application/octet-stream");
    std::string got;
    span<const std::byte> rest(file);
    while (!rest.empty()) {
      const std::size_t n = std::min(size, rest.size());
      w.add(rest.first(n));
      rest = rest.subspan(n);
      const auto piece = w.take();
      ASSERT_TRUE(piece);
      got += text_of(*piece);
    }
    const auto last = w.finish();
    ASSERT_TRUE(last);
    got += text_of(*last);
    if (whole.empty()) {
      whole = got;
    }
    EXPECT_EQ(got, whole) << size;
  }
  std::size_t line = 0;
  for (const char c : whole) {
    line = c == '\n' ? 0 : line + 1;
    EXPECT_LE(line, 77U);
  }
}

TEST(Mail, Wrong) {
  array<std::byte, 1024> m{};
  const mail::mailbox good{{}, "a@b"};
  auto check = [&m](error expected, auto &&write) {
    mail::writer w(m);
    write(w);
    const auto r = w.finish();
    EXPECT_EQ(r ? error::busy : error(r.error()), expected); // busy: it does not fail
  };
  check(error::busy, [&](mail::writer &w) { w.from(good).to(good).text("x"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.from(good).subject("a\r\nBcc: x@y").text("x"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.header("A: b\r\nB", "x").text("x"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.from({"a\nb", "a@b"}).text("x"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.from({{}, "a@b>\r\n"}).text("x"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.text("x").attach("a\n", "a/b"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.text("x").attach("a", "a/b\r\nX: y"); });
  check(error::invalid_argument, [&](mail::writer &w) { w.text("\xFF"); });
  check(error::invalid_state, [&](mail::writer &w) { w.from(good); });
  check(error::invalid_state, [&](mail::writer &w) { w.text("x").subject("late"); });
  check(error::invalid_state, [&](mail::writer &w) { w.text("x").add(string_view("x").as_bytes()); });
  const std::string large(2000, 'x');
  check(error::capacity_exceeded, [&](mail::writer &w) { w.text(view_of(large)); });
}

} // namespace

#if RELOCO_IO_HAS_DEFAULT_PLATFORM

#include "run_ready.hpp"

#include <reloco/duration.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/reactor.hpp>
#include <reloco/io/smtp.hpp>
#include <reloco/optional.hpp>

namespace {

namespace io = reloco::io;
using reloco::duration;
using reactor = io::reactor;
using stream_type = io::memory_stream<reactor>;

/** Runs a script at the other end of a stream. */
class RELOCO_POINTER peer {
public:
  peer(const reactor &r RELOCO_LIFETIMEBOUND, const stream_type &s RELOCO_LIFETIMEBOUND,
       script &what RELOCO_LIFETIMEBOUND)
      : r_(r), stream_(s), script_(what) {}

  /** Until nothing happens any more. */
  void run() {
    for (;;) {
      ASSERT_TRUE(run_ready(r_, duration::from_millis(0)));
      array<std::byte, 300> room{};
      reloco::optional<result<std::size_t>> n;
      {
        stream_type::read_operation op(r_);
        stream_.start_read(op, room, [&n](result<std::size_t> got) noexcept { n = got; }, reloco::nullopt);
        ASSERT_TRUE(run_ready(r_, duration::from_millis(0)));
      }
      const bool quiet = !n.has_value() || !*n;
      if (!quiet) {
        script_.take(room.as_span().first(**n));
      }
      const std::size_t said = script_.give(room);
      if (said != 0) {
        io::stream_write_operation<stream_type> op(r_);
        io::async_write(op, stream_, span<const std::byte>(room).first(said), [](result<std::size_t>) noexcept {});
        ASSERT_TRUE(run_ready(r_, duration::from_millis(0)));
      } else if (quiet) {
        return;
      }
    }
  }

private:
  const reactor &r_;
  const stream_type &stream_;
  script &script_;
};

using outcome = reloco::optional<result<void>>;

TEST(IoSmtp, SendsMail) {
  const test_cell<outcome> done{};
  const auto on = [&done](result<void> x) noexcept { *done = x; };
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(1000));
  const auto ours = pair.first();
  const auto theirs = pair.second();
  script s({greeting, abilities, "250 ok\r\n", "250 ok\r\n", "250 ok\r\n", "354 go on\r\n", "250 queued\r\n",
            "550 not you\r\n", "221 bye\r\n"});
  peer server(r, theirs, s);
  memory m{};
  smtp::client c(m, "d");
  io::smtp_connection<stream_type> mail(r, ours, c);

  mail.start_greet(on);
  EXPECT_FALSE(done->has_value());
  server.run();
  ASSERT_TRUE(done->has_value() && (*done)->has_value());
  *done = reloco::nullopt;
  mail.start_login({"a", "b", {}}, on);
  server.run();
  ASSERT_TRUE(done->has_value());
  EXPECT_EQ((*done)->error(), error::security_violation);
  *done = reloco::nullopt;
  mail.start_send(to_two(), string_view("Hello\n").as_bytes(), on);
  server.run();
  ASSERT_TRUE(done->has_value() && (*done)->has_value());
  *done = reloco::nullopt;
  mail.start_send(to_two(), string_view("Hello\n").as_bytes(), on);
  server.run();
  ASSERT_TRUE(done->has_value());
  EXPECT_EQ((*done)->error(), error::permission_denied);
  *done = reloco::nullopt;
  mail.start_quit(on);
  server.run();
  ASSERT_TRUE(done->has_value() && (*done)->has_value());
  EXPECT_TRUE(has(s.heard, "SIZE=6\r\n"));
  EXPECT_TRUE(has(s.heard, "DATA\r\nHello\r\n.\r\nMAIL"));
}

TEST(IoSmtp, LateAndCancelled) {
  const test_cell<outcome> done{};
  const auto on = [&done](result<void> x) noexcept { *done = x; };
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(1000));
  const auto ours = pair.first();
  {
    memory m{};
    smtp::client c(m, "d");
    io::smtp_options soon;
    soon.patience = duration::from_millis(1);
    io::smtp_connection<stream_type> mail(r, ours, c, soon);
    mail.start_greet(on);
    ASSERT_TRUE(run_ready(r, duration::from_millis(50)));
    ASSERT_TRUE(done->has_value());
    EXPECT_EQ((*done)->error(), error::timed_out);
  }
  *done = reloco::nullopt;
  const reactor::cancel_signal stop(r);
  memory m{};
  smtp::client c(m, "d");
  io::smtp_connection<stream_type> mail(r, ours, c, {}, stop);
  mail.start_greet(on);
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  EXPECT_FALSE(done->has_value());
  EXPECT_TRUE(stop.emit());
  ASSERT_TRUE(run_ready(r, duration::from_millis(0)));
  ASSERT_TRUE(done->has_value());
  EXPECT_EQ((*done)->error(), error::operation_canceled);
}

#if RELOCO_HAS_COROUTINES
reloco::task<result<void>> talk(io::smtp_connection<stream_type> &mail) {
  const smtp::envelope e = to_two();
  if (const auto x = co_await mail.greet(); !x) {
    co_return x;
  }
  if (const auto x = co_await mail.begin(e); !x) {
    co_return x;
  }
  if (const auto x = co_await mail.write(string_view("Hello").as_bytes()); !x) {
    co_return x;
  }
  if (const auto x = co_await mail.end(); !x) {
    co_return x;
  }
  co_return co_await mail.quit();
}
TEST(IoSmtp, Coroutines) {
  reactor r;
  ASSERT_TRUE(r.open());
  io::memory_stream_pair<reactor> pair(r);
  ASSERT_TRUE(pair.open(1000));
  const auto ours = pair.first();
  const auto theirs = pair.second();
  script s({greeting, abilities, "250 ok\r\n", "250 ok\r\n", "250 ok\r\n", "354 go on\r\n", "250 queued\r\n",
            "221 bye\r\n"});
  peer server(r, theirs, s);
  memory m{};
  smtp::client c(m, "d");
  io::smtp_connection<stream_type> mail(r, ours, c);
  const auto running = io::spawn(r, talk(mail));
  ASSERT_TRUE(running);
  server.run();
  EXPECT_TRUE(has(s.heard, "DATA\r\nHello\r\n.\r\nQUIT\r\n"));
}
#endif

} // namespace
#endif
