// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/coap.hpp>

#include <string>
#include <vector>

namespace coap_tests {

namespace coap = reloco::coap;
using reloco::error;
using reloco::span;
using reloco::string_view;

using buffer = reloco::array<std::byte, 128>;

std::string hex(span<const std::byte> v) {
  static constexpr reloco::string_view digits = "0123456789abcdef";
  std::string out;
  for (const std::byte b : v) {
    out += digits[std::to_integer<std::size_t>(b) >> 4U];
    out += digits[std::to_integer<std::size_t>(b) & 15U];
  }
  return out;
}
template <std::size_t N> reloco::array<std::byte, N> raw(const unsigned char (&v)[N]) {
  reloco::array<std::byte, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
    RELOCO_UNSAFE("i is below N") { out[i] = static_cast<std::byte>(v[i]); }
  }
  return out;
}

TEST(Coap, ExamplesOfTheRfc) {
  // RFC 7252, appendix A, figure 16: GET /temperature, and the answer
  buffer room{};
  coap::message_writer w(room.as_span());
  w.begin(coap::type::confirmable, coap::code::get, 0x7D34);
  w.uri_path("temperature");
  const auto request = w.finish();
  ASSERT_TRUE(request);
  EXPECT_EQ(hex(*request), "40017d34bb74656d7065726174757265");
  const auto m = coap::message::parse(*request);
  ASSERT_TRUE(m);
  EXPECT_EQ(m->type(), coap::type::confirmable);
  EXPECT_EQ(m->code(), coap::code::get);
  EXPECT_EQ(m->id(), 0x7D34);
  EXPECT_TRUE(m->path_is("temperature"));
  EXPECT_FALSE(m->path_is("temp"));
  EXPECT_FALSE(m->path_is("temperature/x"));
  EXPECT_TRUE(m->payload().empty());

  buffer other{};
  coap::message_writer a(other.as_span());
  a.begin(coap::type::acknowledgement, coap::code::content, m->id(), m->token());
  const auto answer = a.finish(string_view("22.3 C").as_bytes());
  ASSERT_TRUE(answer);
  EXPECT_EQ(hex(*answer), "60457d34ff32322e332043");
  const auto got = coap::message::parse(*answer);
  ASSERT_TRUE(got);
  EXPECT_TRUE(string_view(got->payload().as_chars()) == "22.3 C");
  EXPECT_TRUE(coap::is_success(got->code()));
}

TEST(Coap, AllKindsOfOptions) {
  buffer room{};
  coap::message_writer w(room.as_span());
  const coap::token t = coap::token::of(0xDEADBEEF);
  w.begin(coap::type::non_confirmable, coap::code::put, 1, t);
  w.add(coap::option::uri_host, "example.org");
  w.observe(0);
  w.uri_path("/a/bc//d");
  w.content(coap::content_format::cbor);
  w.uri_query("x=1&y=2");
  w.accept(coap::content_format::text);
  w.block1({1000, true, 5});
  w.add(static_cast<coap::option>(2000), string_view("12345678901234567890"));
  const auto n = w.finish(string_view("!").as_bytes());
  ASSERT_TRUE(n);
  const auto m = coap::message::parse(*n);
  ASSERT_TRUE(m);
  EXPECT_EQ(m->token(), t);
  EXPECT_TRUE(m->path_is("a/bc//d"));
  EXPECT_FALSE(m->path_is("a/bc/d"));
  EXPECT_FALSE(m->path_is("a/bc//d/"));
  EXPECT_FALSE(m->path_is("a/bc/"));
  EXPECT_TRUE(m->has_format(coap::content_format::cbor));
  EXPECT_EQ(m->find_number(coap::option::observe).value_or(9), 0U);
  EXPECT_EQ(m->find_number(coap::option::accept).value_or(9), 0U);
  EXPECT_FALSE(m->find(coap::option::etag).has_value());
  const auto b = m->find_block(coap::option::block1);
  ASSERT_TRUE(b.has_value());
  EXPECT_EQ(b->number, 1000U);
  EXPECT_TRUE(b->more);
  EXPECT_EQ(b->size(), 512U);
  EXPECT_EQ(b->offset(), 512'000U);
  EXPECT_FALSE(m->find_block(coap::option::block2).has_value());
  EXPECT_FALSE(m->has_unknown_critical());
  const auto big = m->find(static_cast<coap::option>(2000));
  ASSERT_TRUE(big.has_value());
  EXPECT_TRUE(big->text() == "12345678901234567890");
  EXPECT_TRUE(string_view(m->payload().as_chars()) == "!");

  w.begin(coap::type::confirmable, coap::code::get, 2);
  w.add(static_cast<coap::option>(2001), string_view(""));
  const auto odd = w.finish();
  ASSERT_TRUE(odd);
  const auto critical = coap::message::parse(*odd);
  ASSERT_TRUE(critical);
  EXPECT_TRUE(critical->has_unknown_critical());
}

TEST(Coap, KeepsTheFirstMistake) {
  buffer room{};
  coap::message_writer w(room.as_span());
  w.begin(coap::type::confirmable, coap::code::get, 1);
  w.accept(coap::content_format::text);
  w.uri_path("a"); // its number is lower
  EXPECT_EQ(w.finish().error(), error::invalid_argument);
  coap::message_writer small(room.as_span().first(10));
  small.begin(coap::type::confirmable, coap::code::get, 1);
  small.uri_path("temperature");
  EXPECT_EQ(small.finish().error(), error::capacity_exceeded);
  small.begin(coap::type::confirmable, coap::code::get, 1); // good again
  EXPECT_TRUE(small.finish());
  EXPECT_EQ(small.payload_room().size(), 5U);
  EXPECT_EQ(small.finish(6).error(), error::invalid_argument);
  EXPECT_TRUE(small.finish(5));
}

TEST(Coap, RefusesWhatIsNoMessage) {
  const auto bad = [](span<const std::byte> v) { return coap::message::parse(v).error() == error::bad_message; };
  EXPECT_TRUE(bad({}));
  EXPECT_TRUE(bad(raw({0x40, 1, 0}).as_span()));
  EXPECT_TRUE(bad(raw({0x80, 1, 0, 0}).as_span())); // version 2
  EXPECT_TRUE(bad(raw({0x49, 1, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9}).as_span()));
  EXPECT_TRUE(bad(raw({0x42, 1, 0, 0, 1}).as_span()));
  EXPECT_TRUE(bad(raw({0x40, 1, 0, 0, 0xFF}).as_span()));      // a mark without a payload
  EXPECT_TRUE(bad(raw({0x40, 1, 0, 0, 0xF1, 0}).as_span()));   // reserved
  EXPECT_TRUE(bad(raw({0x40, 1, 0, 0, 0xB2, 'a'}).as_span())); // cut off
  EXPECT_TRUE(bad(raw({0x40, 1, 0, 0, 0xE0, 0xFF}).as_span()));
  EXPECT_TRUE(bad(raw({0x40, 0, 0, 0, 0xB1, 'a'}).as_span())); // empty, and yet not
  EXPECT_TRUE(coap::message::parse(coap::empty_message(coap::type::reset, 7).as_span()));
}

} // namespace coap_tests
