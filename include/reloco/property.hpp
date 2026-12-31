// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file property.hpp
 * @brief Property testing: checks what should hold for all inputs with many random ones, and makes the first that fails
 * as small as it can (Rust's `proptest`, Haskell's QuickCheck).
 *
 * @code
 * reloco::array<std::uint64_t, 512> choices;                                 // what a run may ask for, twice
 * const auto r = reloco::property::check(choices, [](reloco::property::source &any) noexcept {
 *   reloco::inline_vector<int, 64> v;
 *   while (any.more() && v.try_push_back(any.in(-1000, 1000))) {}
 *   sort(v);
 *   if (any.last()) { print(v); }                                            // only for the smallest failure
 *   return is_sorted(v);
 * });
 * EXPECT_TRUE(r) << r.seed;
 * @endcode
 *
 * A property is a function that takes its inputs from a `source` and says whether all is well, as a `bool` or a
 * `result`. It must do the same whenever it gets the same inputs.
 *
 * - Numbers are often small, or at the ends of their range, where most mistakes are.
 * - `check` makes an input smaller by changing the answers of the source, not the values made of them. So every type
 *   gets smaller by itself, and what the property promises about its inputs stays true. Answers get smaller, which is
 *   nearer to 0 (or to what is nearest to it in the range), to `false` and to the first item; and there are fewer.
 * - Make lists with `more()`: then single items can be taken out.
 * - `r.choices` are the answers of the smallest failure. `replay` gives them to the property again.
 * - A failed assertion or a crash ends the program, and nothing is made smaller. Print `any.seed()` first; a check
 *   with this `options::seed` begins with the same input.
 * - A fuzzer can look for inputs too: `check_bytes`.
 *
 * It does not allocate, and needs neither exceptions nor an operating system: tests on a device can use it.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco::property {

struct options {
  std::uint64_t seed{0x7E57AB1E}; ///< Of the first run. The same seed gives the same runs.
  std::uint32_t runs{256};        ///< With inputs that the property did not refuse.
  std::uint32_t shrinks{20000};   ///< How many smaller inputs may be tried after a failure.
};

enum class outcome : std::uint8_t {
  held,     ///< In all runs.
  failed,   ///< See `report::seed` and `choices`.
  gave_up,  ///< Too many inputs were refused (`source::assume`), or asked for more than there is room for.
  unstable, ///< It failed, but not when it got the same input again.
};

/** @brief What `check` found. True if the property held. */
struct RELOCO_POINTER report {
  outcome what{outcome::held};
  std::uint32_t runs{0};               ///< That were counted, the failed one too.
  std::uint32_t refused{0};            ///< Inputs that were not.
  std::uint64_t seed{0};               ///< Of the run that failed first: `options::seed` to begin with it.
  span<const std::uint64_t> choices{}; ///< The answers of the smallest failure, in the caller's memory.
  explicit operator bool() const noexcept { return what == outcome::held; }
};

class source;

namespace detail {
struct engine;
}

/** @brief Gives a property its inputs. */
class source {
public:
  source(const source &) = delete;
  source &operator=(const source &) = delete;

  /** @brief A number from 0 to @p most, all included. */
  [[nodiscard]] std::uint64_t up_to(std::uint64_t most) noexcept {
    if (used_ == memory_.size()) {
      out_of_room_ = true;
      return 0;
    }
    std::uint64_t v = 0;
    if (used_ < given_) {
      v = memory_[used_];
      v = v < most ? v : most;
    } else if (from_bytes_) {
      v = taken(most);
    } else if (random_) {
      v = drawn(most);
    }
    memory_[used_++] = v;
    return v;
  }
  /** @brief A number from @p low to @p high, both included. The simplest is the one nearest to 0. */
  template <typename Int> [[nodiscard]] Int in(Int low, Int high) noexcept {
    static_assert(std::is_integral_v<Int> && !std::is_same_v<Int, bool> && sizeof(Int) <= 8);
    RELOCO_ASSERT(low <= high, "property: an empty range");
    // As distances from `low`, modulo 2^64: any range of any type fits.
    const std::uint64_t base = static_cast<std::uint64_t>(low);
    const std::uint64_t all = static_cast<std::uint64_t>(high) - base;
    std::uint64_t zero = 0;
    if constexpr (std::is_signed_v<Int>) {
      zero = low >= 0 ? 0 : high <= 0 ? all : std::uint64_t{0} - base;
    }
    const std::uint64_t below = zero;
    const std::uint64_t above = all - zero;
    const std::uint64_t both = below < above ? below : above;
    const std::uint64_t v = up_to(all);
    std::uint64_t at = 0;
    if (v / 2U < both || (v / 2U == both && v % 2U == 0)) { // 0, 1, -1, 2, -2, and so on
      at = v % 2U != 0 ? zero + (v / 2U + 1U) : zero - v / 2U;
    } else { // only one side is left
      at = above > below ? v : all - v;
    }
    return static_cast<Int>(base + at);
  }
  /** @brief Any value of an integer type. */
  template <typename Int> [[nodiscard]] Int any() noexcept {
    return in(std::numeric_limits<Int>::min(), std::numeric_limits<Int>::max());
  }
  /** @brief True in about @p in_favor of @p of cases. The simplest is false. */
  [[nodiscard]] bool chance(std::uint32_t in_favor, std::uint32_t of) noexcept {
    RELOCO_ASSERT(of != 0 && in_favor <= of, "property: not a probability");
    if (in_favor == 0 || in_favor == of) {
      return in_favor != 0;
    }
    if (random_ && used_ >= given_ && used_ < memory_.size()) { // even, unlike the numbers of up_to()
      const std::uint64_t v = uniform_below(*random_, of) < in_favor ? 1U : 0U;
      memory_[used_++] = v;
      return v != 0;
    }
    return up_to(1) != 0;
  }
  [[nodiscard]] bool boolean() noexcept { return chance(1, 2); }
  /** @brief Whether to add another item to a list, which gets about @p usual of them. */
  [[nodiscard]] bool more(std::uint32_t usual = 8) noexcept { return chance(usual, usual + 1U); }
  /** @brief One of @p items, of which there is at least one. The simplest is the first. */
  template <typename T> [[nodiscard]] const T &pick(span<T> items RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_ASSERT(!items.empty(), "property: nothing to pick from");
    return items[static_cast<std::size_t>(up_to(items.size() - 1U))];
  }
  /** @brief Bytes that may have any value. */
  void fill(span<std::byte> out) noexcept {
    for (std::byte &b : out) {
      b = static_cast<std::byte>(up_to(0xFF));
    }
  }

  /** @brief Says that the input is of no use unless @p useful, which it returns: end the run then, whatever with. It is
   * better to make only useful inputs, as this gives up if most are not. */
  bool assume(bool useful) noexcept {
    refused_ = refused_ || !useful;
    return useful;
  }

  /** @brief Of this run. */
  [[nodiscard]] std::uint64_t seed() const noexcept { return seed_; }
  /** @brief This is the smallest failure, for the last time: the property may tell what it got. */
  [[nodiscard]] bool last() const noexcept { return last_; }

private:
  friend struct detail::engine;
  source(span<std::uint64_t> memory RELOCO_LIFETIMEBOUND, std::size_t given, std::uint64_t seed) noexcept
      : memory_(memory), given_(given), seed_(seed) {}

  /** @brief A random number: often small, or at the ends. */
  [[nodiscard]] std::uint64_t drawn(std::uint64_t most) noexcept {
    xoshiro256ss &random = *random_;
    const std::uint64_t kind = uniform_below(random, 16);
    if (kind == 0) {
      const std::uint64_t close = uniform_below(random, 3);
      return close < most ? most - close : 0;
    }
    if (kind < 6) { // of a random length
      const unsigned bits = static_cast<unsigned>(uniform_below(random, 64)) + 1U;
      const std::uint64_t v = random.next() >> (64U - bits);
      if (v <= most) {
        return v;
      }
    }
    return most == std::numeric_limits<std::uint64_t>::max() ? random.next() : uniform_below(random, most + 1U);
  }
  /** @brief A number of the bytes that a fuzzer made; 0 after their end. */
  [[nodiscard]] std::uint64_t taken(std::uint64_t most) noexcept {
    std::uint64_t v = 0;
    for (std::uint64_t left = most; left != 0; left >>= 8U) {
      const bool there = !bytes_.empty();
      v = v << 8U | (there ? std::to_integer<std::uint64_t>(bytes_[0]) : 0U);
      bytes_ = there ? bytes_.subspan(1) : bytes_;
    }
    return most == std::numeric_limits<std::uint64_t>::max() ? v : v % (most + 1U);
  }

  span<std::uint64_t> memory_;
  std::size_t given_; // of the numbers in memory_, before it is written
  std::size_t used_{0};
  std::uint64_t seed_;
  optional<xoshiro256ss> random_{};
  span<const std::byte> bytes_{};
  bool from_bytes_{false};
  bool out_of_room_{false};
  bool refused_{false};
  bool last_{false};
};

namespace detail {

/** @brief A property of any type, that says true if all is well. */
using erased = function_ref<bool(source &)>;

template <typename Result> [[nodiscard]] bool is_well(const Result &r) noexcept {
  if constexpr (std::is_same_v<Result, bool>) {
    return r;
  } else {
    return r.has_value();
  }
}

/** @brief `check` without the type of the property. */
struct engine {
  enum class verdict : std::uint8_t { well, bad, void_ };

  span<std::uint64_t> best; // the smallest failure
  span<std::uint64_t> next; // what is tried
  erased body;
  std::size_t size{0};      // of best
  std::size_t next_size{0}; // what the last run used
  std::uint64_t seed{0};
  std::uint32_t left{0}; // smaller inputs to try
  std::uint32_t runs{0};
  std::uint32_t refused{0};
  outcome what{outcome::held};

  engine(span<std::uint64_t> memory RELOCO_LIFETIMEBOUND, erased f RELOCO_LIFETIMEBOUND) noexcept
      : best(memory.first(memory.size() / 2U)), next(memory.last(memory.size() / 2U)), body(f) {}

  [[nodiscard]] verdict finish(source &s) noexcept {
    const bool well = body(s);
    next_size = s.used_;
    return s.refused_ || s.out_of_room_ ? verdict::void_ : well ? verdict::well : verdict::bad;
  }
  [[nodiscard]] verdict random_run() noexcept {
    source s(next, 0, seed);
    s.random_.emplace(seed);
    return finish(s);
  }
  [[nodiscard]] verdict byte_run(span<const std::byte> bytes) noexcept {
    source s(next, 0, 0);
    s.from_bytes_ = true;
    s.bytes_ = bytes;
    return finish(s);
  }
  /** @brief With the first @p given numbers of `next`; what is missing is 0. */
  [[nodiscard]] verdict replay(std::size_t given, bool last = false) noexcept {
    source s(next, given, seed);
    s.last_ = last;
    return finish(s);
  }

  void keep() noexcept {
    size = next_size;
    for (std::size_t i = 0; i < size; ++i) {
      best[i] = next[i];
    }
  }
  /** @brief What was used last is shorter than `best`, or as long and its first difference is smaller. */
  [[nodiscard]] bool simpler() const noexcept {
    if (next_size != size) {
      return next_size < size;
    }
    for (std::size_t i = 0; i < size; ++i) {
      if (next[i] != best[i]) {
        return next[i] < best[i];
      }
    }
    return false;
  }
  /** @brief Whether `next` still fails and is simpler; then it is the new `best`. */
  [[nodiscard]] bool improves(std::size_t given) noexcept {
    if (left == 0) {
      return false;
    }
    --left;
    if (replay(given) != verdict::bad || !simpler()) {
      return false;
    }
    keep();
    return true;
  }
  /** @brief `next` becomes `best` without @p count numbers from @p at on. @return How many it has. */
  std::size_t copy_without(std::size_t at, std::size_t count) noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < size; ++i) {
      if (i < at || i - at >= count) {
        next[n++] = best[i];
      }
    }
    return n;
  }

  /** @brief Takes out runs of numbers, long ones first. */
  bool remove_some() noexcept {
    bool better = false;
    for (std::size_t count = size; count != 0; count = count > 8U ? count / 2U : count - 1U) {
      for (std::size_t end = size; end >= count && left != 0;) { // the last ones first: less depends on them
        const std::size_t n = copy_without(end - count, count);
        better = improves(n) || better;
        end = end - 1U < size ? end - 1U : size;
      }
    }
    return better;
  }
  /** @brief Takes out numbers and makes one before them smaller, which may be how many there are. */
  bool remove_counted() noexcept {
    bool better = false;
    for (std::size_t i = 0; i < size && left != 0; ++i) {
      for (std::size_t at = i + 1U; at < size && at - i <= 32U && best[i] != 0; ++at) {
        for (std::size_t count = 1; count <= 4U && at < size && best[i] != 0; ++count) {
          const std::size_t n = copy_without(at, count);
          --next[i];
          if (improves(n)) {
            better = true;
            count = 0; // the same again
          }
        }
      }
    }
    return better;
  }
  [[nodiscard]] bool improves_with(std::size_t at, std::uint64_t value) noexcept {
    const std::size_t n = copy_without(size, 0);
    next[at] = value;
    return improves(n);
  }
  /** @brief Makes single numbers smaller. */
  bool lower_each() noexcept {
    bool better = false;
    for (std::size_t i = 0; i < size && left != 0; ++i) {
      if (best[i] == 0) {
        continue;
      }
      if (improves_with(i, 0)) {
        better = true;
        continue;
      }
      std::uint64_t too_small = 0;
      while (i < size && best[i] > too_small && best[i] - too_small > 1U && left != 0) {
        const std::uint64_t half = too_small + (best[i] - too_small) / 2U;
        if (improves_with(i, half)) {
          better = true;
        } else {
          too_small = half;
        }
      }
      // Halves miss what only some numbers fail for, as those that end with 7.
      for (std::uint64_t v = 1; v <= 16U && i < size && v < best[i]; ++v) {
        better = improves_with(i, v) || better;
      }
      // The numbers of a range alternate between two sides: the same one, nearer.
      while (i < size && best[i] > 1U && improves_with(i, best[i] - 2U)) {
        better = true;
      }
    }
    return better;
  }
  /** @brief Puts smaller numbers first, and moves value from one number to a later one. */
  bool reorder() noexcept {
    bool better = false;
    for (std::size_t i = 0; i + 1U < size && left != 0; ++i) {
      for (std::size_t j = i + 1U; j < size && j - i <= 8U; ++j) {
        if (best[j] < best[i]) {
          const std::size_t n = copy_without(size, 0);
          next[i] = best[j];
          next[j] = best[i];
          better = improves(n) || better;
        }
      }
    }
    return better;
  }
  void shrink() noexcept {
    for (bool better = true; better && left != 0;) {
      better = remove_some();
      better = lower_each() || better;
      better = remove_counted() || better;
      better = reorder() || better;
    }
  }

  /** @brief Makes the failure in `next` as small as it can, and shows it to the property for the last time. */
  void explain(std::uint32_t shrinks) noexcept {
    keep();
    left = shrinks;
    what = outcome::unstable;
    if (replay(next_size) != verdict::bad) { // it has all numbers still
      return;
    }
    shrink();
    const std::size_t n = copy_without(size, 0);
    if (replay(n, true) == verdict::bad) {
      what = outcome::failed;
    }
  }

  void check(const options &o) noexcept {
    splitmix64 seeds(o.seed);
    for (seed = o.seed; runs < o.runs; seed = seeds.next()) {
      const verdict v = random_run();
      if (v == verdict::void_) {
        if (++refused / 10U > o.runs) {
          what = outcome::gave_up;
          return;
        }
        continue;
      }
      ++runs;
      if (v == verdict::bad) {
        explain(o.shrinks);
        return;
      }
    }
  }
};

/** @brief The result of @p e, whose memory was @p choices. */
[[nodiscard]] inline report report_of(const engine &e,
                                      span<const std::uint64_t> choices RELOCO_LIFETIMEBOUND) noexcept {
  report r;
  r.what = e.what;
  r.runs = e.runs;
  r.refused = e.refused;
  if (e.what == outcome::failed || e.what == outcome::unstable) {
    r.seed = e.seed;
    r.choices = choices.first(e.size);
  }
  return r;
}

} // namespace detail

/**
 * @brief Runs @p property with many inputs from a `source`. If it fails, tries smaller ones, and in the end once more
 * the smallest that fails, with `source::last()`.
 *
 * @param choices room for the answers of a source, twice: 512 are enough for 256 numbers in one input.
 * @param property a `noexcept` function of `source &` that returns a `bool`, or a `result`, which has a value if all
 * is well.
 */
template <typename Property>
[[nodiscard]] report check(span<std::uint64_t> choices RELOCO_LIFETIMEBOUND, Property &&property,
                           const options &o = {}) noexcept {
  static_assert(std::is_nothrow_invocable_v<Property &, source &>, "property: it must be callable noexcept");
  auto body = [&property](source &s) noexcept { return detail::is_well(property(s)); };
  detail::engine e(choices, detail::erased(body));
  e.check(o);
  return detail::report_of(e, choices);
}

/**
 * @brief Runs @p property once with the input that @p bytes stand for, for a fuzzer. False if it fails; then
 * `replay(choices.first(used), property)` does the same.
 */
template <typename Property>
[[nodiscard]] report check_bytes(span<const std::byte> bytes, span<std::uint64_t> choices RELOCO_LIFETIMEBOUND,
                                 Property &&property, std::uint32_t shrinks = 0) noexcept {
  static_assert(std::is_nothrow_invocable_v<Property &, source &>, "property: it must be callable noexcept");
  auto body = [&property](source &s) noexcept { return detail::is_well(property(s)); };
  detail::engine e(choices, detail::erased(body));
  const auto v = e.byte_run(bytes);
  if (v == detail::engine::verdict::void_) {
    e.refused = 1;
  } else {
    e.runs = 1;
  }
  if (v == detail::engine::verdict::bad) {
    e.explain(shrinks);
  }
  return detail::report_of(e, choices);
}

/**
 * @brief Runs @p property once with the answers of an earlier `report`, which may be written in a test that keeps a
 * mistake from coming back. @return Whether it held.
 */
template <typename Property>
[[nodiscard]] bool replay(span<const std::uint64_t> choices, span<std::uint64_t> memory, Property &&property) noexcept {
  static_assert(std::is_nothrow_invocable_v<Property &, source &>, "property: it must be callable noexcept");
  auto body = [&property](source &s) noexcept { return detail::is_well(property(s)); };
  detail::engine e(memory, detail::erased(body));
  RELOCO_ASSERT(choices.size() <= e.next.size(), "property: too little memory for these choices");
  for (std::size_t i = 0; i < choices.size(); ++i) {
    e.next[i] = choices[i];
  }
  return e.replay(choices.size(), true) != detail::engine::verdict::bad;
}

} // namespace reloco::property
