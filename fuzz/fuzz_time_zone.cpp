// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// time_zone.hpp: any bytes as a rule or as a file, and any times.
//
// - A period has its time in it, the offset is the same at both ends of it, and another one just outside.
// - Each moment is found again from what clocks show then. What is found shows that time, unless it was skipped.
// - cron_schedule::next_after is later than the time asked about, and asking again in between gives the same.
//
// Input: a byte (odd: a file), a count of times (1), the times (5 each), then the file or the rule.

#include "fuzz_common.hpp"

#include <reloco/cron.hpp>
#include <reloco/time_zone.hpp>

#include <string>

namespace {

using reloco::civil_time;
using reloco::local_match_kind;
using reloco::time_zone;
using reloco_fuzz::input;

constexpr std::int64_t start_of_0 = -719'528LL * 86'400;
constexpr std::int64_t end_of_9999 = 2'932'897LL * 86'400 - 1;

void check(const time_zone &z, const civil_time &t) {
  const auto p = z.period_at(t);
  RELOCO_FUZZ_CHECK(p.offset == z.at(t));
  if (p.begin.has_value()) {
    RELOCO_FUZZ_CHECK(*p.begin <= t && z.at(*p.begin) == p.offset);
    if (const auto before = civil_time::from_unix(p.begin->unix_seconds() - 1)) {
      RELOCO_FUZZ_CHECK(z.at(*before) != p.offset);
    }
  }
  if (p.end.has_value()) {
    RELOCO_FUZZ_CHECK(t < *p.end && z.at(*p.end) != p.offset);
    RELOCO_FUZZ_CHECK(z.at(civil_time::from_unix(p.end->unix_seconds() - 1).value()) == p.offset);
  }
  const auto local = z.to_local(t);
  if (!local) {
    return;
  }
  RELOCO_FUZZ_CHECK(local->utc().value() == t && civil_time::parse_rfc3339(local->to_rfc3339().view()).value() == t);
  for (const civil_time &wall : {local->wall, t}) {
    const auto m = z.find(wall);
    if (!m) {
      continue;
    }
    RELOCO_FUZZ_CHECK(m->first <= m->last && (m->first == m->last) == (m->kind != local_match_kind::twice));
    for (const civil_time &u : {m->first, m->last}) {
      if (const auto back = z.to_local(u)) {
        RELOCO_FUZZ_CHECK((back->wall == wall) == (m->kind != local_match_kind::skipped));
      }
    }
  }
  if (const auto m = z.find(local->wall)) {
    RELOCO_FUZZ_CHECK(m->kind != local_match_kind::skipped && m->first <= t && t <= m->last);
  }
  for (const char *text : {"30 2 * * *", "*/20 * * * *"}) {
    const auto plan = reloco::cron_schedule::parse(text).value();
    const auto next = plan.next_after(t, z);
    if (!next.has_value()) {
      continue;
    }
    RELOCO_FUZZ_CHECK(t < *next);
    const auto middle = civil_time::from_unix((next->unix_seconds() + t.unix_seconds()) / 2).value();
    if (t <= middle && middle < *next) {
      RELOCO_FUZZ_CHECK(plan.next_after(middle, z) == next);
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const bool is_file = in.take_byte() % 2 != 0;
  const unsigned count = in.take_byte() % 8U + 1U;
  reloco::array<std::int64_t, 8> times{};
  for (unsigned i = 0; i < count; ++i) {
    for (int k = 0; k < 5; ++k) {
      times[i] = times[i] * 256 + in.take_byte();
    }
    times[i] = start_of_0 + times[i] % (end_of_9999 - start_of_0);
  }
  const auto z = is_file ? time_zone::from_tzif(in.bytes()) : time_zone::parse(in.text());
  if (!z) {
    return 0;
  }
  for (unsigned i = 0; i < count; ++i) {
    check(*z, civil_time::from_unix(times[i]).value());
  }
  return 0;
}
