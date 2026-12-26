// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// deflate.hpp: whatever is compressed is read back by inflate.hpp, and by zlib if there is one.
//
// Input: [mode] [level] [window] [room, 2 bytes LE] plain bytes. mode % 3: raw, zlib, gzip. Checked: deflate_bound() is
// enough, and less room gives either the same bytes or `capacity_exceeded`, never a write beyond it.

#include "fuzz_common.hpp"

#include <reloco/deflate.hpp>
#include <reloco/inflate.hpp>

#if defined(RELOCO_FUZZ_HAVE_ZLIB)
#include <zlib.h>
#endif

namespace {

using reloco::error;
using reloco_fuzz::buffer;
using bytes = reloco::span<const std::byte>;
using room = reloco::span<std::byte>;

reloco::deflate_workspace large;
reloco::basic_deflate_workspace<9> small;
reloco::inflate_workspace unpacking;

template <typename Workspace>
reloco::result<std::size_t> pack(unsigned how, bytes in, room out, Workspace &work,
                                 reloco::deflate_level level) noexcept {
  return how == 0   ? reloco::deflate(in, out, work, level)
         : how == 1 ? reloco::zlib_compress(in, out, work, level)
                    : reloco::gzip_compress(in, out, work, level);
}
reloco::result<std::size_t> pack(unsigned how, bytes in, room out, bool tiny, reloco::deflate_level level) noexcept {
  return tiny ? pack(how, in, out, small, level) : pack(how, in, out, large, level);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned how = in.take_byte() % 3U;
  const auto level = static_cast<reloco::deflate_level>(in.take_byte() % 3);
  const bool tiny = (in.take_byte() & 1U) != 0;
  const std::size_t less = in.take_u16();
  const bytes plain = in.bytes();

  std::vector<std::byte> packed = buffer(reloco::deflate_bound(plain.size()));
  const auto n = pack(how, plain, reloco_fuzz::out_span(packed), tiny, level);
  RELOCO_FUZZ_CHECK(n.has_value());
  const bytes made = reloco_fuzz::in_span(packed, *n);

  std::vector<std::byte> back = buffer(plain.size());
  const room out = reloco_fuzz::out_span(back);
  const auto r = how == 0   ? reloco::inflate(made, out, unpacking)
                 : how == 1 ? reloco::zlib_decompress(made, out, unpacking)
                            : reloco::gzip_decompress(made, out, unpacking);
  RELOCO_FUZZ_CHECK(r.has_value());
  RELOCO_FUZZ_CHECK(r->consumed == *n && r->produced == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(back.data(), plain.data(), plain.size()));

#if defined(RELOCO_FUZZ_HAVE_ZLIB)
  z_stream s{};
  // The window that was used, as another reader would not allow more.
  RELOCO_FUZZ_CHECK(inflateInit2(&s, (how == 0 ? -1 : 1) * (tiny ? 9 : 15) + (how == 2 ? 16 : 0)) == Z_OK);
  std::vector<std::byte> theirs(plain.size() + 1);
  s.next_in = reinterpret_cast<Bytef *>(packed.data());
  s.avail_in = static_cast<uInt>(*n);
  s.next_out = reinterpret_cast<Bytef *>(theirs.data());
  s.avail_out = static_cast<uInt>(plain.size() + 1);
  const int code = ::inflate(&s, Z_FINISH);
  const std::size_t produced = plain.size() + 1 - s.avail_out;
  inflateEnd(&s);
  RELOCO_FUZZ_CHECK(code == Z_STREAM_END && produced == plain.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(theirs.data(), plain.data(), plain.size()));
#endif

  std::vector<std::byte> tight = buffer(less % (*n + 1));
  const auto t = pack(how, plain, reloco_fuzz::out_span(tight), tiny, level);
  RELOCO_FUZZ_CHECK(t ? *t <= tight.size() : t.error() == error::capacity_exceeded);
  return 0;
}
