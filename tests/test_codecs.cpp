// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Checksums (adler32, xxh32), text encodings (base64, hex) and decompressors (inflate, lz4), against published
// vectors and streams made by zlib/Python and liblz4. tests/test_codec_interop.cpp compares with the libraries live.

#include "test_global.hpp"

#include "reloco/lifetime.hpp"
#include <gtest/gtest.h>
#include <reloco/adler32.hpp>
#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/hex.hpp>
#include <reloco/inflate.hpp>
#include <reloco/lz4.hpp>
#include <reloco/xxhash.hpp>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <random>
#include <string>
#include <vector>

using reloco::error;

namespace {

reloco::span<const std::byte> bytes_of(const std::vector<std::uint8_t> &v RELOCO_LIFETIMEBOUND) {
  const reloco::span<const std::uint8_t> s(v.data(), v.size());
  return s.as_bytes();
}

reloco::span<const std::byte> bytes_of(const std::string &v RELOCO_LIFETIMEBOUND) {
  const reloco::span<const char> s(v.data(), v.size());
  return s.as_bytes();
}

reloco::span<std::byte> writable(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
reloco::span<char> writable(std::string &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

std::string text_of(const std::vector<std::byte> &v, std::size_t n) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::string out(n, '\0');
    for (std::size_t i = 0; i < n; ++i) {
      out[i] = static_cast<char>(v[i]);
    }
    return out;
  }
}

const std::string deflate_text = "Hello, hello, hello, hello! deflate deflate deflate deflate.";
const std::vector<std::uint8_t> raw_deflate = {0xF3, 0x48, 0xCD, 0xC9, 0xC9, 0xD7, 0x51, 0xC8, 0xC0, 0xA4, 0x14, 0x15,
                                               0x52, 0x52, 0xD3, 0x72, 0x12, 0x4B, 0x52, 0x71, 0xD1, 0x7A, 0x00};
const std::vector<std::uint8_t> zlib_stream = {0x78, 0xDA, 0xF3, 0x48, 0xCD, 0xC9, 0xC9, 0xD7, 0x51, 0xC8,
                                               0xC0, 0xA4, 0x14, 0x15, 0x52, 0x52, 0xD3, 0x72, 0x12, 0x4B,
                                               0x52, 0x71, 0xD1, 0x7A, 0x00, 0x7C, 0xF2, 0x15, 0x38};
const std::vector<std::uint8_t> gzip_member = {0x1F, 0x8B, 0x08, 0x08, 0x00, 0x00, 0x00, 0x00, 0x02, 0xFF, 0x61, 0x2E,
                                               0x74, 0x78, 0x74, 0x00, 0xF3, 0x48, 0xCD, 0xC9, 0xC9, 0xD7, 0x51, 0xC8,
                                               0xC0, 0xA4, 0x14, 0x15, 0x52, 0x52, 0xD3, 0x72, 0x12, 0x4B, 0x52, 0x71,
                                               0xD1, 0x7A, 0x00, 0x98, 0xFF, 0xB4, 0xD5, 0x3C, 0x00, 0x00, 0x00};

const std::string lz4_text = "Hello, hello, hello, hello! LZ4 LZ4 LZ4 LZ4 LZ4.";
const std::vector<std::uint8_t> lz4_block = {0x8E, 0x48, 0x65, 0x6C, 0x6C, 0x6F, 0x2C, 0x20, 0x68,
                                             0x07, 0x00, 0x58, 0x21, 0x20, 0x4C, 0x5A, 0x34, 0x04,
                                             0x00, 0x50, 0x20, 0x4C, 0x5A, 0x34, 0x2E};
// liblz4: linked blocks, block and content checksums, content size.
const std::vector<std::uint8_t> lz4_frame = {
    0x04, 0x22, 0x4D, 0x18, 0x7C, 0x40, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xCF, 0x19, 0x00, 0x00, 0x00,
    0x8E, 0x48, 0x65, 0x6C, 0x6C, 0x6F, 0x2C, 0x20, 0x68, 0x07, 0x00, 0x58, 0x21, 0x20, 0x4C, 0x5A, 0x34, 0x04, 0x00,
    0x50, 0x20, 0x4C, 0x5A, 0x34, 0x2E, 0x9E, 0x5F, 0xCC, 0x83, 0x00, 0x00, 0x00, 0x00, 0xD2, 0x70, 0xC8, 0x4B};

class ChecksumTest : public ::testing::Test {};

TEST_F(ChecksumTest, Adler32Vectors) {
  EXPECT_EQ(reloco::adler32::compute(bytes_of(std::string())), 1U);
  EXPECT_EQ(reloco::adler32::compute(bytes_of(std::string("Wikipedia"))), 0x11E60398U);
  EXPECT_EQ(reloco::adler32::compute(bytes_of(deflate_text)), 0x7CF21538U);
}

TEST_F(ChecksumTest, Adler32IncrementalMatchesOneShotPastTheModuloInterval) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::uint8_t> data(20000);
    for (std::size_t i = 0; i < data.size(); ++i) {
      data[i] = 0xFF; // worst case for the deferred modulo
    }
    const std::uint32_t whole = reloco::adler32::compute(bytes_of(data));
    reloco::adler32 bytewise;
    for (std::uint8_t b : data) {
      bytewise.update_byte(b);
    }
    EXPECT_EQ(bytewise.value(), whole);
    const auto all = bytes_of(data);
    const std::uint32_t first = reloco::adler32::compute(all.first(7000));
    EXPECT_EQ(reloco::adler32::resume(first).update(all.subspan(7000)).value(), whole);
  }
}

TEST_F(ChecksumTest, Xxh32Vectors) {
  EXPECT_EQ(reloco::xxh32(bytes_of(std::string())), 0x02CC5D05U);
  EXPECT_EQ(reloco::xxh32(bytes_of(std::string("abc"))), 0x32D153FFU);
  EXPECT_EQ(reloco::xxh32(bytes_of(lz4_text)), 0x4BC870D2U);
  EXPECT_EQ(reloco::xxh32(bytes_of(lz4_text), 1), 0x6BCD2344U);
}

TEST_F(ChecksumTest, Xxh32StreamingMatchesOneShot) {
  std::string data;
  for (int i = 0; i < 1000; ++i) {
    data += static_cast<char>('a' + i % 26);
  }
  const auto all = bytes_of(data);
  for (std::size_t cut : {0U, 1U, 15U, 16U, 17U, 500U, 999U}) {
    reloco::xxh32_hasher h(7);
    h.write(all.first(cut));
    h.write(all.subspan(cut));
    EXPECT_EQ(h.finish(), reloco::xxh32(all, 7)) << cut;
  }
}

class Base64Test : public ::testing::Test {
protected:
  static std::string encode(const std::string &in, reloco::base64_variant v = reloco::base64_variant::standard) {
    std::string out(reloco::base64_encoded_size(in.size(), v), '?');
    auto n = reloco::base64_encode(bytes_of(in), writable(out), v);
    EXPECT_TRUE(n);
    EXPECT_EQ(n.value(), out.size());
    return out;
  }
  static reloco::result<std::string> decode(const std::string &in,
                                            reloco::base64_variant v = reloco::base64_variant::standard) {
    std::vector<std::byte> out(reloco::base64_decoded_max_size(in.size()));
    auto n = reloco::base64_decode(reloco::string_view(in.data(), in.size()), writable(out), v);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    return text_of(out, n.value());
  }
};

TEST_F(Base64Test, Rfc4648Vectors) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    const std::vector<std::string> plain = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    const std::vector<std::string> padded = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==", "Zm9vYmE=", "Zm9vYmFy"};
    const std::vector<std::string> unpadded = {"", "Zg", "Zm8", "Zm9v", "Zm9vYg", "Zm9vYmE", "Zm9vYmFy"};
    for (std::size_t i = 0; i < 7; ++i) {
      EXPECT_EQ(encode(plain[i]), padded[i]);
      EXPECT_EQ(encode(plain[i], reloco::base64_variant::standard_unpadded), unpadded[i]);
      EXPECT_EQ(decode(padded[i]).value(), plain[i]);
      EXPECT_EQ(decode(unpadded[i], reloco::base64_variant::url_unpadded).value(), plain[i]);
    }
  }
}

TEST_F(Base64Test, UrlAlphabet) {
  const std::string data("\xFB\xFF", 2);
  EXPECT_EQ(encode(data), "+/8=");
  EXPECT_EQ(encode(data, reloco::base64_variant::url), "-_8=");
  EXPECT_EQ(decode("-_8=", reloco::base64_variant::url).value(), data);
  EXPECT_EQ(decode("-_8=").error(), error::invalid_argument);
  EXPECT_EQ(decode("+/8=", reloco::base64_variant::url).error(), error::invalid_argument);
}

TEST_F(Base64Test, DecodingIsStrict) {
  EXPECT_EQ(decode("Zm9v YmFy").error(), error::invalid_argument);  // whitespace
  EXPECT_EQ(decode("Zm9vYmFy\n").error(), error::invalid_argument); // line break
  EXPECT_EQ(decode("Zg=").error(), error::invalid_argument);        // padding missing
  EXPECT_EQ(decode("Zg").error(), error::invalid_argument);         // padding required
  EXPECT_EQ(decode("Z===").error(), error::invalid_argument);       // too much padding
  EXPECT_EQ(decode("Zg==Zg==").error(), error::invalid_argument);   // padding in the middle
  EXPECT_EQ(decode("Zh==").error(), error::invalid_argument);       // nonzero leftover bits
  EXPECT_EQ(decode("Zm9=").error(), error::invalid_argument);       // nonzero leftover bits
  EXPECT_EQ(decode("Zg==", reloco::base64_variant::standard_unpadded).error(), error::invalid_argument);
  EXPECT_EQ(decode("Z", reloco::base64_variant::standard_unpadded).error(), error::invalid_argument);
}

TEST_F(Base64Test, ShortOutputWritesNothing) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::byte> out(2, std::byte{0xAA});
    EXPECT_EQ(reloco::base64_decode("Zm9v", writable(out)).error(), error::capacity_exceeded);
    EXPECT_EQ(out[0], std::byte{0xAA});
    std::string text(3, '?');
    EXPECT_EQ(reloco::base64_encode(bytes_of(std::string("foo")), writable(text)).error(), error::capacity_exceeded);
    EXPECT_EQ(text, "???");
  }
}

TEST_F(Base64Test, RandomRoundTrips) {
  std::mt19937 rng(5);
  for (int t = 0; t < 300; ++t) {
    std::string data(rng() % 100, '\0');
    for (char &c : data) {
      c = static_cast<char>(rng());
    }
    for (auto v : {reloco::base64_variant::standard, reloco::base64_variant::standard_unpadded,
                   reloco::base64_variant::url, reloco::base64_variant::url_unpadded}) {
      EXPECT_EQ(decode(encode(data, v), v).value(), data);
    }
  }
}

class HexTest : public ::testing::Test {};

TEST_F(HexTest, EncodeAndDecode) {
  const std::string data("\xDE\xAD\xBE\xEF\x00\x01", 6);
  std::string out(reloco::hex_encoded_size(data.size()), '?');
  ASSERT_TRUE(reloco::hex_encode(bytes_of(data), writable(out)));
  EXPECT_EQ(out, "deadbeef0001");
  ASSERT_TRUE(reloco::hex_encode(bytes_of(data), writable(out), reloco::hex_case::upper));
  EXPECT_EQ(out, "DEADBEEF0001");
  std::vector<std::byte> back(6);
  auto n = reloco::hex_decode("DeAdBeEf0001", writable(back));
  ASSERT_TRUE(n);
  EXPECT_EQ(text_of(back, n.value()), data);
}

TEST_F(HexTest, RejectsMalformedInput) {
  std::vector<std::byte> out(8);
  EXPECT_EQ(reloco::hex_decode("abc", writable(out)).error(), error::invalid_argument);
  EXPECT_EQ(reloco::hex_decode("0x12", writable(out)).error(), error::invalid_argument);
  EXPECT_EQ(reloco::hex_decode("12 34", writable(out)).error(), error::invalid_argument);
  EXPECT_EQ(reloco::hex_decode("123456789abcdef012", writable(out)).error(), error::capacity_exceeded);
  std::string small(3, '?');
  EXPECT_EQ(reloco::hex_encode(bytes_of(std::string("ab")), writable(small)).error(), error::capacity_exceeded);
}

class InflateTest : public ::testing::Test {
protected:
  reloco::inflate_workspace work{};
  std::vector<std::byte> out = std::vector<std::byte>(256);
};

TEST_F(InflateTest, RawZlibAndGzip) {
  auto raw = reloco::inflate(bytes_of(raw_deflate), writable(out), work);
  ASSERT_TRUE(raw);
  EXPECT_EQ(raw.value().consumed, raw_deflate.size());
  EXPECT_EQ(text_of(out, raw.value().produced), deflate_text);

  auto z = reloco::zlib_decompress(bytes_of(zlib_stream), writable(out), work);
  ASSERT_TRUE(z);
  EXPECT_EQ(z.value().consumed, zlib_stream.size());
  EXPECT_EQ(text_of(out, z.value().produced), deflate_text);

  auto g = reloco::gzip_decompress(bytes_of(gzip_member), writable(out), work);
  ASSERT_TRUE(g);
  EXPECT_EQ(g.value().consumed, gzip_member.size());
  EXPECT_EQ(text_of(out, g.value().produced), deflate_text);
  EXPECT_EQ(reloco::gzip_uncompressed_size(bytes_of(gzip_member)).value(), deflate_text.size());
}

TEST_F(InflateTest, StoredBlocks) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::uint8_t> stored = {0x01, 0x05, 0x00, 0xFA, 0xFF, 'h', 'e', 'l', 'l', 'o'};
    auto r = reloco::inflate(bytes_of(stored), writable(out), work);
    ASSERT_TRUE(r);
    EXPECT_EQ(text_of(out, r.value().produced), "hello");
    stored[3] = 0x00; // NLEN no longer the complement of LEN
    EXPECT_EQ(reloco::inflate(bytes_of(stored), writable(out), work).error(), error::bad_message);
  }
}

TEST_F(InflateTest, TrailingDataIsLeftAlone) {
  std::vector<std::uint8_t> two = gzip_member;
  std::copy(gzip_member.begin(), gzip_member.end(), std::back_inserter(two));
  auto first = reloco::gzip_decompress(bytes_of(two), writable(out), work);
  ASSERT_TRUE(first);
  EXPECT_EQ(first.value().consumed, gzip_member.size());
  auto second = reloco::gzip_decompress(bytes_of(two).subspan(first.value().consumed), writable(out), work);
  ASSERT_TRUE(second);
  EXPECT_EQ(text_of(out, second.value().produced), deflate_text);
}

TEST_F(InflateTest, ChecksumsAreVerified) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    std::vector<std::uint8_t> z = zlib_stream;
    z.back() ^= 1U;
    EXPECT_EQ(reloco::zlib_decompress(bytes_of(z), writable(out), work).error(), error::bad_message);
    std::vector<std::uint8_t> g = gzip_member;
    g[g.size() - 8] ^= 1U; // CRC-32
    EXPECT_EQ(reloco::gzip_decompress(bytes_of(g), writable(out), work).error(), error::bad_message);
    g = gzip_member;
    g[g.size() - 4] ^= 1U; // ISIZE
    EXPECT_EQ(reloco::gzip_decompress(bytes_of(g), writable(out), work).error(), error::bad_message);
  }
}

TEST_F(InflateTest, MalformedInput) {
  for (std::size_t cut = 0; cut < zlib_stream.size(); ++cut) {
    const auto all = bytes_of(zlib_stream);
    EXPECT_EQ(reloco::zlib_decompress(all.first(cut), writable(out), work).error(), error::bad_message) << cut;
  }
  const std::vector<std::uint8_t> reserved_block = {0x07}; // final block of type 3
  EXPECT_EQ(reloco::inflate(bytes_of(reserved_block), writable(out), work).error(), error::bad_message);
  const std::vector<std::uint8_t> bad_header = {0x78, 0x9D}; // check bits wrong
  EXPECT_EQ(reloco::zlib_decompress(bytes_of(bad_header), writable(out), work).error(), error::bad_message);
  const std::vector<std::uint8_t> dictionary = {0x78, 0xBB, 0, 0, 0, 0}; // FDICT set (0x78BB % 31 == 0)
  EXPECT_EQ(reloco::zlib_decompress(bytes_of(dictionary), writable(out), work).error(), error::unsupported_operation);
  EXPECT_EQ(reloco::gzip_uncompressed_size(bytes_of(zlib_stream)).error(), error::bad_message);
}

TEST_F(InflateTest, ShortOutput) {
  std::vector<std::byte> small(10);
  EXPECT_EQ(reloco::zlib_decompress(bytes_of(zlib_stream), writable(small), work).error(), error::capacity_exceeded);
  // What was written is a prefix of the data (up to the last symbol that fit whole).
  EXPECT_EQ(text_of(small, 8), deflate_text.substr(0, 8));
}

class Lz4Test : public ::testing::Test {
protected:
  static inline const test_global<reloco::lz4_compress_state> state{};
  std::vector<std::byte> out = std::vector<std::byte>(4096);
};

TEST_F(Lz4Test, ReferenceBlockAndFrame) {
  auto b = reloco::lz4_decompress_block(bytes_of(lz4_block), writable(out));
  ASSERT_TRUE(b);
  EXPECT_EQ(text_of(out, b.value()), lz4_text);
  auto f = reloco::lz4_decompress_frame(bytes_of(lz4_frame), writable(out));
  ASSERT_TRUE(f);
  EXPECT_EQ(f.value().consumed, lz4_frame.size());
  EXPECT_EQ(text_of(out, f.value().produced), lz4_text);
}

TEST_F(Lz4Test, FrameChecksumsAndHeaderAreVerified) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    for (std::size_t at : {std::size_t{14}, std::size_t{20}, std::size_t{45}, lz4_frame.size() - 1}) {
      std::vector<std::uint8_t> bad = lz4_frame;
      bad[at] ^= 1U; // header checksum, block data, block checksum, content checksum
      EXPECT_EQ(reloco::lz4_decompress_frame(bytes_of(bad), writable(out)).error(), error::bad_message) << at;
    }
    for (std::size_t cut = 0; cut < lz4_frame.size(); ++cut) {
      const auto all = bytes_of(lz4_frame);
      EXPECT_FALSE(reloco::lz4_decompress_frame(all.first(cut), writable(out))) << cut;
    }
  }
}

TEST_F(Lz4Test, LegacyStreamAsLinuxWritesIt) {
  RELOCO_UNSAFE(
      "test code: indexes stay within the sizes the test set up; iterators stay within the containers the test built") {
    // Magic, one block (the reference block above), then the uncompressed size Linux appends.
    std::vector<std::uint8_t> legacy = {0x02, 0x21, 0x4C, 0x18, static_cast<std::uint8_t>(lz4_block.size()), 0, 0, 0};
    std::copy(lz4_block.begin(), lz4_block.end(), std::back_inserter(legacy));
    const std::size_t stream_end = legacy.size();
    for (const std::uint8_t b :
         {static_cast<std::uint8_t>(lz4_text.size()), std::uint8_t{0}, std::uint8_t{0}, std::uint8_t{0}})
      legacy.push_back(b);
    auto r = reloco::lz4_decompress_frame(bytes_of(legacy), writable(out));
    ASSERT_TRUE(r);
    EXPECT_EQ(r.value().consumed, stream_end); // the size word is not part of the stream
    EXPECT_EQ(text_of(out, r.value().produced), lz4_text);

    // Two concatenated streams: the second magic is skipped and both blocks decode.
    std::vector<std::uint8_t> twice(legacy.begin(), legacy.begin() + static_cast<std::ptrdiff_t>(stream_end));
    std::copy(legacy.begin(), legacy.begin() + static_cast<std::ptrdiff_t>(stream_end), std::back_inserter(twice));
    auto both = reloco::lz4_decompress_frame(bytes_of(twice), writable(out));
    ASSERT_TRUE(both);
    EXPECT_EQ(text_of(out, both.value().produced), lz4_text + lz4_text);

    legacy[10] ^= 0xFFU; // corrupt the block
    EXPECT_FALSE(reloco::lz4_decompress_frame(bytes_of(legacy), writable(out)) &&
                 text_of(out, lz4_text.size()) == lz4_text);
  }
}

TEST_F(Lz4Test, SkippableFrameIsConsumed) {
  const std::vector<std::uint8_t> skippable = {0x5A, 0x2A, 0x4D, 0x18, 3, 0, 0, 0, 'x', 'y', 'z', 0xEE};
  auto r = reloco::lz4_decompress_frame(bytes_of(skippable), writable(out));
  ASSERT_TRUE(r);
  EXPECT_EQ(r.value().consumed, 11U);
  EXPECT_EQ(r.value().produced, 0U);
}

TEST_F(Lz4Test, MalformedBlocks) {
  const std::vector<std::uint8_t> zero_offset = {0x14, 'a', 0x00, 0x00, 0x10, 'b'};
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(zero_offset), writable(out)).error(), error::bad_message);
  const std::vector<std::uint8_t> far_offset = {0x14, 'a', 0x05, 0x00, 0x10, 'b'};
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(far_offset), writable(out)).error(), error::bad_message);
  const std::vector<std::uint8_t> ends_on_match = {0x14, 'a', 0x01, 0x00};
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(ends_on_match), writable(out)).error(), error::bad_message);
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(std::vector<std::uint8_t>{}), writable(out)).error(),
            error::bad_message);
  std::vector<std::byte> small(10);
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(lz4_block), writable(small)).error(), error::capacity_exceeded);

  // The last match must be followed by at least five literals, as the reference decoder requires (found by
  // fuzzing against liblz4); a block of literals only may be shorter.
  const std::vector<std::uint8_t> short_tail = {0x14, 'a', 0x01, 0x00, 0x40, 'b', 'c', 'd', 'e'};
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(short_tail), writable(out)).error(), error::bad_message);
  const std::vector<std::uint8_t> five_tail = {0x14, 'a', 0x01, 0x00, 0x50, 'b', 'c', 'd', 'e', 'f'};
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(five_tail), writable(out)).value(), 14U);
  const std::vector<std::uint8_t> literals_only = {0x20, 'h', 'i'};
  EXPECT_EQ(reloco::lz4_decompress_block(bytes_of(literals_only), writable(out)).value(), 2U);
}

TEST_F(Lz4Test, CompressRoundTrips) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up; the test runs on one thread, and its "
                "file-level state is touched only by it") {
    std::mt19937 rng(9);
    for (int t = 0; t < 60; ++t) {
      std::string data(t < 20 ? static_cast<std::size_t>(t) : rng() % 300000, '\0');
      for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] =
            t % 3 == 0 ? static_cast<char>(rng()) : std::string("abcab")[rng() % (1U + static_cast<unsigned>(t) % 5U)];
      }
      std::vector<std::byte> packed(reloco::lz4_compress_bound(data.size()));
      auto n = reloco::lz4_compress_block(bytes_of(data), writable(packed), state.get());
      ASSERT_TRUE(n);
      std::vector<std::byte> back(data.size());
      const reloco::span<const std::byte> block(packed.data(), n.value());
      auto m = reloco::lz4_decompress_block(block, writable(back));
      ASSERT_TRUE(m);
      ASSERT_EQ(text_of(back, m.value()), data);

      reloco::lz4_frame_options options;
      options.block_size = static_cast<reloco::lz4_block_size>(4 + t % 4);
      options.block_checksum = t % 2 == 0;
      options.content_size = t % 3 != 0;
      std::vector<std::byte> frame(reloco::lz4_compress_frame_bound(data.size(), options));
      auto f = reloco::lz4_compress_frame(bytes_of(data), writable(frame), state.get(), options);
      ASSERT_TRUE(f);
      const reloco::span<const std::byte> whole(frame.data(), f.value());
      auto g = reloco::lz4_decompress_frame(whole, writable(back));
      ASSERT_TRUE(g);
      EXPECT_EQ(g.value().consumed, f.value());
      ASSERT_EQ(text_of(back, g.value().produced), data);
    }
  }
}

TEST_F(Lz4Test, CompressionShrinksRedundantData) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    const std::string data(10000, 'z');
    std::vector<std::byte> packed(reloco::lz4_compress_bound(data.size()));
    auto n = reloco::lz4_compress_block(bytes_of(data), writable(packed), state.get());
    ASSERT_TRUE(n);
    EXPECT_LT(n.value(), 100U);
    std::vector<std::byte> tiny(4);
    EXPECT_EQ(reloco::lz4_compress_block(bytes_of(data), writable(tiny), state.get()).error(),
              error::capacity_exceeded);
  }
}

} // namespace
