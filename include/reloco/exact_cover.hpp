// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file exact_cover.hpp
 * @brief `exact_cover`: picks some of many choices so that everything is covered exactly once (Knuth's dancing links):
 * tiles on a floor, shifts, timetables, sudoku. Finds one way, or all. In memory of the caller, without recursion.
 *
 * @code
 * reloco::array<reloco::cover_node, reloco::exact_cover::memory_for(3, 6)> memory;    // 3 items, 6 in all choices
 * RELOCO_ASSIGN_OR_RETURN(auto floor, reloco::exact_cover::try_create(3, 0, memory.as_span()));
 * RELOCO_RETURN_IF_ERROR(floor.try_add(0, {0, 1}));          // choice 0 covers the items 0 and 1
 * RELOCO_RETURN_IF_ERROR(floor.try_add(1, {2}));
 * floor.solve(room, [&](reloco::span<const std::uint32_t> choices) noexcept {
 *   show(choices);
 *   return false;                                            // true: look for more
 * });
 * @endcode
 */

#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace reloco {

/** @brief What `exact_cover` keeps for each item, and for each item of each choice. */
struct cover_node {
  std::uint32_t left{0};
  std::uint32_t right{0};
  std::uint32_t up{0};
  std::uint32_t down{0};
  std::uint32_t item{0};
  std::uint32_t choice{0}; ///< For an item: how many choices are left for it.
};

/** @brief See the file comment. */
class RELOCO_POINTER exact_cover {
public:
  /** @brief How many nodes are needed, where @p covered is how many items all choices together have. */
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t items, std::size_t covered) noexcept {
    return saturating_sum(saturating_sum(items, covered), std::size_t{1});
  }
  /** @brief A problem with @p items that must be covered once, numbered from 0, and after these @p optional ones that
   * may be covered once or not at all, such as the diagonals for queens on a chess board. */
  [[nodiscard]] static result<exact_cover> try_create(std::size_t items, std::size_t optional,
                                                      span<cover_node> memory RELOCO_LIFETIMEBOUND) noexcept {
    const std::size_t all = saturating_sum(items, optional);
    if (memory.size() <= all || memory.size() > 0xFFFFFFFFU) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    exact_cover c(memory, all);
    for (std::size_t i = 0; i <= all; ++i) {
      const std::uint32_t n = static_cast<std::uint32_t>(i);
      const std::uint32_t last = static_cast<std::uint32_t>(items);
      memory[i] = {n, n, n, n, n, 0};
      if (i <= items) {
        memory[i].left = n == 0 ? last : n - 1U;
        memory[i].right = n == last ? 0 : n + 1U;
      }
    }
    return c;
  }

  /** @brief Adds a choice, with a number of your own, that covers @p items. `out_of_range` for an item that is not
   * there, `invalid_argument` if one is there twice, `capacity_exceeded` if memory is short; then nothing changed. */
  [[nodiscard]] result<void> try_add(std::uint32_t choice, span<const std::uint32_t> items) noexcept {
    if (items.size() > nodes_.size() - size_) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < items.size(); ++i) {
      if (items[i] >= items_) {
        return reloco::unexpected(error::out_of_range);
      }
      for (std::size_t k = 0; k < i; ++k) {
        if (items[k] == items[i]) {
          return reloco::unexpected(error::invalid_argument);
        }
      }
    }
    const std::uint32_t begin = static_cast<std::uint32_t>(size_);
    const std::uint32_t count = static_cast<std::uint32_t>(items.size());
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t n = begin + i;
      const std::uint32_t item = items[i] + 1U;
      const std::uint32_t above = nodes_[item].up;
      nodes_[n] = {i == 0 ? begin + count - 1U : n - 1U, i + 1U == count ? begin : n + 1U, above, item, item, choice};
      nodes_[above].down = n;
      nodes_[item].up = n;
      ++nodes_[item].choice;
    }
    size_ += count;
    return {};
  }
  [[nodiscard]] result<void> try_add(std::uint32_t choice, std::initializer_list<std::uint32_t> items) noexcept {
    RELOCO_UNSAFE("the elements of an initializer list live as long as the call") {
      return try_add(choice, span<const std::uint32_t>(items.begin(), items.size()));
    }
  }

  /**
   * @brief Calls `visit(choices)` for each way to cover everything until it returns false, and returns for how many it
   * did. @p room has two numbers for each choice in the longest way, at most one per item: `capacity_exceeded` if a way
   * gets longer. It tries the item with the fewest choices first; still, the time can grow very fast with the size.
   */
  template <typename Visit>
  [[nodiscard]] result<std::uint64_t> solve(span<std::uint32_t> room, Visit &&visit) noexcept {
    const span<std::uint32_t> path = room.first(room.size() / 2U); // a node of each choice
    const span<std::uint32_t> choices = room.subspan(path.size(), path.size());
    std::uint64_t found = 0;
    std::size_t depth = 0;
    bool too_long = false;
    bool stop = false;
    bool down = true;
    for (;;) {
      std::uint32_t node = 0;
      if (down) {
        const std::uint32_t item = stop ? 0 : fewest();
        if (nodes_[0].right == 0) {
          ++found;
          stop = !visit(span<const std::uint32_t>(choices.first(depth)));
        } else if (nodes_[item].choice != 0 && depth == path.size()) {
          too_long = true;
          stop = true;
        } else if (nodes_[item].choice != 0) {
          cover(item);
          node = nodes_[item].down;
        }
      }
      if (node == 0) { // nothing to do here: the next choice for the item before
        if (depth == 0) {
          break;
        }
        const std::uint32_t last = path[--depth];
        for (std::uint32_t n = nodes_[last].left; n != last; n = nodes_[n].left) {
          uncover(nodes_[n].item);
        }
        node = nodes_[last].down;
        if (stop || node == nodes_[last].item) {
          uncover(nodes_[last].item);
          down = false;
          continue;
        }
      }
      path[depth] = node;
      choices[depth++] = nodes_[node].choice;
      for (std::uint32_t n = nodes_[node].right; n != node; n = nodes_[n].right) {
        cover(nodes_[n].item);
      }
      down = true;
    }
    if (too_long) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return found;
  }

private:
  exact_cover(span<cover_node> nodes RELOCO_LIFETIMEBOUND, std::size_t items) noexcept
      : nodes_(nodes), items_(items), size_(items + 1U) {}

  [[nodiscard]] std::uint32_t fewest() const noexcept {
    std::uint32_t best = nodes_[0].right;
    for (std::uint32_t i = best; i != 0; i = nodes_[i].right) {
      best = nodes_[i].choice < nodes_[best].choice ? i : best;
    }
    return best;
  }
  void cover(std::uint32_t item) noexcept {
    nodes_[nodes_[item].right].left = nodes_[item].left;
    nodes_[nodes_[item].left].right = nodes_[item].right;
    for (std::uint32_t row = nodes_[item].down; row != item; row = nodes_[row].down) {
      for (std::uint32_t n = nodes_[row].right; n != row; n = nodes_[n].right) {
        nodes_[nodes_[n].down].up = nodes_[n].up;
        nodes_[nodes_[n].up].down = nodes_[n].down;
        --nodes_[nodes_[n].item].choice;
      }
    }
  }
  /** @brief Undoes `cover`, in the opposite order: each node still knows its neighbours. */
  void uncover(std::uint32_t item) noexcept {
    for (std::uint32_t row = nodes_[item].up; row != item; row = nodes_[row].up) {
      for (std::uint32_t n = nodes_[row].left; n != row; n = nodes_[n].left) {
        ++nodes_[nodes_[n].item].choice;
        nodes_[nodes_[n].down].up = n;
        nodes_[nodes_[n].up].down = n;
      }
    }
    nodes_[nodes_[item].right].left = item;
    nodes_[nodes_[item].left].right = item;
  }

  span<cover_node> nodes_;
  std::size_t items_;
  std::size_t size_;
};

} // namespace reloco
