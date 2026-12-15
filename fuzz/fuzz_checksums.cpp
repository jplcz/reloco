// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// crc.hpp, adler32.hpp, xxhash.hpp and siphash.hpp: incremental hashing over fuzzer-chosen piece boundaries, and
// agreement with reference implementations.
//
// Input: [seed, 8 bytes] [piece count N] [N piece sizes] payload. The payload is fed in pieces of the given sizes
// (the rest in one final piece). Checked, for every algorithm: hashing in pieces gives the one-shot result; for the
// CRCs and Adler-32, the bitwise and table CRC engines agree, and `resume(value of a prefix)` continued with the rest
// gives the whole value. Against references: zlib's crc32 and adler32 (RELOCO_FUZZ_HAVE_ZLIB), libxxhash's XXH32 and
// XXH64 (RELOCO_FUZZ_HAVE_XXHASH), and the SipHash paper's reference algorithm, written out below.

#include "fuzz_common.hpp"

#include <reloco/adler32.hpp>
#include <reloco/crc.hpp>
#include <reloco/siphash.hpp>
#include <reloco/xxhash.hpp>

#include <algorithm>

#if defined(RELOCO_FUZZ_HAVE_ZLIB)
#include <zlib.h>
#endif
#if defined(RELOCO_FUZZ_HAVE_XXHASH)
#include <xxhash.h>
#endif

namespace {

using reloco_fuzz::input;
using bytes = reloco::span<const std::byte>;

/** @brief Where the payload is cut into pieces: offsets in increasing order, ending with its size. */
std::vector<std::size_t> cuts_of(input &in) {
  std::vector<std::size_t> cuts;
  const std::size_t pieces = in.take_byte() % 16U;
  std::vector<std::size_t> sizes;
  for (std::size_t i = 0; i < pieces; ++i) {
    sizes.push_back(in.take_byte());
  }
  std::size_t at = 0;
  for (const std::size_t s : sizes) {
    at = std::min(at + s, in.size());
    cuts.push_back(at);
  }
  cuts.push_back(in.size());
  return cuts;
}

/** @brief Calls @p feed with each piece of @p data. */
template <typename F> void in_pieces(bytes data, const std::vector<std::size_t> &cuts, F &&feed) {
  std::size_t from = 0;
  for (const std::size_t to : cuts) {
    feed(data.subspan(from, to - from));
    from = to;
  }
}

template <typename Params> void check_crc(bytes data, const std::vector<std::size_t> &cuts) {
  using bitwise = reloco::crc<Params, reloco::crc_mode::bitwise>;
  using table = reloco::crc<Params, reloco::crc_mode::table>;
  const auto whole = bitwise::compute(data);
  RELOCO_FUZZ_CHECK(table::compute(data) == whole);

  bitwise b;
  table t;
  in_pieces(data, cuts, [&](bytes piece) {
    b.update(piece);
    t.update(piece);
  });
  RELOCO_FUZZ_CHECK(b.value() == whole && t.value() == whole);

  // Continue from the value of the first piece, as zlib's crc32(prev, ...) does.
  const std::size_t mid = cuts.front();
  const auto prefix = bitwise::compute(data.first(mid));
  RELOCO_FUZZ_CHECK(bitwise::resume(prefix).update(data.subspan(mid)).value() == whole);
  RELOCO_FUZZ_CHECK(table::resume(prefix).update(data.subspan(mid)).value() == whole);
}

void check_adler(bytes data, const std::vector<std::size_t> &cuts) {
  const auto whole = reloco::adler32::compute(data);
  reloco::adler32 a;
  in_pieces(data, cuts, [&](bytes piece) { a.update(piece); });
  RELOCO_FUZZ_CHECK(a.value() == whole);
  const std::size_t mid = cuts.front();
  const auto prefix = reloco::adler32::compute(data.first(mid));
  RELOCO_FUZZ_CHECK(reloco::adler32::resume(prefix).update(data.subspan(mid)).value() == whole);
  // Byte at a time crosses the modulo reduction at every possible point.
  reloco::adler32 by_byte;
  for (const std::byte x : data) {
    by_byte.update_byte(static_cast<unsigned char>(x));
  }
  RELOCO_FUZZ_CHECK(by_byte.value() == whole);
}

/** @brief A hasher fed in pieces, with integers mixed in, must match one fed the same bytes at once. */
template <typename Hasher, typename Seed>
void check_hasher(Seed seed, bytes data, const std::vector<std::size_t> &cuts, std::uint64_t whole) {
  Hasher h(seed);
  in_pieces(data, cuts, [&](bytes piece) { h.write(piece); });
  RELOCO_FUZZ_CHECK(h.finish() == whole);

  // write_u8 is one byte of input, like write of a one-byte span.
  Hasher bytewise(seed);
  for (const std::byte x : data) {
    bytewise.write_u8(static_cast<std::uint8_t>(x));
  }
  RELOCO_FUZZ_CHECK(bytewise.finish() == whole);

  // write_u32 feeds four bytes, least significant first.
  if (data.size() >= 4) {
    Hasher mixed(seed);
    const std::uint32_t first = static_cast<std::uint32_t>(data[0]) | static_cast<std::uint32_t>(data[1]) << 8U |
                                static_cast<std::uint32_t>(data[2]) << 16U | static_cast<std::uint32_t>(data[3]) << 24U;
    mixed.write_u32(first);
    mixed.write(data.subspan(4));
    RELOCO_FUZZ_CHECK(mixed.finish() == whole);
  }
}

// ---- SipHash reference (Aumasson and Bernstein, "SipHash: a fast short-input PRF", appendix A) ---------------------

std::uint64_t rotl64(std::uint64_t x, unsigned b) { return (x << b) | (x >> (64U - b)); }

void sip_round(std::uint64_t &v0, std::uint64_t &v1, std::uint64_t &v2, std::uint64_t &v3) {
  v0 += v1;
  v1 = rotl64(v1, 13);
  v1 ^= v0;
  v0 = rotl64(v0, 32);
  v2 += v3;
  v3 = rotl64(v3, 16);
  v3 ^= v2;
  v0 += v3;
  v3 = rotl64(v3, 21);
  v3 ^= v0;
  v2 += v1;
  v1 = rotl64(v1, 17);
  v1 ^= v2;
  v2 = rotl64(v2, 32);
}

std::uint64_t reference_siphash(unsigned c, unsigned d, std::uint64_t k0, std::uint64_t k1, bytes m) {
  std::uint64_t v0 = k0 ^ 0x736f6d6570736575ULL;
  std::uint64_t v1 = k1 ^ 0x646f72616e646f6dULL;
  std::uint64_t v2 = k0 ^ 0x6c7967656e657261ULL;
  std::uint64_t v3 = k1 ^ 0x7465646279746573ULL;
  const std::size_t whole_words = m.size() / 8;
  for (std::size_t w = 0; w < whole_words; ++w) {
    std::uint64_t mi = 0;
    for (unsigned i = 0; i < 8; ++i) {
      mi |= static_cast<std::uint64_t>(m[w * 8 + i]) << (8U * i);
    }
    v3 ^= mi;
    for (unsigned r = 0; r < c; ++r) {
      sip_round(v0, v1, v2, v3);
    }
    v0 ^= mi;
  }
  std::uint64_t last = static_cast<std::uint64_t>(m.size() & 0xFFU) << 56U;
  for (std::size_t i = whole_words * 8; i < m.size(); ++i) {
    last |= static_cast<std::uint64_t>(m[i]) << (8U * (i - whole_words * 8));
  }
  v3 ^= last;
  for (unsigned r = 0; r < c; ++r) {
    sip_round(v0, v1, v2, v3);
  }
  v0 ^= last;
  v2 ^= 0xFF;
  for (unsigned r = 0; r < d; ++r) {
    sip_round(v0, v1, v2, v3);
  }
  return v0 ^ v1 ^ v2 ^ v3;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  std::uint64_t seed = 0;
  for (unsigned i = 0; i < 8; ++i) {
    seed |= static_cast<std::uint64_t>(in.take_byte()) << (8U * i);
  }
  const std::vector<std::size_t> cuts = cuts_of(in);
  const bytes payload = in.bytes();

  check_crc<reloco::crc8_params>(payload, cuts);
  check_crc<reloco::crc16_ccitt_false_params>(payload, cuts);
  check_crc<reloco::crc16_xmodem_params>(payload, cuts);
  check_crc<reloco::crc16_modbus_params>(payload, cuts);
  check_crc<reloco::crc32_params>(payload, cuts);
  check_crc<reloco::crc32c_params>(payload, cuts);
  check_crc<reloco::crc32_mpeg2_params>(payload, cuts);
  check_crc<reloco::crc64_xz_params>(payload, cuts);
  check_crc<reloco::crc64_ecma182_params>(payload, cuts);
  check_adler(payload, cuts);

  const auto seed32 = static_cast<std::uint32_t>(seed);
  const std::uint64_t h64 = reloco::xxh64(payload, seed);
  const std::uint32_t h32 = reloco::xxh32(payload, seed32);
  check_hasher<reloco::xxh64_hasher>(seed, payload, cuts, h64);
  check_hasher<reloco::xxh32_hasher>(seed32, payload, cuts, h32);

  const reloco::siphash_key key{seed, ~seed * 0x9E3779B97F4A7C15ULL};
  reloco::siphash24_hasher s24(key);
  s24.write(payload);
  const std::uint64_t sip24 = s24.finish();
  RELOCO_FUZZ_CHECK(sip24 == reference_siphash(2, 4, key.k0, key.k1, payload));
  check_hasher<reloco::siphash24_hasher>(key, payload, cuts, sip24);
  reloco::siphash13_hasher s13(key);
  s13.write(payload);
  const std::uint64_t sip13 = s13.finish();
  RELOCO_FUZZ_CHECK(sip13 == reference_siphash(1, 3, key.k0, key.k1, payload));
  check_hasher<reloco::siphash13_hasher>(key, payload, cuts, sip13);

  RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
#if defined(RELOCO_FUZZ_HAVE_ZLIB)
  const auto *raw = reinterpret_cast<const Bytef *>(payload.data());
  const auto n = static_cast<uInt>(payload.size());
  RELOCO_FUZZ_CHECK(reloco::crc32::compute(payload) == ::crc32(::crc32(0L, Z_NULL, 0), raw, n));
  RELOCO_FUZZ_CHECK(reloco::adler32::compute(payload) == ::adler32(::adler32(0L, Z_NULL, 0), raw, n));
#endif
#if defined(RELOCO_FUZZ_HAVE_XXHASH)
  RELOCO_FUZZ_CHECK(h64 == XXH64(payload.data(), payload.size(), seed));
  RELOCO_FUZZ_CHECK(h32 == XXH32(payload.data(), payload.size(), seed32));
#endif
  RELOCO_END_UNSAFE_BUFFER_USAGE
  return 0;
}
