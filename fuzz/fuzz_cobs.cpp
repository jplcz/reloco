// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cobs.hpp: the coding, and frames from a noisy line, arriving in pieces of any size.
//
// Input: [size of the storage] [size of the pieces] data.
// Checked: what is encoded has no zeros, keeps to its bound, and is decoded to the same; what the data decodes to, if
// to anything, is shorter, and encodes to the same unless it had needless blocks; the frame reader finds the same
// packets however the line is cut, finds a good frame after the data, and stays in its storage.

#include "fuzz_common.hpp"

#include <reloco/cobs.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::span;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v) { return {v.data(), v.size()}; }

std::vector<bytes> received(const bytes &line, std::size_t storage_size, std::size_t piece) {
  bytes storage(storage_size);
  reloco::frame_reader<> reader(room(storage));
  std::vector<bytes> out;
  for (std::size_t at = 0; at < line.size(); at += piece) {
    for (auto left = view(line).subspan(at, std::min(piece, line.size() - at)); !left.empty();) {
      const auto part = reader.next(left);
      RELOCO_FUZZ_CHECK(part.consumed != 0 && part.consumed <= left.size());
      left = left.subspan(part.consumed);
      if (part.packet.has_value()) {
        RELOCO_FUZZ_CHECK(part.packet->size() + 4U <= storage_size);
        out.emplace_back(part.packet->begin(), part.packet->end());
      } else {
        RELOCO_FUZZ_CHECK(left.empty());
      }
    }
  }
  return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 1U << 14U) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const std::size_t storage_size = std::size_t{in.take_byte()} + 8U;
  const std::size_t piece = std::size_t{in.take_byte()} + 1U;
  const auto rest = in.bytes();
  const bytes given(rest.begin(), rest.end());

  bytes sent(reloco::cobs_bound(given.size()));
  const auto n = reloco::cobs_encode(view(given), room(sent));
  RELOCO_FUZZ_CHECK_OK(n);
  sent.resize(*n);
  RELOCO_FUZZ_CHECK(std::count(sent.begin(), sent.end(), std::byte{0}) == 0);
  bytes back(given.size());
  const auto m = reloco::cobs_decode(view(sent), room(back));
  RELOCO_FUZZ_CHECK(m && *m == given.size() && back == given);

  bytes decoded(given.size());
  if (const auto d = reloco::cobs_decode(view(given), room(decoded))) {
    RELOCO_FUZZ_CHECK(*d < given.size());
    decoded.resize(*d);
    bytes again(reloco::cobs_bound(*d));
    const auto e = reloco::cobs_encode(view(decoded), room(again));
    RELOCO_FUZZ_CHECK(e && *e <= given.size());
  }

  const bytes packet(given.begin(),
                     given.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(given.size(), 4)));
  bytes frame(reloco::frame_bound(packet.size()));
  const auto f = reloco::write_frame(view(packet), room(frame));
  RELOCO_FUZZ_CHECK_OK(f);
  frame.resize(*f);
  bytes line = given;
  line.push_back(std::byte{0});
  line.insert(line.end(), frame.begin(), frame.end());
  const auto whole = received(line, storage_size, line.size());
  RELOCO_FUZZ_CHECK(!whole.empty() && whole.back() == packet);
  RELOCO_FUZZ_CHECK(received(line, storage_size, piece) == whole);
  return 0;
}
