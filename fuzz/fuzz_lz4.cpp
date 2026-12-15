// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// lz4.hpp: block and frame decoding of untrusted input, and compression round trips.
//
// Input: [mode] [output size, 2 bytes LE] [options] payload.
//   mode % 4 == 0: decode the payload as one block. With liblz4 (RELOCO_FUZZ_HAVE_LZ4), LZ4_decompress_safe must
//     agree.
//   mode % 4 == 1: decode the payload as a frame (or legacy stream, or skippable frame).
//   mode % 4 == 2: compress the payload into a block and decode it back; liblz4 must decode reloco's block, and
//     reloco must decode liblz4's.
//   mode % 4 == 3: compress the payload into a frame with the options byte and decode it back; liblz4 must decode
//     reloco's frame.
// Decoding also checks that a successful result needs exactly `produced` bytes of output.

#include "fuzz_common.hpp"

#include <reloco/lz4.hpp>

#if defined(RELOCO_FUZZ_HAVE_LZ4)
#include <lz4.h>
#include <lz4frame.h>
#endif

namespace {

using reloco::error;
using reloco_fuzz::buffer;
using reloco_fuzz::input;

reloco::lz4_compress_state state;

void check_block_decode(reloco::span<const std::byte> in, std::size_t out_size) {
  std::vector<std::byte> out = buffer(out_size);
  const auto r = reloco::lz4_decompress_block(in, reloco_fuzz::out_span(out));
  if (r) {
    RELOCO_FUZZ_CHECK(*r <= out_size);
    std::vector<std::byte> exact = buffer(*r);
    const auto again = reloco::lz4_decompress_block(in, reloco_fuzz::out_span(exact));
    RELOCO_FUZZ_CHECK(again.has_value() && *again == *r);
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(exact.data(), out.data(), *r));
    if (*r > 0) {
      std::vector<std::byte> short_out = buffer(*r - 1);
      const auto too_small = reloco::lz4_decompress_block(in, reloco_fuzz::out_span(short_out));
      RELOCO_FUZZ_CHECK(!too_small.has_value() && too_small.error() == error::capacity_exceeded);
    }
  } else {
    RELOCO_FUZZ_CHECK(r.error() == error::bad_message || r.error() == error::capacity_exceeded);
  }
#if defined(RELOCO_FUZZ_HAVE_LZ4)
  // With no room at all, LZ4_decompress_safe accepts only the one-byte block 00, while for any other size it ignores
  // the match-length bits of the final token as reloco does: nothing to compare.
  if (out_size == 0) {
    return;
  }
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  std::vector<std::byte> theirs(out_size);
  const int n = LZ4_decompress_safe(reinterpret_cast<const char *>(in.data()), reinterpret_cast<char *>(theirs.data()),
                                    static_cast<int>(in.size()), static_cast<int>(out_size));
  RELOCO_END_UNSAFE_BUFFER_USAGE
  // Only one direction: reloco is stricter than LZ4_decompress_safe, which accepts a match offset of 0 (invalid in
  // the block format: it copies whatever the output buffer held).
  if (r) {
    RELOCO_FUZZ_CHECK(n >= 0 && static_cast<std::size_t>(n) == *r);
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(theirs.data(), out.data(), *r));
  }
#endif
}

void check_frame_decode(reloco::span<const std::byte> in, std::size_t out_size) {
  std::vector<std::byte> out = buffer(out_size);
  const auto r = reloco::lz4_decompress_frame(in, reloco_fuzz::out_span(out));
  if (!r) {
    RELOCO_FUZZ_CHECK(r.error() == error::bad_message || r.error() == error::capacity_exceeded ||
                      r.error() == error::unsupported_operation);
    return;
  }
  RELOCO_FUZZ_CHECK(r->consumed <= in.size());
  RELOCO_FUZZ_CHECK(r->produced <= out_size);
  std::vector<std::byte> exact = buffer(r->produced);
  const auto again = reloco::lz4_decompress_frame(in, reloco_fuzz::out_span(exact));
  RELOCO_FUZZ_CHECK(again.has_value());
  RELOCO_FUZZ_CHECK(again->consumed == r->consumed && again->produced == r->produced);
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(exact.data(), out.data(), r->produced));
}

void block_round_trip(reloco::span<const std::byte> plain) {
  std::vector<std::byte> packed = buffer(reloco::lz4_compress_bound(plain.size()));
  const auto n = reloco::lz4_compress_block(plain, reloco_fuzz::out_span(packed), state);
  RELOCO_FUZZ_CHECK(n.has_value());
  RELOCO_FUZZ_CHECK(*n <= packed.size());

  std::vector<std::byte> out = buffer(plain.size());
  const auto back = reloco::lz4_decompress_block(reloco_fuzz::in_span(packed, *n), reloco_fuzz::out_span(out));
  RELOCO_FUZZ_CHECK(back.has_value() && *back == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(out.data(), plain.data(), plain.size()));

  // Too little room: a clean capacity error, never a write past the buffer.
  if (*n > 0) {
    std::vector<std::byte> short_out = buffer(*n - 1);
    const auto too_small = reloco::lz4_compress_block(plain, reloco_fuzz::out_span(short_out), state);
    RELOCO_FUZZ_CHECK(!too_small.has_value() && too_small.error() == error::capacity_exceeded);
  }

#if defined(RELOCO_FUZZ_HAVE_LZ4)
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  std::vector<std::byte> theirs(plain.size());
  const int m = LZ4_decompress_safe(reinterpret_cast<const char *>(packed.data()),
                                    reinterpret_cast<char *>(theirs.data()), static_cast<int>(*n),
                                    static_cast<int>(theirs.size()));
  RELOCO_FUZZ_CHECK(m >= 0 && static_cast<std::size_t>(m) == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(theirs.data(), plain.data(), plain.size()));

  std::vector<std::byte> their_packed(static_cast<std::size_t>(LZ4_compressBound(static_cast<int>(plain.size()))));
  const int k = LZ4_compress_default(reinterpret_cast<const char *>(plain.data()),
                                     reinterpret_cast<char *>(their_packed.data()), static_cast<int>(plain.size()),
                                     static_cast<int>(their_packed.size()));
  RELOCO_FUZZ_CHECK(k > 0 || plain.size() == 0);
  RELOCO_END_UNSAFE_BUFFER_USAGE
  if (k > 0) {
    std::vector<std::byte> mine = buffer(plain.size());
    const auto d = reloco::lz4_decompress_block(reloco_fuzz::in_span(their_packed, static_cast<std::size_t>(k)),
                                                reloco_fuzz::out_span(mine));
    RELOCO_FUZZ_CHECK(d.has_value() && *d == plain.size());
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(mine.data(), plain.data(), plain.size()));
  }
#endif
}

void frame_round_trip(std::uint8_t flags, reloco::span<const std::byte> plain) {
  reloco::lz4_frame_options options;
  options.block_size = static_cast<reloco::lz4_block_size>(4 + (flags & 3U));
  options.content_checksum = (flags & 4U) != 0;
  options.block_checksum = (flags & 8U) != 0;
  options.content_size = (flags & 16U) != 0;

  std::vector<std::byte> packed = buffer(reloco::lz4_compress_frame_bound(plain.size(), options));
  const auto n = reloco::lz4_compress_frame(plain, reloco_fuzz::out_span(packed), state, options);
  RELOCO_FUZZ_CHECK(n.has_value());
  RELOCO_FUZZ_CHECK(*n <= packed.size());

  std::vector<std::byte> out = buffer(plain.size());
  const auto back = reloco::lz4_decompress_frame(reloco_fuzz::in_span(packed, *n), reloco_fuzz::out_span(out));
  RELOCO_FUZZ_CHECK(back.has_value());
  RELOCO_FUZZ_CHECK(back->consumed == *n && back->produced == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(out.data(), plain.data(), plain.size()));

#if defined(RELOCO_FUZZ_HAVE_LZ4)
  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
  LZ4F_dctx *ctx = nullptr;
  RELOCO_FUZZ_CHECK(!LZ4F_isError(LZ4F_createDecompressionContext(&ctx, LZ4F_VERSION)));
  std::vector<std::byte> theirs(plain.size() + 1);
  std::size_t written = 0;
  std::size_t read = 0;
  std::size_t hint = 1;
  while (hint != 0 && read < *n) {
    std::size_t out_room = theirs.size() - written;
    std::size_t in_room = *n - read;
    hint = LZ4F_decompress(ctx, theirs.data() + written, &out_room, packed.data() + read, &in_room, nullptr);
    RELOCO_FUZZ_CHECK(!LZ4F_isError(hint));
    written += out_room;
    read += in_room;
    if (out_room == 0 && in_room == 0) {
      break;
    }
  }
  LZ4F_freeDecompressionContext(ctx);
  RELOCO_END_UNSAFE_BUFFER_USAGE
  RELOCO_FUZZ_CHECK(hint == 0);
  RELOCO_FUZZ_CHECK(read == *n && written == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(theirs.data(), plain.data(), plain.size()));
#endif
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const std::uint8_t mode = in.take_byte() % 4;
  const std::size_t out_size = in.take_u16();
  const std::uint8_t flags = in.take_byte();
  switch (mode) {
  case 0:
    check_block_decode(in.bytes(), out_size);
    break;
  case 1:
    check_frame_decode(in.bytes(), out_size);
    break;
  case 2:
    block_round_trip(in.bytes());
    break;
  default:
    frame_round_trip(flags, in.bytes());
    break;
  }
  return 0;
}
