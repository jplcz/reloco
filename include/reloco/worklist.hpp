// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file worklist.hpp
 * @brief What is still to be done, with nothing in it twice: `worklist`, which gives the oldest first, and
 * `ordered_worklist`, which gives the lowest number first. For work that makes more work until nothing changes.
 *
 * @code
 * reloco::worklist todo(alloc);
 * RELOCO_RETURN_IF_ERROR(todo.try_resize(nodes.size()));     // for the numbers below that
 * todo.push_all();
 * while (const auto node = todo.pop()) {
 *   if (update(*node))
 *     for (const auto user : users_of(*node)) todo.push(user); // no matter whether it waits already
 * }
 * @endcode
 *
 * With `ordered_worklist` and nodes numbered so that most come after what they need, each is done fewer times. Neither
 * allocates after `try_resize`.
 */

#include "bit_set.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Numbers that wait, the oldest first; each only once. */
class RELOCO_OWNER worklist {
public:
  explicit worklist(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : ring_(alloc), waiting_(alloc) {}

  /** @brief For the numbers below @p size, none of which waits. After an error it is as before. */
  [[nodiscard]] result<void> try_resize(std::uint32_t size) noexcept {
    RELOCO_RETURN_IF_ERROR(ring_.try_reserve(size));
    RELOCO_RETURN_IF_ERROR(waiting_.try_resize(size));
    RELOCO_RETURN_IF_ERROR(ring_.try_resize(size)); // there is room
    first_ = 0;
    size_ = 0;
    return {};
  }
  /** @brief Adds @p item at the end, unless it waits already: whether it did not. */
  bool push(std::uint32_t item) noexcept {
    if (!waiting_.insert(item)) {
      return false;
    }
    const std::size_t to_end = ring_.size() - first_;
    ring_[size_ < to_end ? first_ + size_ : size_ - to_end] = item;
    ++size_;
    return true;
  }
  /** @brief Adds all numbers, in order. */
  void push_all() noexcept {
    for (std::size_t i = 0; i < waiting_.size(); ++i) {
      push(static_cast<std::uint32_t>(i));
    }
  }
  /** @brief The one that has waited longest; it may be added again from now on. */
  [[nodiscard]] optional<std::uint32_t> pop() noexcept {
    if (size_ == 0) {
      return nullopt;
    }
    const std::uint32_t item = ring_[first_];
    first_ = first_ + 1 == ring_.size() ? 0 : first_ + 1;
    --size_;
    waiting_.reset(item);
    return item;
  }
  [[nodiscard]] bool contains(std::uint32_t item) const noexcept { return waiting_.test(item); }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

private:
  vector<std::uint32_t> ring_;
  bit_set waiting_;
  std::size_t first_{0};
  std::size_t size_{0};
};

/** @brief Numbers that wait, the lowest first; each only once. */
class RELOCO_OWNER ordered_worklist {
public:
  explicit ordered_worklist(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : waiting_(alloc) {}

  /** @brief For the numbers below @p size, none of which waits. After an error it is as before. */
  [[nodiscard]] result<void> try_resize(std::uint32_t size) noexcept {
    RELOCO_RETURN_IF_ERROR(waiting_.try_resize(size));
    lowest_ = 0;
    size_ = 0;
    return {};
  }
  /** @brief Adds @p item, unless it waits already: whether it did not. */
  bool push(std::uint32_t item) noexcept {
    if (!waiting_.insert(item)) {
      return false;
    }
    lowest_ = item < lowest_ ? item : lowest_;
    ++size_;
    return true;
  }
  void push_all() noexcept {
    waiting_.set_all();
    lowest_ = 0;
    size_ = waiting_.size();
  }
  /** @brief The lowest one that waits; it may be added again from now on. */
  [[nodiscard]] optional<std::uint32_t> pop() noexcept {
    const auto item = waiting_.next_one(lowest_);
    if (!item.has_value()) {
      return nullopt;
    }
    waiting_.reset(*item);
    lowest_ = *item;
    --size_;
    return static_cast<std::uint32_t>(*item);
  }
  [[nodiscard]] bool contains(std::uint32_t item) const noexcept { return waiting_.test(item); }
  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

private:
  bit_set waiting_;
  std::size_t lowest_{0}; // none that waits is lower
  std::size_t size_{0};
};

} // namespace reloco
