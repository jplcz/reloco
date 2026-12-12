// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/bit_stream.hpp>

#include <cstddef>
#include <cstdint>

namespace {

template <typename Reader> std::uint64_t read(Reader &r, unsigned n) {
  const auto v = r.read_bits(n);
  EXPECT_TRUE(v.has_value());
  return v.has_value() ? *v : ~std::uint64_t{0};
}

} // namespace

TEST(BitStreamTest, MsbFirstLayoutMatchesNetworkOrder) {
  reloco::array<std::byte, 2> buf{};
  reloco::bit_writer<reloco::bit_order::msb_first> w(buf.as_span());
  ASSERT_TRUE(w.write_bits(0b101, 3).has_value());
  ASSERT_TRUE(w.write_bits(0b11, 2).has_value());
  ASSERT_TRUE(w.write_bit(false).has_value());
  ASSERT_TRUE(w.write_bits(0x3FF, 10).has_value());
  EXPECT_EQ(16u, w.bit_position());
  // 101 11 0 1111111111 -> 1011 1011 | 1111 1111
  EXPECT_EQ(std::byte{0xBB}, buf[0]);
  EXPECT_EQ(std::byte{0xFF}, buf[1]);

  reloco::bit_reader<reloco::bit_order::msb_first> r(w.written());
  EXPECT_EQ(0b101u, read(r, 3));
  EXPECT_EQ(0b11u, read(r, 2));
  const auto bit = r.read_bit();
  ASSERT_TRUE(bit.has_value());
  EXPECT_FALSE(*bit);
  EXPECT_EQ(0x3FFu, read(r, 10));
  EXPECT_EQ(0u, r.bits_remaining());
}

TEST(BitStreamTest, LsbFirstLayoutMatchesDeflate) {
  reloco::array<std::byte, 2> buf{};
  reloco::bit_writer<reloco::bit_order::lsb_first> w(buf.as_span());
  // DEFLATE block header: BFINAL=1, BTYPE=01 (fixed Huffman) -> low bits of byte 0 are 011 read LSB first.
  ASSERT_TRUE(w.write_bits(1, 1).has_value());
  ASSERT_TRUE(w.write_bits(0b01, 2).has_value());
  ASSERT_TRUE(w.write_bits(0x1F, 5).has_value());
  ASSERT_TRUE(w.write_bits(0xA5, 8).has_value());
  EXPECT_EQ(std::byte{0xFB}, buf[0]); // 11111 01 1
  EXPECT_EQ(std::byte{0xA5}, buf[1]);

  reloco::bit_reader<reloco::bit_order::lsb_first> r(w.written());
  EXPECT_EQ(1u, read(r, 1));
  EXPECT_EQ(0b01u, read(r, 2));
  EXPECT_EQ(0x1Fu, read(r, 5));
  EXPECT_EQ(0xA5u, read(r, 8));
}

TEST(BitStreamTest, SixtyFourBitFieldsRoundTripAcrossBytes) {
  reloco::array<std::byte, 17> buf{};
  reloco::bit_writer<> w(buf.as_span());
  ASSERT_TRUE(w.write_bits(1, 3).has_value());
  ASSERT_TRUE(w.write_bits(0xFEDCBA9876543210ULL, 64).has_value());
  ASSERT_TRUE(w.write_bits(0x0123456789ABCDEFULL, 64).has_value());
  EXPECT_EQ(17u, w.bytes_used());
  reloco::bit_reader<> r(w.written());
  EXPECT_EQ(1u, read(r, 3));
  EXPECT_EQ(0xFEDCBA9876543210ULL, read(r, 64));
  EXPECT_EQ(0x0123456789ABCDEFULL, read(r, 64));
}

TEST(BitStreamTest, FailuresChangeNothing) {
  reloco::array<std::byte, 1> buf{std::byte{0xAA}};
  reloco::bit_writer<> w(buf.as_span());
  EXPECT_EQ(reloco::error::invalid_argument, w.write_bits(0b100, 2).error()); // value wider than the field
  EXPECT_EQ(reloco::error::invalid_argument, w.write_bits(0, 65).error());
  ASSERT_TRUE(w.write_bits(0, 5).has_value());
  EXPECT_EQ(reloco::error::out_of_bounds, w.write_bits(0, 4).error());
  EXPECT_EQ(5u, w.bit_position());
  w.align(); // pads the last 3 bits with zeros
  EXPECT_TRUE(w.is_aligned());
  EXPECT_EQ(std::byte{0x00}, buf[0]);
  EXPECT_EQ(reloco::error::out_of_bounds, w.write_bit(true).error());

  const reloco::array<std::byte, 1> src{std::byte{0xF0}};
  reloco::bit_reader<> r(src.as_span());
  EXPECT_EQ(reloco::error::out_of_bounds, r.read_bits(9).error());
  EXPECT_EQ(0u, r.bit_position());
  EXPECT_EQ(reloco::error::out_of_bounds, r.skip_bits(9).error());
}

TEST(BitStreamTest, PeekSkipAlignAndStartByte) {
  const reloco::array<std::byte, 3> src{std::byte{0x12}, std::byte{0xF0}, std::byte{0x0F}};
  reloco::bit_reader<> r(src.as_span(), 1);
  EXPECT_EQ(1u, r.byte_position());
  const auto peeked = r.peek_bits(4);
  ASSERT_TRUE(peeked.has_value());
  EXPECT_EQ(0xFu, *peeked);
  EXPECT_EQ(8u, r.bit_position()); // peek did not consume
  ASSERT_TRUE(r.skip_bits(2).has_value());
  EXPECT_FALSE(r.is_aligned());
  r.align();
  EXPECT_EQ(2u, r.byte_position());
  EXPECT_EQ(0x0Fu, read(r, 8));
  r.align(); // already aligned: no-op
  EXPECT_EQ(3u, r.byte_position());
}
