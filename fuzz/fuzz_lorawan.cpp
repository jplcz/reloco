// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lorawan.hpp.
//
// Input: [region] [settings] [sub-band and tries], then a number for each thing that the world around the device
// decides: what the network says and when, when the channel is busy, and when there is no power.
// Checked: everything in ../tests/lorawan_world.hpp, such as that no counter is used twice, and that it sends only
// where and as long as it may.

#include "fuzz_common.hpp"

#include "../tests/lorawan_world.hpp"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const reloco::lorawan::region &where = lorawan_test::region_number(in.take_byte());
  const unsigned bits = in.take_byte();
  const unsigned more = in.take_byte();
  reloco::lorawan::settings with;
  with.adaptive = (bits & 1U) != 0;
  with.always_listening = (bits & 2U) != 0;
  with.network_counts = (bits & 4U) != 0;
  with.sub_band = static_cast<std::uint8_t>(more % 9U);
  with.tries = static_cast<std::uint8_t>(1U + more / 9U % 15U);
  const auto steps = static_cast<unsigned>(size < 300 ? size : 300);
  const auto next = [&in](unsigned n) { return static_cast<unsigned>(in.take_byte()) % n; };
  const char *wrong = lorawan_test::run_world<lorawan_test::small_aes>(where, with, steps, next);
  RELOCO_FUZZ_CHECK(wrong == nullptr);
  return 0;
}
