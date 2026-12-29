// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// xz.hpp and brotli.hpp: any bytes as compressed data, also with the checksums of .xz made right.
//
// Checked: nothing is written outside of the output, and what is said to be consumed and produced is there. With
// RELOCO_FUZZ_WITH_LIBRARIES (and -llzma -lbrotlidec), what comes out is what those come to.

#include "fuzz_common.hpp"

#include <reloco/brotli.hpp>
#include <reloco/xz.hpp>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#if defined(RELOCO_FUZZ_WITH_LIBRARIES)
#include <brotli/decode.h>
#include <lzma.h>
#endif

using reloco::error;
using reloco::span;
using bytes = std::vector<std::byte>;

namespace {

constexpr std::size_t room_size = 20000;

reloco::lzma_workspace &workspace() {
  static const auto work = std::make_unique<reloco::lzma_workspace>();
  return *work;
}
span<const std::byte> view(const bytes &b) { return reloco_fuzz::in_span(b, b.size()); }

void compare_xz([[maybe_unused]] span<const std::byte> in, [[maybe_unused]] const bytes &out,
                [[maybe_unused]] const reloco::result<reloco::xz_result> &r, [[maybe_unused]] bool old) {
#if defined(RELOCO_FUZZ_WITH_LIBRARIES)
  bytes theirs(room_size);
  lzma_stream s = LZMA_STREAM_INIT;
  RELOCO_FUZZ_CHECK((old ? lzma_alone_decoder(&s, (std::uint64_t{64} << 20U))
                         : lzma_stream_decoder(&s, (std::uint64_t{64} << 20U), 0)) == LZMA_OK);
  s.next_in = reinterpret_cast<const std::uint8_t *>(in.data());
  s.avail_in = in.size();
  s.next_out = reinterpret_cast<std::uint8_t *>(theirs.data());
  s.avail_out = theirs.size();
  const lzma_ret ret = lzma_code(&s, LZMA_FINISH);
  const std::size_t produced = theirs.size() - s.avail_out;
  const std::size_t consumed = in.size() - s.avail_in;
  lzma_end(&s);
  if (ret == LZMA_MEMLIMIT_ERROR) {
    return;
  }
  if (r && !(old && ret != LZMA_STREAM_END)) { // it knows more of what the old format does not allow
    RELOCO_FUZZ_CHECK(ret == LZMA_STREAM_END);
    RELOCO_FUZZ_CHECK(produced == r->produced && reloco_fuzz::same(theirs.data(), out.data(), produced));
    RELOCO_FUZZ_CHECK(consumed == r->consumed);
  } else if (!r && ret == LZMA_STREAM_END) {
    RELOCO_FUZZ_CHECK(r.error() == error::unsupported_operation || old);
  }
#endif
}
void compare_brotli([[maybe_unused]] span<const std::byte> in, [[maybe_unused]] const bytes &out,
                    [[maybe_unused]] const reloco::result<reloco::brotli_result> &r) {
#if defined(RELOCO_FUZZ_WITH_LIBRARIES)
  bytes theirs(room_size);
  BrotliDecoderState *s = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
  std::size_t in_left = in.size();
  const auto *next = reinterpret_cast<const std::uint8_t *>(in.data());
  std::size_t out_left = theirs.size();
  auto *to = reinterpret_cast<std::uint8_t *>(theirs.data());
  const auto ret = BrotliDecoderDecompressStream(s, &in_left, &next, &out_left, &to, nullptr);
  BrotliDecoderDestroyInstance(s);
  const std::size_t produced = theirs.size() - out_left;
  if (r) {
    RELOCO_FUZZ_CHECK(ret == BROTLI_DECODER_RESULT_SUCCESS);
    RELOCO_FUZZ_CHECK(produced == r->produced && reloco_fuzz::same(theirs.data(), out.data(), produced));
    RELOCO_FUZZ_CHECK(in.size() - in_left == r->consumed);
  } else {
    RELOCO_FUZZ_CHECK(ret != BROTLI_DECODER_RESULT_SUCCESS || r.error() == error::capacity_exceeded);
  }
#endif
}

template <typename Result> void check(const Result &r, std::size_t in) {
  if (r) {
    RELOCO_FUZZ_CHECK(r->consumed <= in && r->produced <= room_size);
  } else {
    RELOCO_FUZZ_CHECK(r.error() == error::bad_message || r.error() == error::capacity_exceeded ||
                      r.error() == error::unsupported_operation);
  }
}

void put32(bytes &b, std::size_t at, std::uint32_t v) {
  for (std::size_t i = 0; i < 4; ++i) {
    b[at + i] = static_cast<std::byte>(v >> (8 * i) & 0xFFU);
  }
}
void put_number(bytes &b, std::uint64_t v) {
  for (; v >= 0x80; v >>= 7U) {
    b.push_back(static_cast<std::byte>((v & 0x7FU) | 0x80U));
  }
  b.push_back(static_cast<std::byte>(v));
}
/** A .xz file around a block that says what filters it wants, and LZMA2 data. */
bytes wrap(reloco_fuzz::input in) {
  bytes b;
  for (const unsigned v : {0xFDU, 0x37U, 0x7AU, 0x58U, 0x5AU, 0U, 0U, 0U}) {
    b.push_back(static_cast<std::byte>(v));
  }
  b.resize(12);
  put32(b, 8, reloco::crc32::compute(view(b).subspan(6, 2)));
  bytes head(2);
  const unsigned filters = in.take_byte() % 4;
  head[1] = static_cast<std::byte>(filters);
  for (unsigned i = 0; i < filters; ++i) {
    const unsigned id = 3 + in.take_byte() % 9;
    head.push_back(static_cast<std::byte>(id));
    if (id == 3) {
      head.push_back(std::byte{1});
      head.push_back(std::byte{in.take_byte()});
    } else if (in.take_byte() % 2 == 0) {
      head.push_back(std::byte{0});
    } else {
      head.push_back(std::byte{4});
      head.push_back(static_cast<std::byte>(in.take_byte() & 0xFCU));
      head.push_back(std::byte{in.take_byte()});
      head.push_back(std::byte{0});
      head.push_back(std::byte{in.take_byte()});
    }
  }
  head.push_back(std::byte{0x21});
  head.push_back(std::byte{1});
  head.push_back(static_cast<std::byte>(in.take_byte() % 42));
  head.resize((head.size() + 3) / 4 * 4);
  head[0] = static_cast<std::byte>(head.size() / 4);
  head.resize(head.size() + 4);
  put32(head, head.size() - 4, reloco::crc32::compute(view(head).first(head.size() - 4)));
  const std::size_t body = in.size();
  // The size of the output is only known afterwards: decompress what there is, with an index that is wrong.
  b.insert(b.end(), head.begin(), head.end());
  b.insert(b.end(), in.bytes().begin(), in.bytes().end());
  bytes room(room_size);
  reloco::detail::lzma::decoder to(reloco_fuzz::out_span(room), workspace());
  const auto took = reloco::detail::lzma::run_lzma2(in.bytes(), to, room.size());
  if (!took) {
    return b;
  }
  b.resize(b.size() - body + *took);
  b.resize((b.size() + 3) / 4 * 4);
  const std::size_t start = b.size();
  b.push_back(std::byte{0});
  put_number(b, 1);
  put_number(b, head.size() + *took);
  put_number(b, to.produced());
  b.resize((b.size() + 3) / 4 * 4);
  b.resize(b.size() + 16);
  const std::size_t end = b.size() - 16;
  put32(b, end, reloco::crc32::compute(view(b).subspan(start, end - start)));
  put32(b, end + 8, static_cast<std::uint32_t>((end + 4 - start) / 4 - 1));
  b[end + 14] = std::byte{'Y'};
  b[end + 15] = std::byte{'Z'};
  put32(b, end + 4, reloco::crc32::compute(view(b).subspan(end + 8, 6)));
  return b;
}
void read_xz(span<const std::byte> in) {
  bytes out(room_size);
  const auto r = reloco::xz_decompress(in, reloco_fuzz::out_span(out), workspace());
  check(r, in.size());
  compare_xz(in, out, r, false);
  const auto size = reloco::xz_uncompressed_size(in);
  if (r && r->consumed == in.size()) {
    RELOCO_FUZZ_CHECK(size && *size == r->produced);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned what = in.take_byte() % 4;
  bytes out(room_size);
  if (what == 0) {
    read_xz(in.bytes());
  } else if (what == 1) {
    read_xz(view(wrap(in)));
  } else if (what == 2) {
    const auto r = reloco::lzma_decompress(in.bytes(), reloco_fuzz::out_span(out), workspace());
    check(r, in.size());
    compare_xz(in.bytes(), out, r, true);
  } else {
    static std::vector<std::uint16_t> room(reloco::brotli_max_room);
    const bool small = in.take_byte() % 8 == 0;
    const auto r = reloco::brotli_decompress(in.bytes(), reloco_fuzz::out_span(out),
                                             span<std::uint16_t>(room.data(), small ? 500 : room.size()));
    check(r, in.size());
    compare_brotli(in.bytes(), out, r);
  }
  return 0;
}
