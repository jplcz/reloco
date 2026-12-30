// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file random.hpp
 * @brief Small, fast, deterministic pseudo-random generators
 * (`splitmix64`, `xoshiro256ss`, `pcg32`) and unbiased range helpers,
 * `noexcept` and independent of `<random>`.
 *
 * - `splitmix64`: 64 bits of state, excellent avalanche. Used to expand
 *   one 64-bit seed into wider state, and fine on its own when 64 bits of
 *   state is enough.
 * - `xoshiro256ss` (xoshiro256**): 256 bits of state, period 2^256 - 1,
 *   passes BigCrush and PractRand. The general-purpose default. `jump()`
 *   advances by 2^128 steps, giving non-overlapping parallel streams.
 * - `pcg32` (PCG-XSH-RR 64/32): 64 bits of state plus a stream selector,
 *   32-bit output. Smallest, and two different `sequence` values give
 *   independent streams from the same seed.
 *
 * None of them is cryptographically secure: never use them for keys,
 * nonces or anything a security boundary depends on. They are for test
 * data, fault-injection and retry jitter, hash seeding, sampling and
 * simulations. Every generator is seeded explicitly (the same seed gives
 * the same sequence on every platform); draw a seed from a hardware or
 * OS source when unpredictability matters (structo's `prng.hpp` adds
 * `from_hw_rng` factories for that).
 *
 * Each generator also meets the standard UniformRandomBitGenerator
 * requirements (`result_type`, `min()`, `max()`, `operator()`), so it
 * plugs into `<algorithm>` and `<random>` where those are available.
 *
 * The helpers take any of them:
 *
 * @code
 * reloco::xoshiro256ss rng(42);
 * const std::uint64_t die = reloco::uniform_below(rng, 6) + 1; // 1..6, no modulo bias
 * const std::int32_t delay = reloco::uniform_in(rng, -50, 50);  // inclusive
 * const bool rare = reloco::bernoulli(rng, 1, 1000);           // one time in 1000
 * reloco::shuffle(reloco::span<int>(items), rng);
 * @endcode
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {
[[nodiscard]] constexpr std::uint64_t rotl64(std::uint64_t x, int k) noexcept {
  return (x << k) | (x >> ((64 - k) & 63));
}
[[nodiscard]] constexpr std::uint32_t rotr32(std::uint32_t x, int k) noexcept {
  return (x >> k) | (x << ((32 - k) & 31));
}
} // namespace detail

/** @brief SplitMix64. */
class splitmix64 {
public:
  using result_type = std::uint64_t;

  constexpr explicit splitmix64(std::uint64_t seed) noexcept : state_(seed) {}

  [[nodiscard]] constexpr std::uint64_t next() noexcept {
    state_ += 0x9E3779B97F4A7C15ULL;
    std::uint64_t z = state_;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }

  [[nodiscard]] static constexpr result_type min() noexcept { return 0; }
  [[nodiscard]] static constexpr result_type max() noexcept { return std::numeric_limits<result_type>::max(); }
  constexpr result_type operator()() noexcept { return next(); }

private:
  std::uint64_t state_{};
};

/** @brief xoshiro256**. */
class xoshiro256ss {
public:
  using result_type = std::uint64_t;

  /** @brief Seeds the 256-bit state from @p seed through `splitmix64`, as the reference implementation advises. */
  constexpr explicit xoshiro256ss(std::uint64_t seed) noexcept : state_(expand_seed(seed)) {}

  /** @brief Uses @p state as is (for example, words drawn from a hardware generator). It must not be all zero. */
  [[nodiscard]] static constexpr xoshiro256ss from_state(const array<std::uint64_t, 4> &state) noexcept {
    RELOCO_ASSERT((state[0] | state[1] | state[2] | state[3]) != 0,
                  "xoshiro256ss: the all-zero state is a fixed point");
    return xoshiro256ss(state, 0);
  }

  [[nodiscard]] constexpr std::uint64_t next() noexcept {
    const std::uint64_t result = detail::rotl64(state_[1] * 5, 7) * 9;
    const std::uint64_t t = state_[1] << 17;
    state_[2] ^= state_[0];
    state_[3] ^= state_[1];
    state_[1] ^= state_[2];
    state_[0] ^= state_[3];
    state_[2] ^= t;
    state_[3] = detail::rotl64(state_[3], 45);
    return result;
  }

  /** @brief Advances by 2^128 calls of `next()`: copies jumped 0, 1, 2... times give non-overlapping streams. */
  constexpr void jump() noexcept {
    constexpr array<std::uint64_t, 4> polynomial{0x180EC6D33CFD0ABAULL, 0xD5A61266F0C9392CULL, 0xA9582618E03FC9AAULL,
                                                 0x39ABDC4529B1661CULL};
    array<std::uint64_t, 4> acc{};
    for (const std::uint64_t word : polynomial) {
      for (int bit = 0; bit < 64; ++bit) {
        if ((word & (std::uint64_t{1} << bit)) != 0) {
          for (std::size_t i = 0; i < 4; ++i)
            acc[i] ^= state_[i];
        }
        (void)next();
      }
    }
    state_ = acc;
  }

  [[nodiscard]] static constexpr result_type min() noexcept { return 0; }
  [[nodiscard]] static constexpr result_type max() noexcept { return std::numeric_limits<result_type>::max(); }
  constexpr result_type operator()() noexcept { return next(); }

private:
  constexpr xoshiro256ss(const array<std::uint64_t, 4> &state, int) noexcept : state_(state) {}

  [[nodiscard]] static constexpr array<std::uint64_t, 4> expand_seed(std::uint64_t seed) noexcept {
    splitmix64 sm(seed);
    array<std::uint64_t, 4> state{};
    for (auto &word : state)
      word = sm.next();
    return state;
  }

  array<std::uint64_t, 4> state_{};
};

/** @brief PCG-XSH-RR 64/32. */
class pcg32 {
public:
  using result_type = std::uint32_t;

  /** @brief Seeds with @p seed on stream @p sequence; different sequences give independent streams. */
  constexpr explicit pcg32(std::uint64_t seed, std::uint64_t sequence = 1) noexcept
      : state_(0), inc_((sequence << 1) | 1U) {
    (void)next();
    state_ += seed;
    (void)next();
  }

  [[nodiscard]] constexpr std::uint32_t next() noexcept {
    const std::uint64_t old_state = state_;
    state_ = old_state * 6364136223846793005ULL + inc_;
    // PCG keeps the low 32 bits of the xorshift on purpose.
    const auto xorshifted = static_cast<std::uint32_t>((((old_state >> 18) ^ old_state) >> 27) & 0xFFFFFFFFU);
    const auto rot = static_cast<int>(old_state >> 59);
    return detail::rotr32(xorshifted, rot);
  }

  [[nodiscard]] static constexpr result_type min() noexcept { return 0; }
  [[nodiscard]] static constexpr result_type max() noexcept { return std::numeric_limits<result_type>::max(); }
  constexpr result_type operator()() noexcept { return next(); }

private:
  std::uint64_t state_{};
  std::uint64_t inc_{};
};

/** @brief 64 random bits from @p rng: one draw from a 64-bit generator, two from a 32-bit one. */
template <typename Rng> [[nodiscard]] constexpr std::uint64_t next_u64(Rng &rng) noexcept {
  using R = decltype(rng.next());
  static_assert(std::is_unsigned_v<R> && (sizeof(R) == 4 || sizeof(R) == 8),
                "reloco random helpers need a generator whose next() returns 32 or 64 random bits");
  if constexpr (sizeof(R) == 8) {
    return rng.next();
  } else {
    const std::uint64_t high = rng.next();
    return (high << 32) | rng.next();
  }
}

/** @brief A uniform value in `[0, bound)`, without modulo bias. @p bound must not be 0. */
template <typename Rng> [[nodiscard]] constexpr std::uint64_t uniform_below(Rng &rng, std::uint64_t bound) noexcept {
  RELOCO_ASSERT(bound != 0, "uniform_below: empty range");
  // Reject the low (2^64 mod bound) values so every residue is equally likely; fewer than half are ever rejected.
  const std::uint64_t threshold = (0 - bound) % bound;
  for (;;) {
    const std::uint64_t r = next_u64(rng);
    if (r >= threshold)
      return r % bound;
  }
}

/** @brief A uniform integer in the inclusive range `[lo, hi]`. Requires `lo <= hi`. */
template <typename Rng, typename Int, std::enable_if_t<std::is_integral_v<Int> && !std::is_same_v<Int, bool>, int> = 0>
[[nodiscard]] constexpr Int uniform_in(Rng &rng, Int lo, Int hi) noexcept {
  RELOCO_ASSERT(!(hi < lo), "uniform_in: lo > hi");
  using U = std::make_unsigned_t<Int>;
  const auto span_minus_one = static_cast<std::uint64_t>(static_cast<U>(static_cast<U>(hi) - static_cast<U>(lo)));
  const std::uint64_t offset = span_minus_one == std::numeric_limits<std::uint64_t>::max()
                                   ? next_u64(rng)
                                   : uniform_below(rng, span_minus_one + 1);
  return static_cast<Int>(static_cast<U>(static_cast<U>(lo) + static_cast<U>(offset)));
}

/** @brief `true` with probability @p part / @p of, exactly. @p of is not 0. */
template <typename Rng>
[[nodiscard]] constexpr bool bernoulli(Rng &rng, std::uint64_t part, std::uint64_t of) noexcept {
  return uniform_below(rng, of) < part;
}

#ifdef RELOCO_ENABLE_FLOAT
/** @brief A uniform `double` in `[0, 1)`, with 53 random bits. */
template <typename Rng> [[nodiscard]] constexpr double uniform_unit(Rng &rng) noexcept {
  return static_cast<double>(next_u64(rng) >> 11) * 0x1.0p-53;
}

/** @brief `true` with probability @p p (clamped to [0, 1]). */
template <typename Rng> [[nodiscard]] constexpr bool bernoulli(Rng &rng, double p) noexcept {
  return uniform_unit(rng) < p;
}
#endif

/** @brief Shuffles @p items in place (Fisher-Yates); every permutation is equally likely. */
template <typename T, typename Rng> constexpr void shuffle(span<T> items, Rng &rng) noexcept {
  static_assert(std::is_nothrow_swappable_v<T>, "shuffle: T must be nothrow-swappable");
  for (std::size_t i = items.size(); i > 1; --i) {
    const auto j = static_cast<std::size_t>(uniform_below(rng, i));
    if (j != i - 1) // swapping an element with itself would self-move-assign it
      items.swap_at(i - 1, j);
  }
}

} // namespace reloco
