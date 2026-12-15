// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// token_bucket and timer_queue on simulated time.
//
// - token_bucket: against an exact 128-bit model of whole-period refill. Parameters span the full 64-bit range
//   (capacity, tokens per period, period length). try_take, available and time_until must match the model; and
//   time_until is tight: after waiting the returned time n tokens are available, one nanosecond earlier they are not.
//   A wait longer than 2^64 nanoseconds is still exact; one longer than a duration holds (2^64 seconds) is max().
// - timer_queue<8>: register deadlines (capacity_exceeded once all 8 are used), advance_to wakes exactly the due
//   sleepers once each and never moves the clock back, next_deadline is the earliest pending deadline.
//
// Input: [mode] then mode-specific bytes.

#include "fuzz_common.hpp"

#include <reloco/instant.hpp>
#include <reloco/timer_queue.hpp>
#include <reloco/token_bucket.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace {

using reloco::duration;
using reloco::instant;
using reloco_fuzz::input;
__extension__ typedef unsigned __int128 u128; // __extension__: GCC -Wpedantic otherwise rejects __int128

constexpr std::uint64_t time_limit = std::uint64_t{1} << 62U; // keeps instant::as_nanos exact

instant at(std::uint64_t nanos) { return instant() + duration::from_nanos(nanos); }

/** @brief A value that is sometimes small, sometimes near a power of two, sometimes anything. */
std::uint64_t take_param(input &in) {
  const std::uint8_t shape = in.take_byte();
  const std::uint64_t raw = in.take_u64();
  switch (shape % 4U) {
  case 0:
    return 1U + raw % 16U;
  case 1: {
    const unsigned bit = (shape >> 2U) % 64U;
    return (std::uint64_t{1} << bit) + (raw % 3U) - 1U;
  }
  case 2:
    return 1U + raw % 1'000'000U;
  default:
    return raw;
  }
}

struct bucket_model {
  u128 capacity, refill, period, tokens, last;

  void refill_to(u128 now) {
    if (now <= last) {
      return;
    }
    const u128 periods = (now - last) / period;
    last += periods * period;
    tokens = std::min(capacity, tokens + periods * refill);
  }
};

/** @brief @p d is @p nanos exactly, or `duration::max()` when that is more than a duration holds (2^64 seconds). */
bool same(duration d, u128 nanos) {
  const u128 secs = nanos / duration::nanos_per_sec;
  if (secs >> 64U != 0) {
    return d == duration::max();
  }
  return d.as_secs() == static_cast<std::uint64_t>(secs) &&
         d.subsec_nanos() == static_cast<std::uint32_t>(nanos % duration::nanos_per_sec);
}

void run_bucket(input &in) {
  std::uint64_t capacity = take_param(in);
  std::uint64_t refill = take_param(in);
  std::uint64_t period = take_param(in) % time_limit;
  capacity = capacity == 0 ? 1 : capacity;
  refill = refill == 0 ? 1 : refill;
  period = period == 0 ? 1 : period;
  std::uint64_t now = in.take_u64() % (time_limit / 2);

  reloco::token_bucket b(capacity, refill, duration::from_nanos(period), at(now));
  bucket_model m{capacity, refill, period, capacity, now};
  RELOCO_FUZZ_CHECK(b.capacity() == capacity);

  while (in.size() > 0) {
    const std::uint8_t op = in.take_byte();
    now = std::min<std::uint64_t>(time_limit, now + take_param(in) % (std::uint64_t{1} << (op >> 2U) % 63U));
    const std::uint64_t n = (op & 0x80U) != 0 ? take_param(in) : 1U + in.take_byte() % 4U;
    m.refill_to(now);
    switch (op % 3U) {
    case 0: {
      const bool took = b.try_take(at(now), n);
      RELOCO_FUZZ_CHECK(took == (m.tokens >= n));
      if (took) {
        m.tokens -= n;
      }
      break;
    }
    case 1:
      RELOCO_FUZZ_CHECK(b.available(at(now)) == m.tokens);
      break;
    default: {
      const duration d = b.time_until(at(now), n);
      if (m.tokens >= n) {
        RELOCO_FUZZ_CHECK(d == duration{});
      } else if (n > capacity) {
        RELOCO_FUZZ_CHECK(d == duration::max());
      } else {
        // The first moment the model holds n tokens: the end of the period that brings the missing ones.
        const u128 missing = n - m.tokens;
        const u128 periods = (missing + refill - 1) / refill;
        const u128 wait = m.last + periods * period - now;
        RELOCO_FUZZ_CHECK(same(d, wait));
        if (now + wait < time_limit) {
          reloco::token_bucket later = b;
          RELOCO_FUZZ_CHECK(later.available(at(static_cast<std::uint64_t>(now + wait))) >= n);
          reloco::token_bucket earlier = b;
          RELOCO_FUZZ_CHECK(earlier.available(at(static_cast<std::uint64_t>(now + wait - 1))) < n);
        }
      }
      break;
    }
    }
  }
}

// ---- timer_queue ---------------------------------------------------------------------------------------------------

struct sleeper {
  int wakes = 0;
  static void wake(void *self) noexcept { ++static_cast<sleeper *>(self)->wakes; }
};

void run_timers(input &in) {
  reloco::timer_queue<8> q;
  std::array<sleeper, 64> sleepers{};
  std::vector<std::pair<std::uint64_t, std::size_t>> pending; // deadline, sleeper
  std::size_t next = 0;
  std::uint64_t now = 0;

  while (in.size() >= 2 && next < sleepers.size()) {
    const std::uint8_t op = in.take_byte();
    const std::uint64_t delta = in.take_byte();
    if ((op & 1U) == 0) {
      // A deadline around now: sometimes already past.
      const std::uint64_t deadline = now + delta >= 64 ? now + delta - 64 : 0;
      sleeper &s = sleepers[next];
      auto r = q.try_register(deadline, reloco::waker(&sleeper::wake, &s));
      if (pending.size() < 8) {
        RELOCO_FUZZ_CHECK_OK(r);
        pending.emplace_back(deadline, next);
      } else {
        RELOCO_FUZZ_CHECK(!r && r.error() == reloco::error::capacity_exceeded);
      }
      ++next;
    } else {
      // Sometimes backwards: the clock must not move back.
      const std::uint64_t tick = (op & 2U) != 0 ? now + delta : (now > delta ? now - delta : 0);
      const std::size_t woken = q.advance_to(tick);
      now = std::max(now, tick);
      RELOCO_FUZZ_CHECK(q.now() == now);
      std::size_t due = 0;
      for (auto it = pending.begin(); it != pending.end();) {
        if (it->first <= now) {
          ++due;
          it = pending.erase(it);
        } else {
          ++it;
        }
      }
      RELOCO_FUZZ_CHECK(woken == due);
    }
    RELOCO_FUZZ_CHECK(q.size() == pending.size());
    const auto nd = q.next_deadline();
    RELOCO_FUZZ_CHECK(nd.has_value() == !pending.empty());
    if (nd) {
      RELOCO_FUZZ_CHECK(*nd == std::min_element(pending.begin(), pending.end())->first);
    }
    for (std::size_t i = 0; i < next; ++i) {
      const bool is_pending = std::any_of(pending.begin(), pending.end(), [i](const auto &p) { return p.second == i; });
      // Each sleeper wakes once, when due; a rejected registration never wakes.
      RELOCO_FUZZ_CHECK(sleepers[i].wakes <= 1 && !(is_pending && sleepers[i].wakes != 0));
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  if (in.take_byte() % 2U == 0) {
    run_bucket(in);
  } else {
    run_timers(in);
  }
  return 0;
}
