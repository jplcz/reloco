// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sntp.hpp: any datagram, and any two moments.
//
// Checked: only documented errors; the time is off by at most half of the way there and back; the clock gives that time
// at that moment, and goes on by as much as it is asked for.

#include "fuzz_common.hpp"

#include <reloco/sntp.hpp>

#include <cstdint>

namespace sntp = reloco::sntp;
using reloco::duration;
using reloco::error;
using reloco::instant;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const instant sent = instant() + duration::from_nanos(in.take_u64() >> 1U);
  const instant received = instant() + duration::from_nanos(in.take_u64() >> 1U);
  const duration later = duration::from_millis(in.take_u16());
  // The number that the datagram has, or the rest of them would not get far.
  std::uint64_t random = 0;
  for (std::size_t i = 24; i < 32 && in.size() >= 32; ++i) {
    random = random << 8U | in.data()[i];
  }
  const auto a = sntp::read_answer(in.bytes(), random, sent, received);
  if (!a) {
    RELOCO_FUZZ_CHECK(a.error() == error::bad_message || a.error() == error::busy ||
                      a.error() == error::permission_denied || a.error() == error::invalid_state);
    return 0;
  }
  const std::uint64_t round = received < sent ? 0 : received.abs_diff(sent).as_nanos();
  RELOCO_FUZZ_CHECK(a->within.as_nanos() <= round / 2U && a->at == received);
  RELOCO_FUZZ_CHECK(a->stratum >= 1 && a->stratum <= 15);
  const sntp::clock clock(*a);
  const auto same = clock.at(received);
  RELOCO_FUZZ_CHECK_OK(same);
  RELOCO_FUZZ_CHECK(same->unix_seconds() == a->time.unix_seconds() && same->nanosecond() == a->time.nanosecond());
  const auto then = clock.at(received + later);
  RELOCO_FUZZ_CHECK_OK(then);
  const std::int64_t passed = (then->unix_seconds() - same->unix_seconds()) * 1'000'000'000 +
                              (std::int64_t{then->nanosecond()} - std::int64_t{same->nanosecond()});
  RELOCO_FUZZ_CHECK(passed == static_cast<std::int64_t>(later.as_nanos()));
  return 0;
}
