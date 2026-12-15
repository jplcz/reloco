// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// inflate.hpp: raw DEFLATE, zlib and gzip decoding of untrusted input.
//
// Input: [mode] [output size, 2 bytes LE] payload.
//   mode % 4 == 0/1/2: decode the payload as raw DEFLATE / zlib / gzip into a buffer of the given size.
//     Checked: the results stay in bounds, the error is one the API documents, a successful decode needs exactly
//     `produced` bytes of output (one byte less is `capacity_exceeded`), and, with zlib available
//     (RELOCO_FUZZ_HAVE_ZLIB), reloco and zlib agree on the result.
//   mode % 4 == 3: with zlib, compress the payload with zlib (the next control bytes pick the container, level,
//     strategy, window and memory level) and check that reloco decodes it back exactly. Without zlib:
//     `gzip_uncompressed_size` on the payload.

#include "fuzz_common.hpp"

#include <reloco/inflate.hpp>

#if defined(RELOCO_FUZZ_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace {

using reloco::error;
using reloco_fuzz::buffer;
using reloco_fuzz::input;

enum class container : std::uint8_t { raw, zlib, gzip };

reloco::inflate_workspace work;

reloco::result<reloco::inflate_result> decode(container c, reloco::span<const std::byte> in,
                                              reloco::span<std::byte> out) noexcept {
  switch (c) {
  case container::raw:
    return reloco::inflate(in, out, work);
  case container::zlib:
    return reloco::zlib_decompress(in, out, work);
  case container::gzip:
    break;
  }
  return reloco::gzip_decompress(in, out, work);
}

#if defined(RELOCO_FUZZ_HAVE_ZLIB)

RELOCO_BEGIN_UNSAFE_BUFFER_USAGE

int window_bits(container c, int bits) noexcept {
  switch (c) {
  case container::raw:
    return -bits;
  case container::zlib:
    return bits;
  case container::gzip:
    break;
  }
  return bits + 16;
}

/** @brief What zlib makes of the same input: its return code, and on Z_STREAM_END the sizes. */
struct zlib_outcome {
  int code = Z_OK;
  std::size_t consumed = 0;
  std::size_t produced = 0;
};

zlib_outcome zlib_decode(container c, reloco::span<const std::byte> in, std::vector<std::byte> &out,
                         std::size_t out_size) {
  z_stream s{};
  zlib_outcome o;
  if (inflateInit2(&s, window_bits(c, 15)) != Z_OK) {
    o.code = Z_MEM_ERROR;
    return o;
  }
  // zlib's API is not const-correct; it never writes the input.
  s.next_in = reinterpret_cast<Bytef *>(const_cast<std::byte *>(in.data()));
  s.avail_in = static_cast<uInt>(in.size());
  s.next_out = reinterpret_cast<Bytef *>(out.data());
  s.avail_out = static_cast<uInt>(out_size);
  o.code = ::inflate(&s, Z_FINISH);
  o.consumed = in.size() - s.avail_in;
  o.produced = out_size - s.avail_out;
  inflateEnd(&s);
  return o;
}

void compare_with_zlib(container c, reloco::span<const std::byte> in, std::size_t out_size,
                       const reloco::result<reloco::inflate_result> &mine, const std::vector<std::byte> &my_out) {
  // One spare byte keeps next_out non-null for an empty buffer (zlib refuses a null one with Z_STREAM_ERROR); zlib
  // is told only out_size.
  std::vector<std::byte> theirs(out_size + 1);
  const zlib_outcome z = zlib_decode(c, in, theirs, out_size);
  if (mine) {
    // reloco decoded the whole stream into out_size bytes, so zlib must too.
    RELOCO_FUZZ_CHECK(z.code == Z_STREAM_END);
    RELOCO_FUZZ_CHECK(z.produced == mine->produced);
    RELOCO_FUZZ_CHECK(z.consumed == mine->consumed);
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(theirs.data(), my_out.data(), z.produced));
    return;
  }
  if (z.code == Z_STREAM_END) {
    // zlib decoded it into the same space; reloco may only refuse a preset dictionary, which zlib reports as
    // Z_NEED_DICT, never Z_STREAM_END.
    RELOCO_FUZZ_CHECK(mine.error() != error::bad_message);
    RELOCO_FUZZ_CHECK(mine.error() != error::capacity_exceeded);
  }
}

/** @brief zlib compresses the payload; reloco must decode it back exactly. */
void round_trip(input &in) {
  const auto c = static_cast<container>(in.take_byte() % 3);
  const int level = in.take_byte() % 10;
  const int strategy = in.take_byte() % 5; // Z_DEFAULT_STRATEGY .. Z_FIXED
  const int bits = 9 + in.take_byte() % 7; // 9..15
  const int mem_level = 1 + in.take_byte() % 9;
  const reloco::span<const std::byte> plain = in.bytes();

  z_stream s{};
  if (deflateInit2(&s, level, Z_DEFLATED, window_bits(c, bits), mem_level, strategy) != Z_OK) {
    return;
  }
  std::vector<std::byte> packed(deflateBound(&s, static_cast<uLong>(plain.size())) + 64);
  s.next_in = reinterpret_cast<Bytef *>(const_cast<std::byte *>(plain.data()));
  s.avail_in = static_cast<uInt>(plain.size());
  s.next_out = reinterpret_cast<Bytef *>(packed.data());
  s.avail_out = static_cast<uInt>(packed.size());
  const int code = deflate(&s, Z_FINISH);
  const std::size_t packed_size = packed.size() - s.avail_out;
  deflateEnd(&s);
  RELOCO_FUZZ_CHECK(code == Z_STREAM_END);

  std::vector<std::byte> out = buffer(plain.size());
  const auto r = decode(c, reloco_fuzz::in_span(packed, packed_size), reloco_fuzz::out_span(out));
  RELOCO_FUZZ_CHECK(r.has_value());
  RELOCO_FUZZ_CHECK(r->consumed == packed_size);
  RELOCO_FUZZ_CHECK(r->produced == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(out.data(), plain.data(), plain.size()));
}

RELOCO_END_UNSAFE_BUFFER_USAGE

#endif

void check_decode(container c, reloco::span<const std::byte> in, std::size_t out_size) {
  std::vector<std::byte> out = buffer(out_size);
  const auto r = decode(c, in, reloco_fuzz::out_span(out));
  if (r) {
    RELOCO_FUZZ_CHECK(r->consumed <= in.size());
    RELOCO_FUZZ_CHECK(r->produced <= out_size);

    // The documented contract: the whole output must fit, and nothing more is needed.
    std::vector<std::byte> exact = buffer(r->produced);
    const auto again = decode(c, in, reloco_fuzz::out_span(exact));
    RELOCO_FUZZ_CHECK(again.has_value());
    RELOCO_FUZZ_CHECK(again->consumed == r->consumed);
    RELOCO_FUZZ_CHECK(again->produced == r->produced);
    RELOCO_FUZZ_CHECK(reloco_fuzz::same(exact.data(), out.data(), r->produced));
    if (r->produced > 0) {
      std::vector<std::byte> short_out = buffer(r->produced - 1);
      const auto too_small = decode(c, in, reloco_fuzz::out_span(short_out));
      RELOCO_FUZZ_CHECK(!too_small.has_value());
      RELOCO_FUZZ_CHECK(too_small.error() == error::capacity_exceeded);
    }
  } else {
    RELOCO_FUZZ_CHECK(r.error() == error::bad_message || r.error() == error::capacity_exceeded ||
                      (c == container::zlib && r.error() == error::unsupported_operation));
  }
#if defined(RELOCO_FUZZ_HAVE_ZLIB)
  compare_with_zlib(c, in, out_size, r, out);
#endif
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const std::uint8_t mode = in.take_byte() % 4;
  const std::size_t out_size = in.take_u16();
  if (mode == 3) {
#if defined(RELOCO_FUZZ_HAVE_ZLIB)
    round_trip(in);
#else
    const auto n = reloco::gzip_uncompressed_size(in.bytes());
    RELOCO_FUZZ_CHECK(n.has_value() || n.error() == error::bad_message);
#endif
    return 0;
  }
  check_decode(static_cast<container>(mode), in.bytes(), out_size);
  return 0;
}
