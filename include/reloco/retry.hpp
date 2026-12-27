// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file retry.hpp
 * @brief Whether to try something again, and when: `retry_policy` for one task, and `circuit_breaker` for all that use
 * the same server. Neither waits, nor has a clock; `io/retry.hpp` does the whole thing on a reactor.
 *
 * @code
 * reloco::retry_options options;
 * options.deadline = reloco::duration::from_secs(30);       // for all attempts together
 *
 * reloco::retry_policy policy(options, now(), random_seed);
 * for (;;) {
 *   auto r = fetch();
 *   if (r) return r;
 *   auto pause = policy.next(r.error(), now());             // nothing: give up
 *   if (!pause.has_value()) return r;
 *   sleep_for(*pause);
 * }
 * @endcode
 *
 * Only try again what does no harm if it is done twice: an attempt that failed may have reached the other side.
 */

#include "backoff.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "guarded_mutex.hpp"
#include "instant.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "spin_lock.hpp"

#include <cstdint>

namespace reloco {

/** @brief Whether @p e may be gone the next time: the network, time, and what is busy; not what is wrong for good. */
[[nodiscard]] constexpr bool is_transient(error e) noexcept {
  switch (e) {
  case error::timed_out:
  case error::try_again:
  case error::busy:
  case error::broken_pipe:
  case error::connection_refused:
  case error::connection_reset:
  case error::connection_aborted:
  case error::not_connected:
  case error::host_unreachable:
  case error::network_unreachable:
  case error::network_down:
    return true;
  default:
    return false;
  }
}

struct retry_options {
  /** @brief The pauses, which grow, and how many there may be. */
  retry_backoff pauses{duration::from_millis(100), duration::from_secs(10), 5};
  /** @brief Each pause is a random part of what it could be, so that not all clients come back at the same time. */
  bool jitter{true};
  optional<duration> attempt_timeout{}; ///< For one attempt. Only `io/retry.hpp` looks at it.
  optional<duration> deadline{};        ///< For everything: no attempt begins, or goes on, after it.
  /** @brief Which errors are worth another attempt. */
  bool (*should_retry)(error) noexcept = &is_transient;
};

/** @brief The attempts of one task. */
class retry_policy {
public:
  /** @brief @p seed is a random number, or anything that differs between clients. */
  retry_policy(const retry_options &options, instant now, std::uint64_t seed) noexcept
      : options_(options), random_(seed) {
    if (options.deadline.has_value()) {
      end_ = now + *options.deadline;
    }
  }

  /** @brief How long to wait after an attempt has failed with @p e; nothing if that was the last one. */
  [[nodiscard]] optional<duration> next(error e, instant now) noexcept {
    if (!options_.should_retry(e)) {
      return nullopt;
    }
    const auto pause = options_.jitter ? options_.pauses.next_jittered(random_) : options_.pauses.next();
    if (pause.has_value() && end_.has_value() && now + *pause >= *end_) {
      return nullopt;
    }
    return pause;
  }
  /** @brief When an attempt that begins now has to end, if there is any such limit. */
  [[nodiscard]] optional<instant> limit(instant now) const noexcept {
    optional<instant> out = end_;
    if (options_.attempt_timeout.has_value()) {
      const instant own = now + *options_.attempt_timeout;
      if (!out.has_value() || own < *out) {
        out = own;
      }
    }
    return out;
  }
  /** @brief How often `next` has said to try again. */
  [[nodiscard]] std::uint32_t retries() const noexcept { return options_.pauses.retries(); }

private:
  retry_options options_;
  splitmix64 random_;
  optional<instant> end_{};
};

struct circuit_breaker_options {
  std::uint32_t failures{5};               ///< So many in a row open it.
  duration pause{duration::from_secs(30)}; ///< So long nobody tries.
};

/**
 * @brief Stops everybody from asking a server that does not answer. Any thread may use it.
 *
 * After some failures in a row it is open: `allow` says no, at once, which saves the callers the wait and the server
 * the load. After a pause it lets a single attempt through, and what comes of that decides whether it closes or stays
 * open for another pause.
 */
class circuit_breaker {
public:
  explicit circuit_breaker(const circuit_breaker_options &options = {}) noexcept : options_(options) {}

  /** @brief Whether to try. If so, say what came of it with `succeeded` or `failed`. */
  [[nodiscard]] bool allow(instant now) const noexcept {
    auto s = state_.lock();
    if (s->failures < options_.failures) {
      return true;
    }
    if (now < s->until) {
      return false;
    }
    s->until = now + options_.pause; // this one alone; another if it says nothing for that long
    return true;
  }
  void succeeded() const noexcept { state_.lock()->failures = 0; }
  void failed(instant now) const noexcept {
    auto s = state_.lock();
    if (s->failures < options_.failures) {
      ++s->failures;
    }
    if (s->failures >= options_.failures) {
      s->until = now + options_.pause;
    }
  }
  /** @brief Whether it keeps attempts away. */
  [[nodiscard]] bool is_open() const noexcept { return state_.lock()->failures >= options_.failures; }

private:
  struct state {
    std::uint32_t failures{0};
    instant until{};
  };
  circuit_breaker_options options_;
  guarded_mutex<state, spin_lock> state_{};
};

} // namespace reloco
