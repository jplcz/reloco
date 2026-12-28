// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cron.hpp: any text as a schedule, at any time and offset.
//
// - next_after is later than the time asked about, it matches, and nothing before it does: checked for the seconds that
//   follow, for some further on, and by asking again from times in between.
// - cron_timer, with a clock that goes on or is set at random: what is due was planned for a time of the schedule that
// is
//   not in the future and no older than catch_up, and never comes twice while the clock goes on.
//
// Input: time (5 bytes), offset (2), a count of steps (1), the steps (3 each), then the text.

#include "fuzz_common.hpp"

#include <reloco/cron.hpp>

#include <algorithm>
#include <string>

namespace {

using reloco::civil_time;
using reloco::cron_schedule;
using reloco::duration;
using reloco_fuzz::input;

constexpr std::int64_t start_of_0 = -719'528LL * 86'400;
constexpr std::int64_t end_of_9999 = 2'932'897LL * 86'400 - 1;

civil_time at(std::int64_t seconds) { return civil_time::from_unix(seconds).value(); }

void check_next(const cron_schedule &s, std::int64_t from, int offset) {
  const auto next = s.next_after(at(from), offset);
  std::int64_t end = end_of_9999;
  if (next.has_value()) {
    end = next->unix_seconds();
    RELOCO_FUZZ_CHECK(end > from && s.matches(*next, offset));
  }
  for (std::int64_t t = from + 1; t < std::min(end, from + 100); ++t) {
    RELOCO_FUZZ_CHECK(!s.matches(at(t), offset));
  }
  const std::int64_t part = (end - from) / 16;
  for (std::int64_t t = from + 1 + part; part > 0 && t < end; t += part) {
    RELOCO_FUZZ_CHECK(!s.matches(at(t), offset));
    const auto same = s.next_after(at(t), offset);
    RELOCO_FUZZ_CHECK(same.has_value() == next.has_value() && (!same.has_value() || *same == *next));
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  std::int64_t now = 0;
  for (int i = 0; i < 5; ++i) {
    now = now * 256 + in.take_byte();
  }
  now = start_of_0 + 100'000 + now % (end_of_9999 - start_of_0 - 200'000);
  int offset = in.take_byte();
  offset = (offset * 256 + in.take_byte()) % 1681 - 840;
  const unsigned steps = in.take_byte() % 32U;
  std::int64_t moves[32] = {};
  for (unsigned i = 0; i < steps; ++i) {
    const std::int64_t how = in.take_byte();
    std::int64_t far = in.take_byte();
    far = far * 256 + in.take_byte();
    moves[i] = how < 200 ? far : how < 230 ? far * 1000 : -far * (how - 229);
  }
  std::string text;
  while (in.size() != 0) {
    text.push_back(static_cast<char>(in.take_byte()));
  }
  const auto s = cron_schedule::parse(reloco::string_view(text.data(), text.size()));
  if (!s) {
    return 0;
  }
  check_next(*s, now, offset);

  const duration catch_up = duration::from_mins(30);
  reloco::cron_timer job(*s, at(now), offset, catch_up);
  std::int64_t last = now;   // the latest time that was done
  std::int64_t latest = now; // that the clock showed
  for (unsigned i = 0; i < steps; ++i) {
    now = std::clamp(now + moves[i], start_of_0 + 100'000, end_of_9999 - 100'000);
    if (latest - now > 1800) {
      last = now; // planned anew
      latest = now;
    }
    latest = std::max(latest, now);
    const duration wait = job.wait(at(now));
    const auto due = job.take(at(now));
    if (due.has_value()) {
      const std::int64_t t = due->unix_seconds();
      RELOCO_FUZZ_CHECK(wait.is_zero() && t <= now && now - t <= 1800 && t > last && s->matches(*due, offset));
      last = now;
    }
    const auto next = job.next();
    RELOCO_FUZZ_CHECK(!next.has_value() || next->unix_seconds() > now);
  }
  return 0;
}
