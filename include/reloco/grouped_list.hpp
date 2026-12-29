// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file grouped_list.hpp
 * @brief Many short lists, one for each number from 0 on, one after another in one array: the edges of each node, the
 * places where each value is used. (Also known as compressed sparse rows.)
 *
 * @code
 * reloco::grouped_list<use> uses(alloc);
 * RELOCO_RETURN_IF_ERROR(uses.try_build(value_count, [&](auto &&add) noexcept {   // called twice
 *   for (const auto &op : operations)
 *     for (const auto &operand : op.operands)
 *       add(operand.value, use{op.number, operand.index});
 * }));
 * for (const use u : uses[value]) ...                                            // a span
 * @endcode
 *
 * - It is made in one go, by counting: the function gives everything twice, first to count and then to fill in. In each
 *   list the order is that in which it was given.
 * - It is made again in the memory that it has, if that is enough.
 * - A list of `std::uint32_t` can be the edges for `topological_sort` of `graph.hpp`.
 */

#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief See the file comment. Without keys at first. Up to 2^32 - 1 items. */
template <typename T> class RELOCO_OWNER grouped_list {
  static_assert(std::is_nothrow_default_constructible_v<T> && std::is_nothrow_move_assignable_v<T>,
                "grouped_list: items are default-constructed, and then assigned");

public:
  explicit grouped_list(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : first_(alloc), next_(alloc), items_(alloc) {}

  /** @brief How many lists there are. */
  [[nodiscard]] std::size_t size() const noexcept { return next_.size(); }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }
  /** @brief How many items there are in all lists together. */
  [[nodiscard]] std::size_t item_count() const noexcept { return items_.size(); }

  /** @brief The items of @p key, which is less than `size()`. */
  [[nodiscard]] span<const T> operator[](std::size_t key) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(key < size(), "grouped_list: no such key");
    return items().subspan(first_[key], first_[key + 1] - first_[key]);
  }
  /** @brief The items, which may be changed, but not go to another key. */
  [[nodiscard]] span<T> operator[](std::size_t key) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(key < size(), "grouped_list: no such key");
    const std::size_t from = first_[key];
    const std::size_t count = first_[key + 1] - from;
    return span<T>(items_).subspan(from, count);
  }
  span<const T> operator[](std::size_t key) const && = delete;
  /** @brief The items of all keys, those of key 0 first. */
  [[nodiscard]] span<const T> items() const & noexcept RELOCO_LIFETIMEBOUND { return span<const T>(items_); }
  span<const T> items() const && = delete;

  /** @brief Calls @p visit for each item of @p key: this is how `graph.hpp` asks for the edges of a node. */
  template <typename Visit> void operator()(std::size_t key, Visit &&visit) const noexcept {
    for (const T &item : (*this)[key]) {
      visit(item);
    }
  }

  /**
   * @brief Makes @p keys lists of what @p give gives: it is called twice with a function `add(key, item)`.
   *
   * `out_of_range` for a key that is too large, `invalid_state` if the second time the keys were others than the
   * first, `capacity_exceeded` for too many items. After an error it has no keys.
   */
  template <typename Give> [[nodiscard]] result<void> try_build(std::size_t keys, Give &&give) noexcept {
    clear();
    const auto ok = build(keys, give);
    if (!ok) {
      clear();
    }
    return ok;
  }
  /** @brief No keys and no items. The memory stays. */
  void clear() noexcept {
    first_.clear();
    next_.clear();
    items_.clear();
  }

private:
  template <typename Give> [[nodiscard]] result<void> build(std::size_t keys, Give &give) noexcept {
    if (keys >= UINT32_MAX) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(first_.try_assign(keys + 1, 0U));
    std::size_t total = 0;
    bool good = true;
    {
      const span<std::uint32_t> counts(first_);
      give([&](std::size_t key, const T &) noexcept {
        good = good && key < keys;
        if (good && total < UINT32_MAX) {
          ++counts[key];
          ++total;
        }
      });
    }
    if (!good) {
      return reloco::unexpected(error::out_of_range);
    }
    if (total == UINT32_MAX) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    std::uint32_t at = 0;
    for (std::uint32_t &f : first_) {
      at += std::exchange(f, at);
    }
    RELOCO_RETURN_IF_ERROR(next_.try_assign(keys, 0U));
    span<std::uint32_t>(next_).copy_from(span<const std::uint32_t>(first_).first(keys));
    RELOCO_RETURN_IF_ERROR(make_room(total));
    return fill(give);
  }
  [[nodiscard]] result<void> make_room(std::size_t total) noexcept {
    if constexpr (std::is_trivially_default_constructible_v<T> && std::is_trivially_destructible_v<T>) {
      RELOCO_UNSAFE("fill() writes each of them, or fails, and then all of them are dropped unread") {
        return items_.try_resize_for_overwrite(total);
      }
    } else {
      return items_.try_resize(total);
    }
  }
  /** @brief Each list gets no more than was counted for it, so that all of them are full if as many come. */
  template <typename Give> [[nodiscard]] result<void> fill(Give &give) noexcept {
    const span<std::uint32_t> next(next_);
    const span<const std::uint32_t> first(first_);
    const span<T> to(items_);
    std::size_t left = to.size();
    bool good = true;
    give([&](std::size_t key, T item) noexcept {
      good = good && key < next.size() && next[key] < first[key + 1];
      if (good) {
        to[next[key]] = std::move(item);
        ++next[key];
        --left;
      }
    });
    return good && left == 0 ? result<void>() : reloco::unexpected(error::invalid_state);
  }

  vector<std::uint32_t> first_; // of each key, and the end
  vector<std::uint32_t> next_;  // where the next item of each key goes while it is made
  vector<T> items_;
};

} // namespace reloco
