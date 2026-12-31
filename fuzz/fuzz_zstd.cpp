// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// zstd.hpp: any input, which with the corpus is mostly damaged frames.
//
// Checked: decompressing at once and in steps, with input in pieces, gives the same bytes or fails both times; the
// output never exceeds the room.

#include "fuzz_common.hpp"

#include <reloco/zstd.hpp>

#include <algorithm>
#include <cstdint>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 16384) {
    return 0;
  }
  static reloco::zstd_decoder decoder;
  static std::vector<std::byte> out(400'000);
  reloco_fuzz::input in(data, size);
  const std::size_t piece = 1U + in.take_u16() % 5000U;
  // The first part may be a dictionary.
  const std::size_t dictionary_size = piece % 2U == 0 ? in.take_u16() : 0U;
  const auto rest = in.bytes();
  const auto dictionary = rest.first(std::min(dictionary_size, rest.size()));
  const auto bytes = rest.subspan(dictionary.size());
  const auto whole = decoder.decompress(bytes, {out.data(), out.size()}, dictionary);
  if (whole) {
    RELOCO_FUZZ_CHECK(whole->consumed <= bytes.size() && whole->produced <= out.size());
  }

  const auto head = reloco::zstd_read_header(bytes);
  if (!head || !head->has_value() || reloco::zstd_window_size(**head) > 600'000) {
    return 0;
  }
  // Under a window of its own a frame may have more output than fits above.
  static std::vector<std::byte> window(600'000);
  const std::size_t window_size = static_cast<std::size_t>(reloco::zstd_window_size(**head));
  decoder.begin();
  std::size_t at = 0;
  std::size_t have = 0;
  std::size_t produced = 0;
  for (;;) {
    const auto s = decoder.next(bytes.subspan(at, have - at), {window.data(), window_size}, dictionary);
    if (!s) {
      RELOCO_FUZZ_CHECK(!whole);
      return 0;
    }
    if (s->consumed == 0) {
      if (have == bytes.size()) {
        RELOCO_FUZZ_CHECK(!whole);
        return 0;
      }
      have = std::min(bytes.size(), have + piece);
      continue;
    }
    if (whole) {
      for (std::size_t i = 0; i < s->output.size(); ++i) {
        RELOCO_FUZZ_CHECK(produced + i < whole->produced && s->output[i] == out[produced + i]);
      }
    }
    produced += s->output.size();
    at += s->consumed;
    if (s->done || produced > 10'000'000) {
      break;
    }
  }
  RELOCO_FUZZ_CHECK(!whole || (produced == whole->produced && at == whole->consumed));
  return 0;
}
