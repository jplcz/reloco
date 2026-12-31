// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// zstd_compress.hpp.
//
// Input: [level and window] [how often] [size of the output], then data.
// Checked: what is written is read back, and never more than zstd_bound(); a smaller output is an error or enough.

#include "fuzz_common.hpp"

#include <reloco/zstd.hpp>
#include <reloco/zstd_compress.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::span;
using bytes = std::vector<std::byte>;

reloco::basic_zstd_workspace<10> tiny;
reloco::basic_zstd_workspace<12> small;
reloco::basic_zstd_workspace<17> large;
reloco::zstd_decoder decoder;
reloco::basic_zstd_dictionary<8> few;
reloco::basic_zstd_dictionary<12> many;

reloco::result<std::size_t> pack(span<const std::byte> in, span<std::byte> out, unsigned how) {
  const auto level = static_cast<reloco::zstd_level>(how % 3U);
  switch (how / 3U % 3U) {
  case 0:
    return zstd_compress(in, out, tiny, level);
  case 1:
    return zstd_compress(in, out, small, level);
  default:
    return zstd_compress(in, out, large, level);
  }
}
void check_same(span<const std::byte> frame, const bytes &in) {
  const bytes exact(frame.begin(), frame.end()); // for the sanitizer
  bytes back(in.size());
  const auto r = decoder.decompress(exact, back);
  RELOCO_FUZZ_CHECK(r && r->consumed == exact.size() && r->produced == in.size() && back == in);
}

/** @brief The same with a dictionary: the first part of @p all, or what is damaged of one. */
void check_dictionary(span<const std::byte> all, unsigned how, unsigned split) {
  const span<const std::byte> dictionary = all.first(all.size() * split / 255U);
  const span<const std::byte> in = all.subspan(dictionary.size() / 2U); // so that something is in both
  const bool a = few.load(dictionary).has_value();
  const bool b = many.load(dictionary).has_value();
  RELOCO_FUZZ_CHECK(a == b);
  if (!a) {
    return;
  }
  const reloco::zstd_options options{static_cast<reloco::zstd_level>(how % 3U), how % 2U == 0, how % 5U != 0};
  bytes out(reloco::zstd_bound(in.size()));
  const auto n =
      how % 4U < 2 ? zstd_compress(in, out, tiny, few, options) : zstd_compress(in, out, small, many, options);
  RELOCO_FUZZ_CHECK(n && *n <= out.size());
  const span<const std::byte> frame = span<const std::byte>(out).first(*n);
  const bytes exact(frame.begin(), frame.end()); // for the sanitizer
  bytes back(in.size());
  const auto r = decoder.decompress(exact, back, dictionary);
  RELOCO_FUZZ_CHECK(r && r->consumed == exact.size() && r->produced == in.size() &&
                    std::equal(in.begin(), in.end(), back.begin()));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input input(data, size);
  const unsigned how = input.take_byte();
  const unsigned times = input.take_byte();
  const unsigned room = input.take_byte();
  const span<const std::byte> piece = input.bytes();
  check_dictionary(piece, how, room);
  bytes in;
  for (unsigned i = 0; i <= times % 8U; ++i) { // with a little change each time
    in.insert(in.end(), piece.begin(), piece.end());
    if (!in.empty()) {
      in.at(i * 7919U % in.size()) ^= static_cast<std::byte>(times);
    }
  }
  bytes out(reloco::zstd_bound(in.size()));
  const auto n = pack(in, out, how);
  RELOCO_FUZZ_CHECK(n && *n <= out.size());
  check_same(span<const std::byte>(out).first(*n), in);
  bytes less(*n * room / 255U);
  const auto r = pack(in, less, how);
  RELOCO_FUZZ_CHECK(r || r.error() == reloco::error::capacity_exceeded);
  RELOCO_FUZZ_CHECK(r || less.size() < *n);
  if (r) {
    check_same(span<const std::byte>(less).first(*r), in);
  }
  return 0;
}
