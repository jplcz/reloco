// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file suffix_array.hpp
 * @brief An index of one text for any number of searches: all its suffixes in order. Each search then takes a few
 * steps, however long the text is. In memory of the caller.
 *
 * @code
 * reloco::array<std::uint32_t, text.size()> order;
 * reloco::array<std::uint32_t, reloco::suffix_array::memory_for(text.size())> memory;     // only while it is made
 * auto index = reloco::suffix_array::try_create(text, order.as_span(), memory.as_span());
 * for (std::uint32_t at : index->find("needle")) use(at);       // all places, in no useful order
 * index->longest_repeat(memory.as_span());                      // the longest text that is there twice
 * @endcode
 *
 * It is made in time proportional to n log n (prefix doubling with counting), without recursion. For one search in a
 * text see `text_search.hpp`.
 */

#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The suffixes of a text, in order; see the file comment. */
class RELOCO_POINTER suffix_array {
public:
  /** @brief How many numbers `try_create` needs for a text of @p size bytes. */
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t size) noexcept {
    return saturating_sum(saturating_product(size, std::size_t{2}), size > 256 ? size : std::size_t{256});
  }
  /** @brief `capacity_exceeded` if @p order has fewer places than @p text has bytes, or @p memory fewer than
   * `memory_for`, or the text has 2^32 - 1 bytes or more. */
  [[nodiscard]] static result<suffix_array> try_create(string_view text RELOCO_LIFETIMEBOUND,
                                                       span<std::uint32_t> order RELOCO_LIFETIMEBOUND,
                                                       span<std::uint32_t> memory) noexcept {
    const std::size_t n = text.size();
    if (order.size() < n || memory.size() < memory_for(n) || n >= 0xFFFFFFFFU) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<std::uint32_t> all = order.first(n);
    make(text, all, memory.first(n), memory.subspan(n, n), memory.subspan(2 * n));
    return suffix_array(text, all);
  }

  /** @brief Where @p what begins in the text, everywhere. */
  [[nodiscard]] span<const std::uint32_t> find(string_view what) const noexcept {
    const std::size_t from = order_.partition_point([&](std::uint32_t at) noexcept { return head(at, what) < what; });
    const span<const std::uint32_t> rest = order_.subspan(from);
    return rest.first(rest.partition_point([&](std::uint32_t at) noexcept { return head(at, what) == what; }));
  }
  /** @brief The places where the suffixes begin, in the order of the suffixes. */
  [[nodiscard]] span<const std::uint32_t> order() const noexcept { return order_; }
  [[nodiscard]] string_view text() const noexcept { return text_; }

  /**
   * @brief Writes how many bytes each suffix has in common with the one before it in the order; for the first, 0. Needs
   * twice as many numbers as the text has bytes; the result is the first half (Kasai and others).
   */
  [[nodiscard]] result<span<const std::uint32_t>>
  common(span<std::uint32_t> memory RELOCO_LIFETIMEBOUND) const noexcept {
    const std::size_t n = text_.size();
    if (memory.size() / 2 < n) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<std::uint32_t> out = memory.first(n);
    const span<std::uint32_t> place = memory.subspan(n, n);
    for (std::size_t i = 0; i < n; ++i) {
      place[order_[i]] = static_cast<std::uint32_t>(i);
    }
    std::size_t same = 0;
    for (std::size_t at = 0; at < n; ++at) {
      if (place[at] == 0) {
        out[0] = 0;
        same = 0;
        continue;
      }
      const std::size_t other = order_[place[at] - 1U];
      while (same < n - at && same < n - other && text_[at + same] == text_[other + same]) {
        ++same;
      }
      out[place[at]] = static_cast<std::uint32_t>(same);
      same -= same == 0 ? 0U : 1U;
    }
    return span<const std::uint32_t>(out);
  }
  /** @brief The longest text that is there at least twice; these may overlap. @p memory as for `common`. */
  [[nodiscard]] result<string_view> longest_repeat(span<std::uint32_t> memory) const noexcept {
    std::size_t best = 0;
    std::size_t at = 0;
    RELOCO_ASSIGN_OR_RETURN(const span<const std::uint32_t> same, common(memory));
    for (std::size_t i = 0; i < same.size(); ++i) {
      if (same[i] > best) {
        best = same[i];
        at = order_[i];
      }
    }
    return text_.substr(at, best);
  }

private:
  suffix_array(string_view text RELOCO_LIFETIMEBOUND, span<const std::uint32_t> order RELOCO_LIFETIMEBOUND) noexcept
      : text_(text), order_(order) {}
  [[nodiscard]] string_view head(std::uint32_t at, string_view what) const noexcept {
    return text_.substr(at, what.size());
  }
  /** @brief Puts @p from into @p to, in the order of their ranks, and those with one rank as they were. */
  static void sort_by_rank(span<const std::uint32_t> from, span<std::uint32_t> to, span<const std::uint32_t> rank,
                           span<std::uint32_t> count) noexcept {
    count.fill(0);
    for (const std::uint32_t at : from) {
      ++count[rank[at]];
    }
    std::uint32_t sum = 0;
    for (std::uint32_t &c : count) {
      const std::uint32_t n = c;
      c = sum;
      sum += n;
    }
    for (const std::uint32_t at : from) {
      to[count[rank[at]]++] = at;
    }
  }
  static void make(string_view text, span<std::uint32_t> order, span<std::uint32_t> rank, span<std::uint32_t> other,
                   span<std::uint32_t> count) noexcept {
    const std::size_t n = text.size();
    for (std::size_t i = 0; i < n; ++i) {
      rank[i] = static_cast<unsigned char>(text[i]);
      other[i] = static_cast<std::uint32_t>(i);
    }
    std::size_t ranks = 256;
    sort_by_rank(other, order, rank, count.first(ranks));
    // The first `size` bytes decide about the order; then twice as many.
    for (std::size_t size = 1; size < n; size *= 2) {
      std::size_t k = 0;
      for (std::size_t i = n - size; i < n; ++i) { // nothing follows: these are first
        other[k++] = static_cast<std::uint32_t>(i);
      }
      for (std::size_t i = 0; i < n; ++i) {
        if (order[i] >= size) {
          other[k++] = static_cast<std::uint32_t>(order[i] - size);
        }
      }
      sort_by_rank(other, order, rank, count.first(ranks));
      const auto next = [&rank, size, n](std::uint32_t at) noexcept {
        return at < n - size ? rank[at + size] + std::uint64_t{1} : std::uint64_t{0};
      };
      std::uint32_t r = 0;
      other[order[0]] = 0;
      for (std::size_t i = 1; i < n; ++i) {
        const std::uint32_t a = order[i - 1];
        const std::uint32_t b = order[i];
        r += rank[a] != rank[b] || next(a) != next(b) ? 1U : 0U;
        other[b] = r;
      }
      rank.copy_from(other);
      ranks = std::size_t{r} + 1U;
      if (ranks == n) {
        return;
      }
    }
  }

  string_view text_;
  span<const std::uint32_t> order_;
};

} // namespace reloco
