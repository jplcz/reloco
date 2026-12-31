// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// hpack.hpp: the examples of RFC 7541, appendix C, and that what is written is read again.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/byte_cursor.hpp>
#include <reloco/error.hpp>
#include <reloco/hpack.hpp>
#include <reloco/http.hpp>
#include <reloco/random.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

namespace hpack = reloco::hpack;
namespace http = reloco::http;
using reloco::array;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

std::string text_of(string_view s) {
  std::string t;
  for (const char c : s) {
    t.push_back(c);
  }
  return t;
}
unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
bytes from_hex(string_view hex) {
  bytes b;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    b.push_back(static_cast<std::byte>(digit(hex[i]) << 4U | digit(hex[i + 1])));
  }
  return b;
}
/** @brief The headers of a block as lines, or the error. */
std::string read(hpack::decoder &in, span<const std::byte> block, std::size_t room = 1000) {
  std::vector<char> text(room);
  array<http::header, 40> list{};
  const auto all = in.decode(block, text, list.as_span());
  if (!all) {
    return "error " + text_of(reloco::error_name(all.error()));
  }
  std::string lines;
  for (const http::header &h : all->all()) {
    lines += text_of(h.name) + ": " + text_of(h.value) + "\n";
  }
  return lines;
}
std::string read(hpack::decoder &in, string_view hex) {
  const bytes block = from_hex(hex);
  return read(in, block);
}

TEST(Hpack, ReadsTheRequestsOfTheRfc) {
  bytes room(4096);
  hpack::decoder in(room);
  EXPECT_EQ(read(in, "828684418cf1e3c2e5f23a6ba0ab90f4ff"), ":method: GET\n"
                                                            ":scheme: http\n"
                                                            ":path: /\n"
                                                            ":authority: www.example.com\n");
  EXPECT_EQ(read(in, "828684be5886a8eb10649cbf"), ":method: GET\n"
                                                  ":scheme: http\n"
                                                  ":path: /\n"
                                                  ":authority: www.example.com\n"
                                                  "cache-control: no-cache\n");
  EXPECT_EQ(read(in, "828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf"), ":method: GET\n"
                                                                          ":scheme: https\n"
                                                                          ":path: /index.html\n"
                                                                          ":authority: www.example.com\n"
                                                                          "custom-key: custom-value\n");
}
TEST(Hpack, ReadsTheResponsesOfTheRfc) { // whose table has only 256 bytes, so that headers are forgotten
  bytes room(256);
  hpack::decoder in(room);
  EXPECT_EQ(read(in, "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad"
                     "171863c78f0b97c8e9ae82ae43d3"),
            ":status: 302\n"
            "cache-control: private\n"
            "date: Mon, 21 Oct 2013 20:13:21 GMT\n"
            "location: https://www.example.com\n");
  EXPECT_EQ(read(in, "4883640effc1c0bf"), ":status: 307\n"
                                          "cache-control: private\n"
                                          "date: Mon, 21 Oct 2013 20:13:21 GMT\n"
                                          "location: https://www.example.com\n");
  EXPECT_EQ(read(in, "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2"
                     "e6c7b335dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007"),
            ":status: 200\n"
            "cache-control: private\n"
            "date: Mon, 21 Oct 2013 20:13:22 GMT\n"
            "location: https://www.example.com\n"
            "content-encoding: gzip\n"
            "set-cookie: foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1\n");
}
TEST(Hpack, WritesTheRequestsOfTheRfc) {
  bytes room(4096);
  hpack::encoder out(room);
  bytes to(100);
  reloco::byte_writer w(to);
  ASSERT_TRUE(out.begin(w));
  for (const http::header &h : {http::header{":method", "GET"}, http::header{":scheme", "http"},
                                http::header{":path", "/"}, http::header{":authority", "www.example.com"}}) {
    ASSERT_TRUE(out.add(w, h));
  }
  const std::size_t size = w.position();
  to.resize(size);
  EXPECT_EQ(to, from_hex("828684418cf1e3c2e5f23a6ba0ab90f4ff"));
}
TEST(Hpack, ReadsWhatItWrites) {
  reloco::xoshiro256ss random(1);
  bytes in_room(5000);
  bytes out_room(5000);
  hpack::decoder in(in_room);
  hpack::encoder out(out_room);
  for (int round = 0; round < 2000; ++round) {
    if (round % 100 == 50) {
      out.set_limit(static_cast<std::size_t>(reloco::uniform_below(random, 4097)));
      out.set_limit(static_cast<std::size_t>(reloco::uniform_below(random, 4097)));
    }
    std::vector<std::string> texts;
    std::string expected;
    const std::uint64_t count = reloco::uniform_below(random, 12);
    std::size_t most = hpack::encoder::most_to_begin;
    for (std::uint64_t i = 0; i < count; ++i) {
      std::string name = "x-" + std::to_string(reloco::uniform_below(random, 40));
      if (reloco::uniform_below(random, 20) == 0) {
        name = "authorization";
      }
      std::string value;
      const std::uint64_t size = reloco::uniform_below(random, reloco::uniform_below(random, 30) == 0 ? 3000 : 6);
      for (std::uint64_t c = 0; c < size; ++c) {
        value.push_back(static_cast<char>(reloco::uniform_below(random, 256)));
      }
      expected += name + ": " + value + "\n";
      texts.push_back(name);
      texts.push_back(value);
    }
    bytes to(60000);
    reloco::byte_writer w(to);
    ASSERT_TRUE(out.begin(w));
    for (std::size_t i = 0; i < texts.size(); i += 2) {
      const http::header h{string_view(texts.at(i)), string_view(texts.at(i + 1))};
      most += hpack::encoder::most(h);
      ASSERT_TRUE(out.add(w, h));
    }
    const std::size_t size = w.position();
    EXPECT_LE(size, most);
    ASSERT_EQ(read(in, span<const std::byte>(to).first(size), 60000), expected);
  }
}
TEST(Hpack, SecretsAreNotRemembered) {
  bytes room(4096);
  hpack::encoder out(room);
  bytes to(200);
  std::vector<std::size_t> sizes;
  for (int i = 0; i < 2; ++i) {
    for (const http::header &h : {http::header{"cookie", "a=1234567"}, http::header{"x-other", "a=1234567"}}) {
      reloco::byte_writer w(to);
      ASSERT_TRUE(out.add(w, h));
      sizes.push_back(w.position());
    }
  }
  EXPECT_EQ(sizes.at(0), sizes.at(2));
  EXPECT_EQ(sizes.at(3), 1U);
}
TEST(Hpack, WhatIsWrong) {
  const auto fresh = [](string_view hex) {
    bytes room(4096);
    hpack::decoder in(room);
    return read(in, hex);
  };
  const std::string bad = "error " + text_of(reloco::error_name(error::bad_message));
  EXPECT_EQ(fresh("80"), bad);           // there is no header 0
  EXPECT_EQ(fresh("be"), bad);           // nor one that was not sent
  EXPECT_EQ(fresh("ffffffffff7f"), bad); // nor so many
  EXPECT_EQ(fresh("8220"), bad);         // a size after a header
  EXPECT_EQ(fresh("3fe21f"), bad);       // 4097
  EXPECT_EQ(fresh("0005616263"), bad);   // text that is cut off
  EXPECT_EQ(fresh("000161"), bad);
  EXPECT_EQ(fresh("00016184ffffffff"), bad); // the end of the text in it
  EXPECT_EQ(fresh("00016181ff"), bad);       // eight bits of filling
  EXPECT_EQ(fresh("0001618118"), bad);       // zeros as filling
  EXPECT_EQ(fresh("000161811f"), "a: a\n");
  EXPECT_EQ(fresh("3fe11f82"), ":method: GET\n");
}
TEST(Hpack, NoRoom) {
  bytes room(4096);
  hpack::decoder in(room);
  const bytes block = from_hex("000361626303646566");
  EXPECT_EQ(read(in, block, 6), "abc: def\n");
  EXPECT_EQ(read(in, block, 5), "error " + text_of(reloco::error_name(error::capacity_exceeded)));
}

} // namespace
