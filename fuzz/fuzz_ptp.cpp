// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ptp.hpp: messages of anybody at any time, into a port and a servo.
//
// Checked: what is read is written the same way; the port has something to send only a few times, and then waits; the
// servo stays within its limits.

#include "fuzz_common.hpp"

#include <reloco/ptp.hpp>

#include <cstdint>

namespace ptp = reloco::ptp;
using reloco::duration;
using reloco::instant;
using reloco::span;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  ptp::options mine;
  mine.self = {ptp::clock_identity::from_mac({{1, 2, 3, 4, 5, 6}}), 1};
  const std::uint8_t how = in.take_byte();
  mine.can_lead = (how & 1U) != 0;
  mine.about.clock_class = (how & 2U) != 0 ? 6 : 248;
  mine.log_sync = static_cast<std::int8_t>((how >> 2U) & 3U);
  instant now;
  ptp::port port(mine, now);
  ptp::servo servo;
  std::int64_t clock = std::int64_t{in.take_u16()} * 1'000'000'000;
  while (in.size() > 0) {
    const std::uint8_t kind = in.take_byte();
    const std::uint64_t pause = std::uint64_t{in.take_u16()} * 50'000;
    now = now + duration::from_nanos(pause);
    clock += static_cast<std::int64_t>(pause);
    reloco::array<std::byte, ptp::max_message> m{};
    for (std::byte &b : m) {
      b = static_cast<std::byte>(in.take_byte());
    }
    if ((kind & 1U) != 0) { // one that gets further
      m[1] = std::byte{2};
      m[2] = std::byte{0};
      m[3] = std::byte{64};
      m[4] = std::byte{0};
      m[6] &= std::byte{2};
      m[34] = std::byte{0};
      m[35] = std::byte{0};
      m[40] &= std::byte{0x1F};
      for (std::size_t i = 20; i < 29; ++i) {
        m[i] = std::byte{0};
      }
    }
    if (const auto r = ptp::read_message(m.as_span()); r) {
      const auto again = ptp::write_message(*r);
      const auto same = ptp::read_message(again.bytes());
      RELOCO_FUZZ_CHECK(same && same->time == r->time && same->from == r->from && same->sequence == r->sequence);
    }
    const auto got = port.received(m.as_span(), clock, now);
    if (got.measured.has_value()) {
      RELOCO_FUZZ_CHECK(got.measured->delay >= 0);
      const auto act = servo.sample(got.measured->offset, got.measured->at);
      RELOCO_FUZZ_CHECK(act.ppb >= -500'000 && act.ppb <= 500'000);
      if ((kind & 2U) != 0) {
        port.stepped(act.step % 1'000'000'000);
      }
    }
    int sent = 0;
    while (const auto out = port.poll(now)) {
      RELOCO_FUZZ_CHECK(++sent < 4);
      if (out->event && (kind & 4U) != 0) {
        (void)port.sent(clock);
      }
    }
    RELOCO_FUZZ_CHECK(port.due() > now);
  }
  return 0;
}
