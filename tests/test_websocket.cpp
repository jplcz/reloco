// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// websocket.hpp: the handshake, frames and messages.

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/websocket.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace http = reloco::http;
namespace ws = reloco::websocket;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using ws::message_kind;
using ws::opcode;

string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(s.begin(), s.end());
  }
}
std::string str(span<const std::byte> b) { return str(string_view::from_bytes(b)); }
template <typename T> error error_of(const result<T> &r) { return r ? error{} : r.error(); }
/** The value of @p r, which has one. */
template <typename T> T get(const result<T> &r) {
  EXPECT_TRUE(r);
  return *r;
}
std::string hex(span<const std::byte> b) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::string out;
    for (const std::byte v : b) {
      out += "0123456789abcdef"[std::to_integer<unsigned>(v) >> 4U];
      out += "0123456789abcdef"[std::to_integer<unsigned>(v) & 15U];
    }
    return out;
  }
}

constexpr ws::mask_key key{std::byte{0x37}, std::byte{0xfa}, std::byte{0x21}, std::byte{0x3d}};

std::string frame(opcode op, std::string data, bool final = true, bool masked = true) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    ws::frame_header h;
    h.op = op;
    h.final = final;
    h.length = data.size();
    if (masked) {
      h.mask = key;
      for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<char>(static_cast<std::byte>(data[i]) ^ key[i % 4]);
      }
    }
    return str(ws::frame_prefix(h).bytes()) + data;
  }
}

TEST(WebSocketTest, Handshake) {
  const string_view sample("dGhlIHNhbXBsZSBub25jZQ=="); // the example of RFC 6455
  EXPECT_EQ(str(string_view(ws::accept_for(sample).as_span())), "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");
  reloco::array<std::byte, 16> random{};
  random.as_span().copy_from(string_view("the sample nonce").as_bytes());
  const auto made = ws::make_key(random);
  EXPECT_EQ(str(string_view(made.as_span())), str(sample));

  reloco::array<std::byte, 512> out{};
  reloco::array<http::header, 8> storage{};
  http::head_writer w(out.as_span());
  ws::write_request(w, "/chat", "example.com", sample);
  const std::string asked = str(get(w.finish()));
  const auto request = http::parse_request(sv(asked).as_bytes(), storage.as_span());
  ASSERT_TRUE(request);
  const auto got = ws::check_request(*request);
  ASSERT_TRUE(got);
  EXPECT_EQ(str(*got), str(sample));

  auto refused = [&](const std::string &from, const std::string &to) {
    std::string text = asked;
    text.replace(text.find(from), from.size(), to);
    const auto r = http::parse_request(sv(text).as_bytes(), storage.as_span());
    EXPECT_TRUE(r) << text;
    return error_of(ws::check_request(*r));
  };
  EXPECT_EQ(refused("GET", "PUT"), error::bad_message);
  EXPECT_EQ(refused("Upgrade: websocket", "Upgrade: h2c"), error::bad_message);
  EXPECT_EQ(refused("Connection: Upgrade", "Connection: close"), error::bad_message);
  EXPECT_EQ(refused("Version: 13", "Version: 8"), error::protocol_not_supported);
  EXPECT_EQ(refused("bXBsZSBub25jZQ==", "bXBsZSBub25j"), error::bad_message);
  EXPECT_EQ(refused("Connection: Upgrade", "Connection: keep-alive, upgrade"), error{});

  http::head_writer a(out.as_span());
  ws::write_response(a, sample);
  const std::string answer = str(get(a.finish()));
  auto check = [&](const std::string &text, string_view with) {
    const auto r = http::parse_response(sv(text).as_bytes(), storage.as_span());
    EXPECT_TRUE(r);
    return error_of(ws::check_response(*r, with));
  };
  EXPECT_EQ(check(answer, sample), error{});
  EXPECT_EQ(check(answer, "AAAAIHNhbXBsZSBub25jZQ=="), error::protocol_error);
  std::string more = answer;
  more.insert(more.size() - 2, "Sec-WebSocket-Extensions: permessage-deflate\r\n");
  EXPECT_EQ(check(more, sample), error::protocol_error);
}

TEST(WebSocketTest, FrameHeaders) {
  for (const std::uint64_t length : {std::uint64_t{0}, std::uint64_t{125}, std::uint64_t{126}, std::uint64_t{65535},
                                     std::uint64_t{65536}, ~std::uint64_t{0} >> 1U}) {
    for (const bool masked : {false, true}) {
      ws::frame_header h;
      h.op = opcode::binary;
      h.final = masked;
      h.length = length;
      if (masked) {
        h.mask = key;
      }
      const ws::frame_prefix p(h);
      for (std::size_t n = 0; n < p.bytes().size(); ++n) {
        const auto part = ws::parse_frame_header(p.bytes().first(n));
        EXPECT_TRUE(part && !part->has_value());
      }
      const auto back = ws::parse_frame_header(p.bytes());
      ASSERT_TRUE(back && back->has_value());
      EXPECT_EQ((*back)->length, length);
      EXPECT_EQ((*back)->size, p.bytes().size());
      EXPECT_EQ((*back)->final, masked);
      EXPECT_TRUE((*back)->mask == h.mask);
    }
  }
  using namespace std::string_literals;
  for (const std::string &bad :
       {"\xC1"s, "\x83"s, "\x8B"s, "\x08"s, "\x88\x7E"s, "\x82\x7E\x00\x7D"s,
        "\x82\x7F\x00\x00\x00\x00\x00\x00\xFF\xFF"s, "\x82\x7F\x80\x00\x00\x00\x00\x00\x00\x00"s}) {
    EXPECT_EQ(error_of(ws::parse_frame_header(sv(bad).as_bytes())), error::protocol_error) << hex(sv(bad).as_bytes());
  }
}

TEST(WebSocketTest, Masks) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::string text;
    for (int i = 0; i < 100; ++i) {
      text += static_cast<char>(i * 7);
    }
    for (std::size_t offset = 0; offset < 9; ++offset) {
      for (std::size_t size = 0; size < 40; ++size) {
        std::string got = text.substr(0, size);
        ws::apply_mask(span<char>(got.data(), got.size()).as_writable_bytes(), key, offset);
        for (std::size_t i = 0; i < size; ++i) {
          ASSERT_EQ(static_cast<std::byte>(got[i]), static_cast<std::byte>(text[i]) ^ key[(offset + i) % 4]);
        }
      }
    }
  }
}

struct received {
  std::vector<std::pair<message_kind, std::string>> messages;
  error e{};
  bool closed{false};
  bool idle{false};
};
received read(const std::string &in, std::size_t piece, ws::role self = ws::role::server) {
  std::vector<std::byte> storage(300);
  ws::message_reader reader(self, span<std::byte>(storage.data(), storage.size()));
  received out;
  for (std::size_t at = 0; at < in.size();) {
    const auto rest = sv(in).as_bytes().subspan(at);
    const auto part = reader.next(rest.first(std::min(piece, rest.size())));
    if (!part) {
      out.e = part.error();
      EXPECT_EQ(error_of(reader.next({})), out.e);
      break;
    }
    at += part->consumed;
    if (part->message.has_value()) {
      out.messages.emplace_back(part->message->kind, str(part->message->data));
    }
  }
  out.closed = reader.closed();
  out.idle = reader.idle();
  return out;
}

TEST(WebSocketTest, Messages) {
  const std::string in = frame(opcode::text, "Hel", false) + frame(opcode::ping, "p") +
                         frame(opcode::continuation, "", false) + frame(opcode::continuation, "lo") +
                         frame(opcode::binary, std::string(300, 'b')) + frame(opcode::pong, "") +
                         frame(opcode::text, "") +
                         frame(opcode::close, "\x03\xE8"
                                              "bye") +
                         "whatever follows";
  const std::vector<std::pair<message_kind, std::string>> expected{{message_kind::ping, "p"},
                                                                   {message_kind::text, "Hello"},
                                                                   {message_kind::binary, std::string(300, 'b')},
                                                                   {message_kind::pong, ""},
                                                                   {message_kind::text, ""},
                                                                   {message_kind::close, "\x03\xE8"
                                                                                         "bye"}};
  for (std::size_t piece = 1; piece < 400; ++piece) {
    const received r = read(in, piece);
    EXPECT_EQ(r.e, error{});
    EXPECT_TRUE(r.closed);
    ASSERT_TRUE(r.messages == expected) << piece;
  }
  EXPECT_EQ(read(frame(opcode::text, "a", true, false), 9, ws::role::client).messages.size(), 1U);
  EXPECT_TRUE(read(frame(opcode::text, "a"), 9).idle);
  EXPECT_FALSE(read(frame(opcode::text, "a", false), 9).idle);
  EXPECT_FALSE(read(frame(opcode::text, "a").substr(0, 1), 9).idle);
}

TEST(WebSocketTest, Refuses) {
  const auto e = [](const std::string &in) { return read(in, 1000).e; };
  EXPECT_EQ(e(frame(opcode::text, "a", true, false)), error::protocol_error); // a client must mask
  EXPECT_EQ(read(frame(opcode::text, "a"), 9, ws::role::client).e, error::protocol_error);
  EXPECT_EQ(e(frame(opcode::continuation, "a")), error::protocol_error);
  EXPECT_EQ(e(frame(opcode::text, "a", false) + frame(opcode::text, "b")), error::protocol_error);
  EXPECT_EQ(e(frame(opcode::text, "\xFF")), error::bad_message);
  EXPECT_EQ(e(frame(opcode::text, "\xC3", false) + frame(opcode::continuation, "\xA9")), error{});
  EXPECT_EQ(e(frame(opcode::binary, std::string(301, 'a')).substr(0, 10)), error::message_too_large);
  EXPECT_EQ(e(frame(opcode::binary, std::string(300, 'a'), false) + frame(opcode::continuation, "b")),
            error::message_too_large);
  EXPECT_EQ(e(frame(opcode::close, "a")), error::protocol_error);
  EXPECT_EQ(e(frame(opcode::close, "\x03\xED")), error::protocol_error); // 1005
  EXPECT_EQ(e(frame(opcode::close, "\x03\xE8\xFF")), error::bad_message);
  EXPECT_EQ(e(frame(opcode::close, "")), error{});
  EXPECT_EQ(ws::close_code_for(error::bad_message), 1007);
}

TEST(WebSocketTest, Closing) {
  const ws::close_data d(ws::close_code::going_away, "restart");
  const auto info = ws::parse_close(d.bytes());
  ASSERT_TRUE(info);
  EXPECT_EQ(info->code, 1001);
  EXPECT_EQ(str(info->reason), "restart");
  EXPECT_EQ(get(ws::parse_close({})).code, ws::close_code::none);
  std::string longer(122, 'a');
  longer += "\xC3\xA9";
  const ws::close_data cut(1000, sv(longer)); // not in the middle of the last character
  EXPECT_EQ(cut.bytes().size(), 124U);
  EXPECT_TRUE(ws::parse_close(cut.bytes()));
}

} // namespace
