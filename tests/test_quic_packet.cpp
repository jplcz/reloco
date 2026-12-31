// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// quic_packet.hpp. What is protected needs the crypto library that RELOCO_CRYPTO_* names.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/quic_packet.hpp>

#include <algorithm>

namespace {

namespace quic = reloco::quic;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = span<const std::byte>;

unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
template <std::size_t N> struct hex_bytes {
  explicit hex_bytes(string_view text) : size(text.size() / 2) {
    for (std::size_t i = 0; i < size; ++i) {
      data[i] = static_cast<std::byte>(digit(text[2 * i]) << 4U | digit(text[2 * i + 1]));
    }
  }
  [[nodiscard]] bytes view() const RELOCO_LIFETIMEBOUND { return data.as_span().first(size); }
  std::size_t size;
  reloco::array<std::byte, N> data{};
};
bool same(bytes a, bytes b) { return std::equal(a.begin(), a.end(), b.begin(), b.end()); }

TEST(QuicPacket, Varints) { // RFC 9000, A.1
  const auto read = [](string_view hex) {
    const hex_bytes<8> b(hex);
    quic::reader r(b.view());
    const std::uint64_t v = r.varint();
    EXPECT_TRUE(r.good() && r.empty());
    reloco::array<std::byte, 8> again{};
    quic::writer w(again.as_span());
    w.varint(v);
    if (hex != string_view("4025")) { // which is longer than it has to be
      const std::size_t size = w.size();
      EXPECT_TRUE(same(again.as_span().first(size), b.view()));
    }
    return v;
  };
  EXPECT_EQ(read("c2197c5eff14e88c"), 151'288'809'941'952'652U);
  EXPECT_EQ(read("9d7f3e7d"), 494'878'333U);
  EXPECT_EQ(read("7bbd"), 15'293U);
  EXPECT_EQ(read("25"), 37U);
  EXPECT_EQ(read("4025"), 37U);
  EXPECT_EQ(read("ffffffffffffffff"), quic::max_varint);
  reloco::array<std::byte, 8> room{};
  quic::writer w(room.as_span());
  w.varint(quic::max_varint + 1);
  EXPECT_FALSE(w.good());
  const hex_bytes<8> cut("c2197c");
  quic::reader short_one(cut.view());
  EXPECT_EQ(short_one.varint(), 0U);
  EXPECT_FALSE(short_one.good());
}

TEST(QuicPacket, Numbers) { // RFC 9000, A.3
  EXPECT_EQ(quic::full_number(0x9b32, 16, 0xa82f30ea + 1ULL), 0xa82f9b32U);
  EXPECT_EQ(quic::full_number(0, 8, 0), 0U);
  EXPECT_EQ(quic::full_number(0xFF, 8, 0x100), 0xFFU);
  EXPECT_EQ(quic::full_number(0x01, 8, 0xFF), 0x101U);
}

/** @brief A template, so that nothing needs a cipher where there is none. */
template <typename Block> void initial_of_the_server() { // RFC 9001, A.3
  if constexpr (Block::supported) {
    const quic::connection_id id(hex_bytes<8>("8394c8f03e515708").view());
    const auto secrets = quic::initial_secrets(id);
    ASSERT_TRUE(secrets);
    EXPECT_TRUE(same(secrets->client.as_span(),
                     hex_bytes<32>("c00cf151ca5be075ed0ebfb5c80323c42d6b7db67881289af4008f1f6c357aea").view()));
    EXPECT_TRUE(same(secrets->server.as_span(),
                     hex_bytes<32>("3c199828fd139efd216c155ad844cc81fb82fa8d7446fa7d78be803acdda951b").view()));
    const hex_bytes<160> plain(
        "c1000000010008f067a5502a4262b50040750001"
        "02000000000600405a020000560303eefce7f7b37ba1d1632e96677825ddf73988cfc79825df566dc5430b9a04"
        "5a1200130100002e00330024001d00209d3c940d89690b84d08a60993c144eca684d1081287c834d5311bcf32b"
        "b9da1a002b00020304");
    const hex_bytes<160> sealed(
        "cf000000010008f067a5502a4262b5004075c0d95a482cd0991cd25b0aac406a5816b6394100f37a1c69797554"
        "780bb38cc5a99f5ede4cf73c3ec2493a1839b3dbcba3f6ea46c5b7684df3548e7ddeb9c3bf9c73cc3f3bded74b"
        "562bfb19fb84022f8ef4cdd93795d77d06edbb7aaf2f58891850abbdca3d20398c276456cbc42158407dd074ee");
    reloco::array<std::byte, 160> packet{};
    packet.as_span().first(plain.size).copy_from(plain.view());
    const span<std::byte> whole = packet.as_span().first(sealed.size);
    quic::basic_packet_keys<Block> keys(secrets->server);
    ASSERT_TRUE(keys.seal(whole, 18, 2, 1));
    EXPECT_TRUE(same(whole, sealed.view()));

    const auto head = quic::packet_head::parse(sealed.view(), 8);
    ASSERT_TRUE(head);
    EXPECT_EQ(head->kind, quic::packet_kind::initial);
    EXPECT_EQ(head->to.size(), 0U);
    EXPECT_TRUE(same(head->from.bytes(), hex_bytes<8>("f067a5502a4262b5").view()));
    EXPECT_EQ(head->number_at, 18U);
    EXPECT_EQ(head->size, sealed.size);
    const auto opened = keys.open(whole, head->number_at, 0);
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->number, 1U);
    EXPECT_EQ(opened->first, 0xC1U);
    EXPECT_TRUE(same(opened->content, plain.view().subspan(20)));

    // Whatever is changed is noticed.
    for (std::size_t i = 0; i < sealed.size; ++i) {
      whole.copy_from(sealed.view());
      whole[i] ^= std::byte{0x10};
      const auto p = keys.open(whole, 18, 0);
      EXPECT_FALSE(p) << i;
    }
  } else {
    GTEST_SKIP() << "reloco has no AES of its own";
  }
}
TEST(QuicPacket, InitialOfTheServer) { initial_of_the_server<reloco::detail::block_engine>(); }

template <typename Block> void retry_packet() { // RFC 9001, A.4
  if constexpr (Block::supported) {
    const quic::connection_id id(hex_bytes<8>("8394c8f03e515708").view());
    const hex_bytes<40> retry("ff000000010008f067a5502a4262b5746f6b656e04a265ba2eff4d829058fb3f0f2496ba");
    const auto head = quic::packet_head::parse(retry.view(), 8);
    ASSERT_TRUE(head);
    EXPECT_EQ(head->kind, quic::packet_kind::retry);
    EXPECT_EQ(string_view(head->token.first(5).as_chars()), string_view("token"));
    const auto tag = quic::retry_tag<Block>(id, retry.view().first(retry.size - 16));
    ASSERT_TRUE(tag);
    EXPECT_TRUE(same(tag->as_span(), retry.view().last(16)));
  } else {
    GTEST_SKIP() << "reloco has no AES of its own";
  }
}
TEST(QuicPacket, Retry) { retry_packet<reloco::detail::block_engine>(); }

TEST(QuicPacket, Heads) {
  EXPECT_FALSE(quic::packet_head::parse({}, 8));
  const hex_bytes<40> data("40010203040506070899999999999999999999999999999999999999");
  const auto head = quic::packet_head::parse(data.view(), 8);
  ASSERT_TRUE(head);
  EXPECT_EQ(head->kind, quic::packet_kind::short_head);
  EXPECT_EQ(head->number_at, 9U);
  EXPECT_FALSE(quic::packet_head::parse(data.view(), 40));
  EXPECT_FALSE(quic::packet_head::parse(data.view().first(5), 8));
  EXPECT_FALSE(quic::packet_head::parse(hex_bytes<8>("0001020304050607").view(), 4)); // the fixed bit is missing
  const hex_bytes<16> unknown("cabacada0a01aa02bbcc55");
  const auto other = quic::packet_head::parse(unknown.view(), 8);
  ASSERT_TRUE(other);
  EXPECT_EQ(other->version, 0xBACADA0AU);
  EXPECT_EQ(other->from.size(), 2U);
  // The length says more than there is.
  EXPECT_EQ(quic::packet_head::parse(hex_bytes<16>("e000000001000041000102").view(), 8).error(), error::bad_message);
}

TEST(QuicPacket, SecretsGoOn) {
  // RFC 9001, A.5, but with this cipher: the secret after it is the same for all with SHA-256.
  reloco::sha256_digest secret{};
  secret.as_span().copy_from(hex_bytes<32>("9ac312a7f877468ebe69422748ad00a15443f18203a07d6060f688f30f21632b").view());
  const auto next = quic::next_secret(secret);
  ASSERT_TRUE(next);
  EXPECT_TRUE(
      same(next->as_span(), hex_bytes<32>("1223504755036d556342ee9361d253421a826c9ecdf3c7148684b36b714881f9").view()));
}

} // namespace
