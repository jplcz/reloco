// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// mail.hpp and smtp.hpp.
//
// Input: [what] [size of the pieces] then what the server says, a message, or the texts of one.
// Checked: whatever a server says, each command is one line, and the end is an error that stays; a message arrives as
// it was, with the line ends that mail has, however it was cut; no text gets a line of its own into a message.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/mail.hpp>
#include <reloco/smtp.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

namespace smtp = reloco::smtp;
using reloco::span;
using reloco::string_view;

string_view text(span<const std::byte> s) { return string_view::from_bytes(s); }
void append(std::string &to, span<const std::byte> s) {
  for (const std::byte b : s) {
    to += std::to_integer<char>(b);
  }
}
void check_line(const std::string &line) {
  RELOCO_FUZZ_CHECK(line.size() >= 2 && line.find("\r\n") == line.size() - 2);
  RELOCO_FUZZ_CHECK(line.find('\n') == line.size() - 1 && line.find('\0') == std::string::npos);
}

/** Does what the client says until it is done; false if something failed. */
bool run(smtp::client &c, reloco::result<void> told, span<const std::byte> &server, std::size_t piece, bool lines,
         std::string &said) {
  std::string line;
  while (told) {
    const auto step = c.next();
    if (!step) {
      RELOCO_FUZZ_CHECK(step.error() != reloco::error::invalid_state);
      return false;
    }
    if (*step == smtp::step::send) {
      const auto out = c.output();
      RELOCO_FUZZ_CHECK(!out.empty());
      const std::size_t n = std::min(piece, out.size());
      append(line, out.first(n));
      append(said, out.first(n));
      c.sent(n);
      continue;
    }
    if (lines && !line.empty()) {
      check_line(line);
      line.clear();
    }
    if (*step == smtp::step::done) {
      return true;
    }
    const auto room = c.receive_room();
    RELOCO_FUZZ_CHECK(!room.empty());
    const std::size_t n = std::min({piece, room.size(), server.size()});
    room.first(n).copy_from(server.first(n));
    server = server.subspan(n);
    c.received(n);
  }
  return false;
}

void any_server(span<const std::byte> server, std::size_t piece) {
  reloco::array<std::byte, 1024> memory{};
  std::string said;
  smtp::client c(memory, "device", smtp::privacy::encrypted);
  const reloco::array<string_view, 2> to{{string_view("a@b"), string_view("c@d")}};
  reloco::array<std::uint16_t, 2> codes{};
  smtp::envelope e;
  e.from = "me@x";
  e.receivers = to;
  bool open = run(c, c.greet(), server, piece, true, said);
  for (int i = 0; open && i < 50; ++i) {
    (void)run(c, c.login({"user", "password", (i & 1) != 0 ? "token" : ""}), server, piece, true, said);
    e.codes = (i & 2) != 0 ? codes.as_span() : span<std::uint16_t>();
    if (run(c, c.begin(e), server, piece, true, said) &&
        run(c, c.write(string_view("x\n.").as_bytes()), server, piece, false, said)) {
      (void)run(c, c.end(), server, piece, false, said); // this may end the last line of the message, too
    }
    RELOCO_FUZZ_CHECK(c.last_reply().text.size() <= memory.size());
    open = !server.empty();
  }
}

void any_message(span<const std::byte> message, std::size_t piece) {
  std::string expected;
  for (std::size_t i = 0; i < message.size(); ++i) {
    const char c = std::to_integer<char>(message[i]);
    if (c == '\r' || c == '\n') {
      expected += "\r\n";
      i += c == '\r' && i + 1 < message.size() && message[i + 1] == std::byte{'\n'} ? 1U : 0U;
    } else {
      expected += c;
    }
  }
  if (!expected.empty() && expected.back() != '\n') {
    expected += "\r\n";
  }
  reloco::array<std::byte, 1024> memory{};
  smtp::client c(memory, "d");
  const reloco::array<string_view, 1> to{{string_view("a@b")}};
  smtp::envelope e;
  e.receivers = to;
  std::string said;
  auto server = string_view("220 a\r\n").as_bytes();
  // One reply at a time, as nothing may come before it is asked for.
  auto hello = string_view("250 a\r\n").as_bytes();
  RELOCO_FUZZ_CHECK(c.greet());
  int replies = 0;
  const auto drive = [&](reloco::result<void> told) {
    RELOCO_FUZZ_CHECK(told);
    for (;;) {
      const auto step = c.next();
      RELOCO_FUZZ_CHECK(step);
      if (*step == smtp::step::done) {
        return;
      }
      if (*step == smtp::step::send) {
        const std::size_t n = std::min(piece, c.output().size());
        append(said, c.output().first(n));
        c.sent(n);
        continue;
      }
      const auto reply = replies == 0 ? server : replies == 4 ? string_view("354 a\r\n").as_bytes() : hello;
      ++replies;
      c.receive_room().first(reply.size()).copy_from(reply);
      c.received(reply.size());
    }
  };
  drive({});
  drive(c.begin(e));
  said.clear();
  for (auto rest = message; !rest.empty();) {
    const std::size_t n = std::min(piece * 3, rest.size());
    drive(c.write(rest.first(n)));
    rest = rest.subspan(n);
  }
  drive(c.end());
  // As a server reads it.
  std::string got;
  std::size_t at = 0;
  for (;;) {
    const std::size_t end = said.find("\r\n", at);
    RELOCO_FUZZ_CHECK(end != std::string::npos);
    std::string line = said.substr(at, end - at);
    RELOCO_FUZZ_CHECK(line.find('\n') == std::string::npos && line.find('\r') == std::string::npos);
    at = end + 2;
    if (line == ".") {
      break;
    }
    got += (!line.empty() && line[0] == '.' ? line.substr(1) : line) + "\r\n";
  }
  RELOCO_FUZZ_CHECK(at == said.size());
  RELOCO_FUZZ_CHECK(got == expected);
}

void any_texts(span<const std::byte> in, std::size_t piece) {
  const auto next = [&in]() {
    const std::size_t n = in.empty() ? 0 : std::min<std::size_t>(std::to_integer<std::size_t>(in[0]), in.size() - 1);
    const string_view s = in.empty() ? string_view() : text(in.subspan(1, n));
    in = in.subspan(std::min(in.size(), n + 1));
    return s;
  };
  std::vector<std::byte> memory(16384);
  reloco::mail::writer w(memory);
  const string_view name = next();
  const string_view address = next();
  w.from({name, address}).to({{}, address});
  w.subject(next()).message_id(next(), "x");
  w.header("X-Other", next());
  w.text(next(), next());
  w.attach(next(), "a/b");
  while (!in.empty()) {
    const std::size_t n = std::min(piece, in.size());
    w.add(in.first(n));
    in = in.subspan(n);
  }
  const auto done = w.finish();
  if (!done) {
    return;
  }
  std::string all;
  append(all, *done);
  int headers = 0;
  std::size_t at = 0;
  bool head = true;
  while (at < all.size()) {
    const std::size_t end = all.find("\r\n", at);
    RELOCO_FUZZ_CHECK(end != std::string::npos);
    const std::string line = all.substr(at, end - at);
    RELOCO_FUZZ_CHECK(line.find('\n') == std::string::npos && line.find('\r') == std::string::npos);
    RELOCO_FUZZ_CHECK(line.size() <= 998);
    head = head && !line.empty();
    headers += head && line[0] != ' ' ? 1 : 0;
    at = end + 2;
  }
  RELOCO_FUZZ_CHECK(headers == 7);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const std::uint8_t what = in.take_byte();
  const std::size_t piece = 1U + in.take_byte();
  switch (what % 3) {
  case 0:
    any_server(in.bytes(), piece);
    break;
  case 1:
    any_message(in.bytes(), piece);
    break;
  default:
    any_texts(in.bytes(), piece);
  }
  return 0;
}
