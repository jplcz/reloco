// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// websocket.hpp: the handshake, frames and messages.

#include <gtest/gtest.h>

#include <reloco/deflate.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/websocket.hpp>

#include <algorithm>
#include <memory>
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

// ---- compression ----

/** What @p made, by make_unique, points to. */
template <typename T> T &made_of(const std::unique_ptr<T> &made RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("make_unique does not return null") { return *made; }
}

std::string packed(const std::string &text) {
  std::vector<std::byte> out(reloco::deflate_bound(text.size()) + 8U);
  const auto work = std::make_unique<reloco::deflate_workspace>();
  const auto n = reloco::deflate_message(sv(text).as_bytes(), span<std::byte>(out.data(), out.size()), made_of(work));
  EXPECT_TRUE(n);
  return str(span<const std::byte>(out.data(), n.value_or(0)));
}
std::string compressed_frame(opcode op, const std::string &data, bool final = true) {
  std::string out = frame(op, data, final);
  RELOCO_UNSAFE("a frame has at least two bytes") { out[0] = static_cast<char>(out[0] | 0x40); }
  return out;
}

TEST(WebSocketCompressionTest, Offers) {
  using namespace std::string_literals;
  reloco::array<std::byte, 512> out{};
  reloco::array<http::header, 8> storage{};
  auto terms = [&](const std::string &offer, unsigned bits = 15) {
    const std::string text = "GET / HTTP/1.1\r\nHost: a\r\nSec-WebSocket-Extensions: " + offer + "\r\n\r\n";
    const auto r = http::parse_request(sv(text).as_bytes(), storage.as_span());
    EXPECT_TRUE(r) << text;
    return ws::accept_compression(*r, bits);
  };
  for (const std::string &good : {"permessage-deflate"s, "permessage-deflate; client_max_window_bits"s,
                                  "permessage-deflate;client_max_window_bits=10 ; server_no_context_takeover"s,
                                  "permessage-deflate; client_max_window_bits=\"9\""s, "x-other, permessage-deflate"s,
                                  "permessage-deflate; new_thing=1, permessage-deflate"s}) {
    const auto t = terms(good);
    ASSERT_TRUE(t.has_value()) << good;
    EXPECT_FALSE(t->server_window_bits.has_value());
  }
  for (const std::string &bad :
       {"x-other"s, "permessage-deflate; client_max_window_bits=7"s, "permessage-deflate; client_max_window_bits=16"s,
        "permessage-deflate; server_max_window_bits"s, "permessage-deflate; client_max_window_bits=09"s,
        "permessage-deflate; server_no_context_takeover=1"s, "permessage-deflate; client_max_window_bits="s,
        "permessage-deflate; server_no_context_takeover; server_no_context_takeover"s,
        "permessage-deflate; server_max_window_bits=10"s, "permessage-deflate;"s, "permessage-deflate=1"s}) {
    EXPECT_FALSE(terms(bad).has_value()) << bad;
  }
  EXPECT_FALSE(terms("permessage-deflate; server_max_window_bits=9", 10).has_value());
  for (const unsigned bits : {9U, 10U, 15U}) {
    const auto t = terms("permessage-deflate; server_max_window_bits=" + std::to_string(bits), 9);
    ASSERT_TRUE(t.has_value());
    EXPECT_EQ(t->server_window_bits.value_or(0), bits);
    http::head_writer w(out.as_span());
    w.response(101);
    ws::write_compression(w, *t);
    EXPECT_NE(str(get(w.finish())).find("; server_max_window_bits=" + std::to_string(bits) + "\r\n"),
              std::string::npos);
  }
}

TEST(WebSocketCompressionTest, Handshake) {
  using namespace std::string_literals;
  reloco::array<std::byte, 512> out{};
  reloco::array<http::header, 8> storage{};
  const string_view sample("dGhlIHNhbXBsZSBub25jZQ==");
  http::head_writer q(out.as_span());
  ws::write_request(q, "/", "a", sample);
  ws::offer_compression(q);
  const std::string asked = str(get(q.finish()));
  const auto request = http::parse_request(sv(asked).as_bytes(), storage.as_span());
  ASSERT_TRUE(request && ws::check_request(*request));
  const auto terms = ws::accept_compression(*request);
  ASSERT_TRUE(terms.has_value());

  auto answered = [&](const std::string &extension, bool offered) {
    http::head_writer a(out.as_span());
    ws::write_response(a, sample);
    if (extension == "ours") {
      ws::write_compression(a, *terms);
    } else if (!extension.empty()) {
      a.header("Sec-WebSocket-Extensions", sv(extension));
    }
    const std::string text = str(get(a.finish()));
    reloco::array<http::header, 8> headers{};
    const auto r = http::parse_response(sv(text).as_bytes(), headers.as_span());
    EXPECT_TRUE(r);
    const auto ok = ws::check_response(*r, sample, offered);
    return std::pair<bool, bool>(static_cast<bool>(ok), ws::uses_compression(*r));
  };
  EXPECT_EQ(answered("ours", true), std::make_pair(true, true));
  EXPECT_EQ(answered("", true), std::make_pair(true, false));
  EXPECT_FALSE(answered("ours", false).first);
  EXPECT_TRUE(answered("permessage-deflate; server_no_context_takeover; server_max_window_bits=12", true).first);
  for (const std::string &bad :
       {"permessage-deflate"s, "permessage-deflate; server_no_context_takeover; client_max_window_bits=9"s,
        "permessage-deflate; server_no_context_takeover, permessage-deflate; server_no_context_takeover"s, "x-other"s,
        "permessage-deflate; server_no_context_takeover; more"s}) {
    EXPECT_FALSE(answered(bad, true).first) << bad;
  }
}

received read_packed(const std::string &in, std::size_t piece, std::size_t room = 2000) {
  const auto work = std::make_unique<reloco::inflate_workspace>();
  std::vector<std::byte> storage(1000);
  std::vector<std::byte> unpacked(room);
  ws::message_reader reader(ws::role::server, span<std::byte>(storage.data(), storage.size()),
                            {span<std::byte>(unpacked.data(), unpacked.size()), made_of(work)});
  received out;
  for (std::size_t at = 0; at < in.size();) {
    const auto rest = sv(in).as_bytes().subspan(at);
    const auto part = reader.next(rest.first(std::min(piece, rest.size())));
    if (!part) {
      out.e = part.error();
      break;
    }
    at += part->consumed;
    if (part->message.has_value()) {
      out.messages.emplace_back(part->message->kind, str(part->message->data));
    }
  }
  return out;
}

TEST(WebSocketCompressionTest, Messages) {
  using namespace std::string_literals;
  std::string longer;
  for (int i = 0; i < 150; ++i) {
    longer += "message " + std::to_string(i % 10) + ' ';
  }
  const std::string small = packed(longer);
  EXPECT_LT(small.size(), longer.size() / 4U);
  const std::string in = compressed_frame(opcode::text, small.substr(0, 9), false) + frame(opcode::ping, "p") +
                         frame(opcode::continuation, small.substr(9)) + frame(opcode::text, "plain") +
                         compressed_frame(opcode::binary, packed(""));
  const std::vector<std::pair<message_kind, std::string>> expected{{message_kind::ping, "p"},
                                                                   {message_kind::text, longer},
                                                                   {message_kind::text, "plain"},
                                                                   {message_kind::binary, ""}};
  for (std::size_t piece = 1; piece < 200; ++piece) {
    const received r = read_packed(in, piece);
    EXPECT_EQ(r.e, error{});
    ASSERT_TRUE(r.messages == expected) << piece;
  }

  // The examples of RFC 7692, section 7.2.3: "Hello" with fixed codes, stored, with a last block, and in two blocks.
  for (const std::string &hello :
       {"\xf2\x48\xcd\xc9\xc9\x07\x00"s, "\x00\x05\x00\xfa\xff\x48\x65\x6c\x6c\x6f\x00"s,
        "\xf3\x48\xcd\xc9\xc9\x07\x00\x00"s, "\xf2\x48\x05\x00\x00\x00\xff\xff\xca\xc9\xc9\x07\x00"s}) {
    const received r = read_packed(compressed_frame(opcode::text, hello), 100);
    ASSERT_EQ(r.messages.size(), 1U) << hex(sv(hello).as_bytes());
    EXPECT_EQ(r.messages.at(0).second, "Hello");
  }
  EXPECT_EQ(read_packed(compressed_frame(opcode::text, "\x00"), 100).e, error::bad_message);
}

TEST(WebSocketCompressionTest, Refuses) {
  const std::string bomb = compressed_frame(opcode::binary, packed(std::string(100'000, 'a')));
  EXPECT_EQ(read_packed(bomb, 5000).e, error::message_too_large);
  EXPECT_EQ(read_packed(compressed_frame(opcode::binary, "\xff\xff"), 100).e, error::bad_message);
  EXPECT_EQ(read_packed(compressed_frame(opcode::text, packed("\xFF")), 100).e, error::bad_message);
  EXPECT_EQ(read_packed(compressed_frame(opcode::ping, ""), 100).e, error::protocol_error);
  EXPECT_EQ(read_packed(frame(opcode::text, "a", false) + compressed_frame(opcode::continuation, "b"), 100).e,
            error::protocol_error);
  EXPECT_EQ(read(compressed_frame(opcode::text, packed("a")), 100).e, error::protocol_error); // not agreed to
}

} // namespace
