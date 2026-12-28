// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// heatshrink.hpp.
//
// Input: [window and lookahead] [size of the pieces] then the data.
// Checked: what was compressed comes back; anything at all can be unpacked without harm, and gives the same whatever
// the pieces are that it comes in and goes out in.

#include "fuzz_common.hpp"

#include <reloco/heatshrink.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::span;
using bytes = std::vector<std::byte>;

struct outcome {
  bytes data;
  bool good;
  bool can_end;
};

outcome unpack(span<const std::byte> in, reloco::heatshrink_format f, std::size_t in_piece, std::size_t out_piece) {
  bytes window(f.window_size());
  bytes room(out_piece);
  reloco::heatshrink_decoder d(reloco_fuzz::out_span(window), f);
  outcome out{{}, true, false};
  for (;;) {
    const auto part = in.first(std::min(in_piece, in.size()));
    const auto step = d.next(part, reloco_fuzz::out_span(room));
    if (!step) {
      out.good = false;
      return out;
    }
    RELOCO_FUZZ_CHECK(step->consumed <= part.size() && step->produced <= room.size());
    out.data.insert(out.data.end(), room.begin(), room.begin() + static_cast<std::ptrdiff_t>(step->produced));
    in = in.subspan(step->consumed);
    if (step->produced < room.size() && in.empty()) {
      out.can_end = d.can_end();
      return out;
    }
    RELOCO_FUZZ_CHECK(step->consumed + step->produced != 0);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned bits = in.take_byte();
  const std::size_t piece = 1U + in.take_byte();
  reloco::heatshrink_format f;
  f.window_bits = 4U + bits % 12U;
  f.lookahead_bits = 3U + (bits >> 4U) % (f.window_bits - 3U);
  RELOCO_FUZZ_CHECK(f.is_valid());

  const outcome whole = unpack(in.bytes(), f, 4096, 512);
  const outcome parts = unpack(in.bytes(), f, piece, 1U + piece / 3U);
  RELOCO_FUZZ_CHECK(whole.good == parts.good && whole.can_end == parts.can_end);
  RELOCO_FUZZ_CHECK(!whole.good || whole.data == parts.data);

  bytes packed(reloco::heatshrink_bound(in.size()));
  const auto n = reloco::heatshrink_compress(in.bytes(), reloco_fuzz::out_span(packed), f);
  RELOCO_FUZZ_CHECK_OK(n);
  const outcome back = unpack(reloco_fuzz::in_span(packed, *n), f, piece, 100);
  RELOCO_FUZZ_CHECK(back.good && back.can_end && back.data.size() == in.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(back.data.data(), in.data(), in.size()));
  return 0;
}
