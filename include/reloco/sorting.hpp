// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sorting.hpp
 * @brief Sorting where `span::sort` does too much: numbers without comparing them, sorted parts into one, and only the
 * best few of many. In memory of the caller, without recursion.
 *
 * @code
 * reloco::radix_sort(ids, scratch, counts);                         // numbers; scratch: as long as ids
 * reloco::radix_sort_by_key(events, scratch, counts, [](const event &e) { return e.time; });   // equal ones keep
 *                                                                                              // their order
 * reloco::run_merger<record, by_name> all(runs, memory);            // each of runs is a sorted span
 * while (auto r = all.peek()) {
 *   write(*r);
 *   all.pop();
 *   if (all.has_run_dry()) all.refill(read_more(all.last_run()));   // such as from a file: an external sort
 * }
 *
 * reloco::top_n<score> best(room);                                  // as many as there is room for
 * for (const score &s : scores) best.add(s);
 * for (const score &s : best.sorted()) ...                          // the largest first
 * @endcode
 *
 * To sort with many processors, see `work_pool.hpp`.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief Where `radix_sort` counts. */
using radix_counts = array<std::size_t, 256>;

/**
 * @brief Sorts @p all by `key(element)`, any integer or enumeration, without comparing: in time proportional to the
 * number of elements and the bytes of a key, of which it skips those that are the same everywhere. Elements with the
 * same key keep their order. @p scratch has to be as long as @p all; what is in it afterwards does not matter.
 */
template <typename T, typename Key>
void radix_sort_by_key(span<T> all, span<T> scratch, radix_counts &counts, const Key &key) noexcept {
  static_assert(std::is_nothrow_move_assignable_v<T>, "radix_sort: moving an element has to be noexcept");
  using raw = std::decay_t<decltype(key(std::declval<const T &>()))>;
  static_assert(std::is_integral_v<raw> || std::is_enum_v<raw>, "radix_sort: the key is an integer");
  RELOCO_ASSERT(scratch.size() >= all.size(), "radix_sort: scratch is too short");
  using number =
      typename std::conditional_t<std::is_enum_v<raw>, std::underlying_type<raw>, std::enable_if<true, raw>>::type;
  const auto digit = [&key](const T &element, unsigned shift) noexcept -> std::size_t {
    const auto signed_key = static_cast<number>(key(element));
    std::uint64_t bits = static_cast<std::uint64_t>(signed_key);
    if constexpr (std::is_signed_v<number>) {
      bits ^= std::uint64_t{1} << (sizeof(number) * 8U - 1U); // the negative ones first
    }
    return static_cast<std::size_t>(bits >> shift & 0xFFU);
  };
  span<T> from = all;
  span<T> to = scratch.first(all.size());
  for (unsigned shift = 0; shift < sizeof(number) * 8U && all.size() > 1; shift += 8U) {
    counts.as_span().fill(0);
    for (const T &element : from) {
      ++counts[digit(element, shift)];
    }
    if (counts[digit(from[0], shift)] == from.size()) {
      continue;
    }
    std::size_t before = 0;
    for (std::size_t &count : counts) {
      const std::size_t here = count;
      count = before;
      before += here;
    }
    for (T &element : from) {
      const std::size_t place = counts[digit(element, shift)]++;
      to[place] = std::move(element);
    }
    std::swap(from, to);
  }
  if (from.data() != all.data()) {
    for (std::size_t i = 0; i < all.size(); ++i) {
      all[i] = std::move(from[i]);
    }
  }
}

/** @brief Sorts numbers; see `radix_sort_by_key`. */
template <typename T> void radix_sort(span<T> all, span<T> scratch, radix_counts &counts) noexcept {
  radix_sort_by_key(all, scratch, counts, [](const T &value) noexcept { return value; });
}

/**
 * @brief One sorted sequence out of many, element by element, with about log2(number of runs) comparisons for each.
 * Of equal elements those of an earlier run come first.
 *
 * The runs may be parts of longer ones: right after `pop` has taken the last element of one, `has_run_dry()` is true,
 * and `refill` can give it more. A run that is dry at the next `peek` is over.
 */
template <typename T, typename Less = std::less<T>> class RELOCO_POINTER run_merger {
public:
  /** @brief Takes elements off the front of each of @p runs, whose spans it changes. @p memory has a number for each.
   */
  run_merger(span<span<const T>> runs RELOCO_LIFETIMEBOUND, span<std::uint32_t> memory RELOCO_LIFETIMEBOUND,
             Less less = Less()) noexcept
      : runs_(runs), losers_(memory.first(runs.size())), less_(std::move(less)) {
    RELOCO_ASSERT(runs.size() < none, "run_merger: too many runs");
    losers_.fill(none);
    for (std::size_t i = runs_.size(); i != 0; --i) {
      play(static_cast<std::uint32_t>(i - 1U));
    }
  }
  /** @brief The next element; none at the end. */
  [[nodiscard]] optional<const T &> peek() noexcept {
    if (moved_) {
      moved_ = false;
      play(winner_);
    }
    if (winner_ == none || runs_[winner_].empty()) {
      return {};
    }
    return optional<const T &>(runs_[winner_][0]);
  }
  /** @brief Goes on behind the element that `peek` gave. */
  void pop() noexcept {
    if (peek()) {
      runs_[winner_] = runs_[winner_].subspan(1);
      moved_ = true;
    }
  }
  /** @brief Whether the last `pop` took the last element of its run. */
  [[nodiscard]] bool has_run_dry() const noexcept { return moved_ && runs_[winner_].empty(); }
  /** @brief The number of the run that the last `pop` took from. */
  [[nodiscard]] std::size_t last_run() const noexcept { return winner_; }
  /** @brief More of the run that the last `pop` took from, which `has_run_dry()`; none of it less than what was before.
   */
  void refill(span<const T> more RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSERT(has_run_dry(), "run_merger: only what has just run dry can be refilled");
    runs_[winner_] = more;
  }

private:
  static constexpr std::uint32_t none = ~std::uint32_t{0};
  [[nodiscard]] bool is_before(std::uint32_t a, std::uint32_t b) const noexcept {
    if (runs_[a].empty() || runs_[b].empty()) {
      return !runs_[a].empty() || (runs_[b].empty() && a < b);
    }
    const T &x = runs_[a][0];
    const T &y = runs_[b][0];
    return less_(x, y) || (a < b && !less_(y, x));
  }
  /** @brief Run @p i plays against those that lost on its way to the top; at the beginning it may have to wait there.
   */
  void play(std::uint32_t i) noexcept {
    for (std::size_t at = (runs_.size() + i) / 2U; at != 0; at /= 2U) {
      if (losers_[at] == none) {
        losers_[at] = i;
        return;
      }
      if (is_before(losers_[at], i)) {
        std::swap(losers_[at], i);
      }
    }
    winner_ = i;
  }

  span<span<const T>> runs_;
  span<std::uint32_t> losers_;
  Less less_;
  std::uint32_t winner_{none};
  bool moved_{false};
};

/** @brief The largest elements of a sequence, as many as there is room for, in one pass. With `std::greater<T>` as
 * @p Less the smallest. */
template <typename T, typename Less = std::less<T>> class RELOCO_POINTER top_n {
public:
  explicit top_n(span<T> room RELOCO_LIFETIMEBOUND, Less less = Less()) noexcept
      : room_(room), less_(std::move(less)) {}
  /** @brief Whether @p value is among the largest so far; of equal ones the first are. Not after `sorted`. */
  bool add(T value) noexcept {
    if (size_ < room_.size()) {
      std::size_t at = size_++;
      room_[at] = std::move(value);
      for (; at != 0 && less_(room_[at], room_[(at - 1U) / 2U]); at = (at - 1U) / 2U) {
        std::swap(room_[at], room_[(at - 1U) / 2U]);
      }
      return true;
    }
    if (size_ == 0 || !less_(room_[0], value)) {
      return false;
    }
    room_[0] = std::move(value);
    for (std::size_t at = 0;;) { // the least is the first
      std::size_t least = at;
      const std::size_t child = saturating_sum(at, saturating_sum(at, std::size_t{1}));
      least = child < size_ && less_(room_[child], room_[least]) ? child : least;
      least = child < size_ - 1U && less_(room_[child + 1U], room_[least]) ? child + 1U : least;
      if (least == at) {
        return true;
      }
      std::swap(room_[at], room_[least]);
      at = least;
    }
  }
  /** @brief The least that is still among them; none as long as there is room. Anything else can be skipped. */
  [[nodiscard]] optional<const T &> limit() const noexcept {
    return size_ != 0 && size_ == room_.size() ? optional<const T &>(room_[0]) : optional<const T &>();
  }
  /** @brief All of them, the largest first. */
  [[nodiscard]] span<T> sorted() noexcept {
    const span<T> all = room_.first(size_);
    all.sort_by([this](const T &a, const T &b) noexcept { return less_(b, a); });
    return all;
  }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
  span<T> room_;
  Less less_;
  std::size_t size_{0};
};

} // namespace reloco
