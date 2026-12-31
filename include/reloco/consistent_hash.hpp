// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file consistent_hash.hpp
 * @brief Which of several servers, disks or queues a key belongs to, so that nearly all keys stay where they are when
 * one is added or goes. Everybody who knows the list comes to the same answer.
 *
 * @code
 * const reloco::hash_node servers[] = {{101}, {102}, {103, 2}};              // the third takes twice as much
 * auto at = reloco::pick_node(reloco::hash_one(name), servers);              // the number of one of them
 * reloco::pick_nodes(reloco::hash_one(name), servers, copies.as_span());     // the best few: where to keep copies
 *
 * reloco::jump_hash(reloco::hash_one(name), 16);                             // 0 to 15, for parts that are numbered
 * @endcode
 *
 * | | Time | Who may go | Shares |
 * |---|---|---|---|
 * | `pick_node` (rendezvous hashing) | one step for each node | anyone; its keys go to all others alike | by weight |
 * | `jump_hash` (Lamping and Veach) | log n | only the last one | all the same |
 *
 * The hash has to be good in all of its 64 bits, and the same everywhere: `hash_one` depends on the byte order for some
 * types; use bytes or strings between different machines. No memory, integers only.
 */

#include "bit_ops.hpp"
#include "hash.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief One of those that share the keys. */
struct hash_node {
  std::uint64_t id{0};     ///< Its own, and always the same, wherever it is in the list.
  std::uint32_t weight{1}; ///< With 2 it gets twice as many keys as with 1, with 0 none.
};

namespace detail {

/** @brief -log2(@p value / 2^64) in 1/2^25, at most 2^31. */
[[nodiscard]] constexpr std::uint32_t minus_log2(std::uint64_t value) noexcept {
  value |= 1U;
  const unsigned zeros = leading_zeros(value);
  std::uint64_t x = value << zeros >> 32U; // from 1 to 2, in 1/2^31
  std::uint64_t fraction = 0;
  for (int i = 0; i < 25; ++i) {
    x = x * x >> 31U;
    const std::uint64_t bit = x >> 32U;
    x >>= bit;
    fraction = fraction << 1U | bit;
  }
  return static_cast<std::uint32_t>((std::uint64_t{zeros + 1U} << 25U) - fraction);
}

/** @brief How well a key fits a node: the less `cost / weight`, the better. */
struct node_fit {
  std::uint32_t cost{0};
  std::uint64_t id{0};
  std::uint32_t weight{0};

  constexpr node_fit() noexcept = default;
  constexpr node_fit(std::uint64_t key, const hash_node &node) noexcept
      : cost(minus_log2(hash_one(key ^ hash_one(node.id)))), id(node.id), weight(node.weight) {}
  [[nodiscard]] constexpr bool is_better_than(const node_fit &other) const noexcept {
    const std::uint64_t a = std::uint64_t{cost} * other.weight;
    const std::uint64_t b = std::uint64_t{other.cost} * weight;
    return a != b ? a < b : weight != 0 && (other.weight == 0 || id < other.id);
  }
};

} // namespace detail

/** @brief Which of @p nodes the key with the hash @p key belongs to; none if there are none with a weight. */
[[nodiscard]] constexpr optional<std::size_t> pick_node(std::uint64_t key, span<const hash_node> nodes) noexcept {
  std::size_t best = nodes.size();
  detail::node_fit best_fit;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const detail::node_fit fit(key, nodes[i]);
    if (fit.weight != 0 && (best == nodes.size() || fit.is_better_than(best_fit))) {
      best = i;
      best_fit = fit;
    }
  }
  return best == nodes.size() ? optional<std::size_t>() : optional<std::size_t>(best);
}

/** @brief The best of @p nodes for the key with the hash @p key, the first being that of `pick_node`, as many as there
 * is room for in @p out; how many there are. If one goes, the others stay in their order. */
constexpr std::size_t pick_nodes(std::uint64_t key, span<const hash_node> nodes, span<std::uint32_t> out) noexcept {
  std::size_t size = 0;
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    const detail::node_fit fit(key, nodes[i]);
    if (fit.weight == 0) {
      continue;
    }
    std::size_t at = size;
    for (; at != 0 && fit.is_better_than(detail::node_fit(key, nodes[out[at - 1U]])); --at) {
      if (at < out.size()) {
        out[at] = out[at - 1U];
      }
    }
    if (at < out.size()) {
      out[at] = static_cast<std::uint32_t>(i);
      size += size < out.size() ? 1U : 0U;
    }
  }
  return size;
}

/** @brief A number below @p count, which is not 0, for the key with the hash @p key. With one more, only one of
 * `count + 1` keys moves, to the new one. The same numbers as the function in the paper gives. */
[[nodiscard]] constexpr std::uint32_t jump_hash(std::uint64_t key, std::uint32_t count) noexcept {
  std::uint64_t at = 0;
  for (std::uint64_t next = 0; next < count;) {
    at = next;
    key = key * 2862933555777941757U + 1U;
    // At most 2^63: where it goes when there are more.
    next = ((at + 1U) << 31U) / ((key >> 33U) + 1U);
  }
  return static_cast<std::uint32_t>(at);
}

} // namespace reloco
