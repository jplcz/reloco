// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// inflate.hpp and lz4.hpp against the reference libraries, in both directions where reloco can compress. Built only
// when CMake finds zlib (RELOCO_TEST_HAVE_ZLIB) and/or liblz4 (RELOCO_TEST_HAVE_LZ4).

#include "test_global.hpp"

#include "reloco/lifetime.hpp"
#include <array>
#include <gtest/gtest.h>
#include <reloco/deflate.hpp>
#include <reloco/inflate.hpp>
#include <reloco/lz4.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <random>
#include <vector>

#if defined(RELOCO_TEST_HAVE_ZLIB)
#include <zlib.h>
#endif
#if defined(RELOCO_TEST_HAVE_LZ4)
#include <lz4.h>
#include <lz4frame.h>
#endif

namespace {

using buffer = std::vector<unsigned char>;

reloco::span<const std::byte> in_span(const buffer &b RELOCO_LIFETIMEBOUND, std::size_t n) {
  RELOCO_UNSAFE("test code: casts recover the type the test stored") {
    return {reinterpret_cast<const std::byte *>(b.data()), n};
  }
}
reloco::span<std::byte> out_span(buffer &b RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("test code: casts recover the type the test stored") {
    return {reinterpret_cast<std::byte *>(b.data()), b.size()};
  }
}

bool same(const buffer &a, const buffer &b, std::size_t n) {
  RELOCO_UNSAFE("Unsafe-buffer region: the reference libraries take raw pointers.") {
    return n == 0 || std::memcmp(a.data(), b.data(), n) == 0;
  }
}

/** @brief Test inputs from random to highly redundant. */
buffer sample(std::mt19937 &rng, int t, std::size_t n) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    buffer d(n);
    for (std::size_t i = 0; i < n; ++i) {
      switch (t % 4) {
      case 0:
        d[i] = static_cast<unsigned char>(rng());
        break;
        RELOCO_UNSAFE("Unsafe-buffer region: the reference libraries take raw pointers.") {
        case 1:
          d[i] = static_cast<unsigned char>("abcdefgh"[rng() % (1U + static_cast<unsigned>(t) % 8U)]);
        }
        break;
      case 2:
        d[i] = static_cast<unsigned char>(i / 300);
        break;
      default:
        d[i] = rng() % 10 == 0 ? static_cast<unsigned char>(rng()) : static_cast<unsigned char>('x');
        break;
      }
    }
    return d;
  }
}

class CodecInteropTest : public ::testing::Test {};

#if defined(RELOCO_TEST_HAVE_ZLIB)
buffer deflate_with(const buffer &in, int level, int window_bits, int strategy) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; casts recover the type the "
                "test stored; pointer fields are set to live objects the test made") {
    z_stream z{};
    EXPECT_EQ(deflateInit2(&z, level, Z_DEFLATED, window_bits, 8, strategy), Z_OK);
    buffer out(deflateBound(&z, static_cast<uLong>(in.size())) + 64);
    z.next_in = const_cast<unsigned char *>(in.data());
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = out.data();
    z.avail_out = static_cast<uInt>(out.size());
    EXPECT_EQ(deflate(&z, Z_FINISH), Z_STREAM_END);
    const uLong written = z.total_out;
    deflateEnd(&z); // done with the stream before `out` changes under its next_out
    out.resize(written);
    return out;
  }
}

TEST_F(CodecInteropTest, InflateReadsEverythingZlibWrites) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    static const test_global<reloco::inflate_workspace> work{};
    std::mt19937 rng(1);
    for (int t = 0; t < 60; ++t) {
      const std::size_t n = t % 7 == 0 ? rng() % 200000 : rng() % 5000;
      const buffer data = sample(rng, t, n);
      for (int level : {0, 1, 6, 9}) {
        for (int strategy : {Z_DEFAULT_STRATEGY, Z_FIXED, Z_HUFFMAN_ONLY, Z_RLE, Z_FILTERED}) {
          for (int window_bits : {-15, -9, 15, 31}) {
            const buffer packed = deflate_with(data, level, window_bits, strategy);
            buffer out(n);
            auto r = window_bits < 0 ? reloco::inflate(in_span(packed, packed.size()), out_span(out), work.get())
                     : window_bits < 16
                         ? reloco::zlib_decompress(in_span(packed, packed.size()), out_span(out), work.get())
                         : reloco::gzip_decompress(in_span(packed, packed.size()), out_span(out), work.get());
            ASSERT_TRUE(r) << "t=" << t << " level=" << level << " strategy=" << strategy << " wbits=" << window_bits;
            ASSERT_EQ(r.value().produced, n);
            ASSERT_EQ(r.value().consumed, packed.size());
            ASSERT_TRUE(same(out, data, n));
          }
        }
      }
    }
  }
}

TEST_F(CodecInteropTest, ZlibReadsEverythingDeflateWrites) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; the workspaces are used by "
                "this test's one thread") {
    static const test_global<reloco::deflate_workspace> large{};
    static const test_global<reloco::basic_deflate_workspace<9>> small{};
    std::mt19937 rng(2);
    for (int t = 0; t < 200; ++t) {
      const std::size_t n = t % 7 == 0 ? rng() % 200000 : rng() % 5000;
      const buffer data = sample(rng, t, n);
      for (const auto level :
           {reloco::deflate_level::fastest, reloco::deflate_level::balanced, reloco::deflate_level::smallest}) {
        for (const int kind : {0, 1, 2, 3}) {
          buffer packed(reloco::deflate_bound(n) + 1);
          const auto in = in_span(data, n);
          const auto size = kind == 0   ? reloco::deflate(in, out_span(packed), large.get(), level)
                            : kind == 1 ? reloco::zlib_compress(in, out_span(packed), large.get(), level)
                            : kind == 2 ? reloco::gzip_compress(in, out_span(packed), large.get(), level)
                                        : reloco::zlib_compress(in, out_span(packed), small.get(), level);
          ASSERT_TRUE(size);
          buffer out(n + 1);
          z_stream z{};
          ASSERT_EQ(inflateInit2(&z, kind == 0 ? -15 : kind == 1 ? 15 : kind == 2 ? 31 : 9), Z_OK);
          z.next_in = packed.data();
          z.avail_in = static_cast<uInt>(*size);
          z.next_out = out.data();
          z.avail_out = static_cast<uInt>(out.size());
          const int r = inflate(&z, Z_FINISH);
          const uLong written = z.total_out;
          const uInt left = z.avail_in;
          inflateEnd(&z);
          ASSERT_EQ(r, Z_STREAM_END) << "t=" << t << " kind=" << kind;
          ASSERT_EQ(written, n);
          ASSERT_EQ(left, 0U);
          ASSERT_TRUE(same(out, data, n));
        }
      }
    }
  }
}

TEST_F(CodecInteropTest, InflateRejectsCorruptStreamsSafely) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; indexes stay within the "
                "sizes the test set up; iterators stay within the containers the test built; the test runs on one "
                "thread, and its file-level state is touched only by it") {
    static const test_global<reloco::inflate_workspace> work{};
    std::mt19937 rng(7);
    const buffer data = sample(rng, 1, 100000);
    buffer packed(compressBound(static_cast<uLong>(data.size())));
    uLongf packed_size = static_cast<uLongf>(packed.size());
    ASSERT_EQ(compress2(packed.data(), &packed_size, data.data(), static_cast<uLong>(data.size()), 9), Z_OK);
    buffer out(data.size());
    for (int t = 0; t < 5000; ++t) {
      buffer bad(packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(packed_size));
      bad[rng() % bad.size()] ^= static_cast<unsigned char>(1U << (rng() % 8));
      // Same verdict and output as zlib itself, and never a read or write out of bounds. (Both accept the odd stream:
      // flips in the padding after the last block, and Adler-32 collisions, common with a two-letter alphabet.)
      auto r = reloco::zlib_decompress(in_span(bad, bad.size()), out_span(out), work.get());
      buffer expected(data.size());
      uLongf expected_size = static_cast<uLongf>(expected.size());
      const bool zlib_ok =
          uncompress(expected.data(), &expected_size, bad.data(), static_cast<uLong>(bad.size())) == Z_OK;
      ASSERT_EQ(r.has_value(), zlib_ok) << "flip in iteration " << t;
      if (r) {
        ASSERT_EQ(r.value().produced, expected_size);
        ASSERT_TRUE(same(out, expected, expected_size));
      }
    }
  }
}
#endif

#if defined(RELOCO_TEST_HAVE_LZ4)
TEST_F(CodecInteropTest, Lz4BlocksBothWays) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; casts recover the type the "
                "test stored; the test runs on one thread, and its file-level state is touched only by it") {
    static const test_global<reloco::lz4_compress_state> state{};
    std::mt19937 rng(3);
    for (int t = 0; t < 200; ++t) {
      const std::size_t n = t < 20 ? static_cast<std::size_t>(t) : t % 9 == 0 ? rng() % 1000000 : rng() % 70000;
      const buffer data = sample(rng, t, n);

      buffer ref(static_cast<std::size_t>(LZ4_compressBound(static_cast<int>(n))) + 1);
      const int ref_size =
          LZ4_compress_default(reinterpret_cast<const char *>(data.data()), reinterpret_cast<char *>(ref.data()),
                               static_cast<int>(n), static_cast<int>(ref.size()));
      buffer out(n);
      auto ours = reloco::lz4_decompress_block(in_span(ref, static_cast<std::size_t>(ref_size)), out_span(out));
      ASSERT_TRUE(ours) << t;
      ASSERT_EQ(ours.value(), n);
      ASSERT_TRUE(same(out, data, n));

      buffer packed(reloco::lz4_compress_bound(n));
      auto written = reloco::lz4_compress_block(in_span(data, n), out_span(packed), state.get());
      ASSERT_TRUE(written);
      buffer back(n + 1);
      const int back_size =
          LZ4_decompress_safe(reinterpret_cast<const char *>(packed.data()), reinterpret_cast<char *>(back.data()),
                              static_cast<int>(written.value()), static_cast<int>(n));
      ASSERT_EQ(back_size, static_cast<int>(n)) << t;
      ASSERT_TRUE(same(back, data, n));
    }
  }
}

TEST_F(CodecInteropTest, Lz4FramesBothWays) {
  RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; the test runs on one "
                "thread, and its file-level state is touched only by it") {
    static const test_global<reloco::lz4_compress_state> state{};
    std::mt19937 rng(4);
    for (int t = 0; t < 120; ++t) {
      const std::size_t n = t % 9 == 0 ? rng() % 3000000 : rng() % 70000;
      const buffer data = sample(rng, t, n);

      LZ4F_preferences_t prefs{};
      prefs.frameInfo.blockMode = (t & 1) != 0 ? LZ4F_blockLinked : LZ4F_blockIndependent;
      prefs.frameInfo.contentChecksumFlag = (t & 2) != 0 ? LZ4F_contentChecksumEnabled : LZ4F_noContentChecksum;
      prefs.frameInfo.blockChecksumFlag = (t & 4) != 0 ? LZ4F_blockChecksumEnabled : LZ4F_noBlockChecksum;
      prefs.frameInfo.contentSize = (t & 8) != 0 ? n : 0;
      constexpr std::array<LZ4F_blockSizeID_t, 4> block_sizes{LZ4F_max64KB, LZ4F_max256KB, LZ4F_max1MB, LZ4F_max4MB};
      prefs.frameInfo.blockSizeID = block_sizes.at(static_cast<std::size_t>((t / 16) % 4));
      prefs.compressionLevel = (t % 3) * 4;
      buffer ref(LZ4F_compressFrameBound(n, &prefs));
      const std::size_t ref_size = LZ4F_compressFrame(ref.data(), ref.size(), data.data(), n, &prefs);
      ASSERT_FALSE(LZ4F_isError(ref_size));
      buffer out(n);
      auto ours = reloco::lz4_decompress_frame(in_span(ref, ref_size), out_span(out));
      ASSERT_TRUE(ours) << t;
      ASSERT_EQ(ours.value().produced, n);
      ASSERT_EQ(ours.value().consumed, ref_size);
      ASSERT_TRUE(same(out, data, n));

      reloco::lz4_frame_options options;
      options.block_size = static_cast<reloco::lz4_block_size>(4 + t % 4);
      options.block_checksum = (t & 1) != 0;
      options.content_checksum = (t & 2) != 0;
      options.content_size = (t & 4) != 0;
      buffer frame(reloco::lz4_compress_frame_bound(n, options));
      auto written = reloco::lz4_compress_frame(in_span(data, n), out_span(frame), state.get(), options);
      ASSERT_TRUE(written);
      LZ4F_dctx *dctx = nullptr;
      ASSERT_FALSE(LZ4F_isError(LZ4F_createDecompressionContext(&dctx, LZ4F_VERSION)));
      buffer back(n + 16);
      std::size_t back_size = back.size();
      std::size_t consumed = written.value();
      const std::size_t status = LZ4F_decompress(dctx, back.data(), &back_size, frame.data(), &consumed, nullptr);
      LZ4F_freeDecompressionContext(dctx);
      ASSERT_EQ(status, 0U) << t;
      ASSERT_EQ(back_size, n);
      ASSERT_EQ(consumed, written.value());
      ASSERT_TRUE(same(back, data, n));
    }
  }
}

TEST_F(CodecInteropTest, Lz4LegacyStreamOfLiblz4Blocks) {
  // `lz4 -l` layout: magic, then [size][block] per 8 MiB chunk; Linux appends the uncompressed size.
  std::mt19937 rng(11);
  const std::size_t n = (std::size_t{8} << 20U) * 2 + 12345;
  const buffer data = sample(rng, 3, n);
  buffer stream = {0x02, 0x21, 0x4C, 0x18};
  for (std::size_t at = 0; at < n; at += std::size_t{8} << 20U) {
    const std::size_t chunk = n - at < (std::size_t{8} << 20U) ? n - at : std::size_t{8} << 20U;
    buffer block(static_cast<std::size_t>(LZ4_compressBound(static_cast<int>(chunk))));
    RELOCO_UNSAFE("Unsafe-buffer region: the reference libraries take raw pointers.") {
      const int size =
          LZ4_compress_default(reinterpret_cast<const char *>(data.data() + at), reinterpret_cast<char *>(block.data()),
                               static_cast<int>(chunk), static_cast<int>(block.size()));
      ASSERT_GT(size, 0);
      for (unsigned b = 0; b < 4; ++b) {
        stream.push_back(static_cast<unsigned char>(static_cast<unsigned>(size) >> (8U * b)));
      }
      std::copy(block.begin(), block.begin() + size, std::back_inserter(stream));
    }
  }
  const std::size_t stream_size = stream.size();
  for (unsigned b = 0; b < 4; ++b) {
    stream.push_back(static_cast<unsigned char>(n >> (8U * b)));
  }
  buffer out(n);
  auto r = reloco::lz4_decompress_frame(in_span(stream, stream.size()), out_span(out));
  ASSERT_TRUE(r);
  EXPECT_EQ(r.value().consumed, stream_size);
  ASSERT_EQ(r.value().produced, n);
  ASSERT_TRUE(same(out, data, n));
}
#endif

#if defined(RELOCO_TEST_HAVE_ZLIB)
TEST_F(CodecInteropTest, Messages) { // as WebSocket sends them: a sync flush without its last four bytes
  const auto packer = std::make_unique<reloco::deflate_workspace>();
  const auto unpacker = std::make_unique<reloco::inflate_workspace>();
  std::mt19937 rng(17);
  for (int t = 0; t < 200; ++t) {
    RELOCO_UNSAFE("test code: buffers passed to C functions are live and sized for the call; pointer fields are set to "
                  "live objects the test made") {
      const std::size_t n = t == 0 ? 0 : rng() % 100'000U;
      const buffer in = sample(rng, t, n);
      buffer packed(reloco::deflate_bound(n) + 16U);
      const auto size = reloco::deflate_message(in_span(in, n), out_span(packed), *packer);
      ASSERT_TRUE(size);
      const buffer tail{0x00, 0x00, 0xFF, 0xFF};
      std::copy(tail.begin(), tail.end(), packed.begin() + static_cast<std::ptrdiff_t>(*size));
      buffer back(n + 1U);
      z_stream z{};
      ASSERT_EQ(inflateInit2(&z, -15), Z_OK);
      z.next_in = packed.data();
      z.avail_in = static_cast<uInt>(*size + 4U);
      z.next_out = back.data();
      z.avail_out = static_cast<uInt>(back.size());
      EXPECT_EQ(inflate(&z, Z_SYNC_FLUSH), Z_OK);
      EXPECT_EQ(z.avail_in, 0U);
      EXPECT_EQ(z.total_out, n);
      EXPECT_TRUE(same(in, back, n));
      inflateEnd(&z);

      z = {};
      ASSERT_EQ(deflateInit2(&z, 1 + t % 9, Z_DEFLATED, -15, 8, t % 5), Z_OK);
      buffer theirs(deflateBound(&z, static_cast<uLong>(n)) + 64U);
      z.next_in = const_cast<unsigned char *>(in.data());
      z.avail_in = static_cast<uInt>(n);
      z.next_out = theirs.data();
      z.avail_out = static_cast<uInt>(theirs.size());
      EXPECT_EQ(deflate(&z, Z_SYNC_FLUSH), Z_OK);
      const std::size_t made = z.total_out;
      deflateEnd(&z);
      ASSERT_GE(made, 5U);
      const auto got = reloco::inflate_message(in_span(theirs, made - 4U), out_span(back), *unpacker);
      ASSERT_TRUE(got);
      EXPECT_EQ(*got, n);
      EXPECT_TRUE(same(in, back, n));
    }
  }
}
#endif

} // namespace
