// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file address_map.hpp
 * @brief What an address belongs to: ranges of numbers, each with a value, that are looked up without a lock while
 * others add and remove some. For the way from a program counter to its function, in a profiler or an unwinder.
 *
 * @code
 * reloco::epoch_collector collector;                         // see epoch_reclaim.hpp
 * reloco::address_map<function_info> functions(collector);
 * // each thread:
 * auto thread = collector.try_register();
 * {
 *   const auto pin = thread->pin();
 *   auto ok = functions.try_insert(pin, begin, size, info);
 *   if (const auto f = functions.find(pin, pc)) use(f->first, f->value);     // good until pin ends
 * }
 * @endcode
 *
 * Looking up is a binary search in an array that never changes. Adding and removing make a new array, so they take
 * time for all there are: it is for ranges that are looked up much more often than they change. Several can be added
 * at once.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "epoch_reclaim.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief The addresses from @p first to @p last, both included, and what is there. */
template <typename T> struct address_range {
  std::uint64_t first;
  std::uint64_t last;
  T value;
};

/** @brief Ranges that do not overlap, read without a lock; see the file comment. All operations are `const`: it is made
 * to be shared. */
template <typename T> class RELOCO_OWNER address_map {
  static_assert(std::is_nothrow_copy_constructible_v<T>, "address_map: T must be copied without failing");

public:
  using range = address_range<T>;

  /** @brief Takes its memory from the allocator of @p collector, which frees the last of it. */
  explicit address_map(const epoch_collector &collector RELOCO_LIFETIMEBOUND) noexcept
      : ranges_(collector), alloc_(collector.get_allocator()) {}

  /** @brief The range that @p address is in, if any, as long as @p pin lives. */
  [[nodiscard]] optional<const range &> find(const epoch_pin &pin RELOCO_LIFETIMEBOUND,
                                             std::uint64_t address) const & noexcept RELOCO_LIFETIMEBOUND {
    const auto now = ranges_.load(pin);
    if (!now.has_value()) {
      return nullopt;
    }
    const std::size_t at = place_of(*now, address);
    if (at == now->size() || (*now)[at].first > address) {
      return nullopt;
    }
    return (*now)[at];
  }
  /** @brief All of them, the lowest first. */
  [[nodiscard]] span<const range> all(const epoch_pin &pin RELOCO_LIFETIMEBOUND) const & noexcept RELOCO_LIFETIMEBOUND {
    const auto now = ranges_.load(pin);
    return now.has_value() ? span<const range>(*now) : span<const range>();
  }

  /** @brief Adds @p size addresses from @p first on. `already_exists` if one of them is taken, `invalid_argument` if
   * there are none or they go past the largest number. */
  [[nodiscard]] result<void> try_insert(const epoch_pin &pin, std::uint64_t first, std::uint64_t size,
                                        T value RELOCO_REQUIRE_STATIC) const noexcept {
    if (size == 0 || size - 1 > std::numeric_limits<std::uint64_t>::max() - first) {
      return reloco::unexpected(error::invalid_argument);
    }
    const array<range, 1> one{range{first, first + (size - 1), std::move(value)}};
    return add(pin, one);
  }
  /** @brief Adds ranges, the lowest first, all or none. `invalid_argument` if they are in another order, overlap, or
   * end before they begin; `already_exists` if an address is taken. */
  [[nodiscard]] result<void> try_insert_all(const epoch_pin &pin,
                                            vector<range> more RELOCO_REQUIRE_STATIC) const noexcept {
    return add(pin, more);
  }
  /** @brief Removes the range that begins at @p first; whoever looks at it may do so until their pin ends.
   * `not_found` if there is none. */
  [[nodiscard]] result<void> try_remove(const epoch_pin &pin, std::uint64_t first) const noexcept {
    return ranges_.try_update(pin, [this, first](optional<const table &> now) noexcept -> result<table> {
      if (!now.has_value()) {
        return reloco::unexpected(error::not_found);
      }
      const std::size_t at = place_of(*now, first);
      if (at == now->size() || (*now)[at].first != first) {
        return reloco::unexpected(error::not_found);
      }
      table next(alloc_);
      RELOCO_RETURN_IF_ERROR(next.try_reserve(now->size() - 1));
      for (std::size_t i = 0; i < now->size(); ++i) {
        if (i != at) {
          RELOCO_RETURN_IF_ERROR(next.try_push_back(range((*now)[i])));
        }
      }
      return next;
    });
  }

private:
  using table = vector<range>;

  [[nodiscard]] result<void> add(const epoch_pin &pin, span<const range> more) const noexcept {
    for (std::size_t i = 0; i < more.size(); ++i) {
      if (more[i].last < more[i].first || (i != 0 && more[i].first <= more[i - 1].last)) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return ranges_.try_update(pin, [this, more](optional<const table &> now) noexcept -> result<table> {
      return joined(now.has_value() ? span<const range>(*now) : span<const range>(), more);
    });
  }

  // The first one that does not end before address.
  [[nodiscard]] static std::size_t place_of(span<const range> all, std::uint64_t address) noexcept {
    std::size_t from = 0;
    std::size_t to = all.size();
    while (from < to) {
      const std::size_t middle = from + (to - from) / 2;
      if (all[middle].last < address) {
        from = middle + 1;
      } else {
        to = middle;
      }
    }
    return from;
  }
  [[nodiscard]] result<table> joined(span<const range> a, span<const range> b) const noexcept RELOCO_LIFETIMEBOUND {
    table next(alloc_);
    const auto size = checked_add(a.size(), b.size());
    if (!size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(next.try_reserve(*size));
    std::size_t i = 0;
    std::size_t j = 0;
    while (i < a.size() || j < b.size()) {
      const bool from_a = j == b.size() || (i < a.size() && a[i].first < b[j].first);
      const range &one = from_a ? a[i++] : b[j++];
      if (next.size() != 0 && one.first <= next[next.size() - 1].last) {
        return reloco::unexpected(error::already_exists);
      }
      RELOCO_RETURN_IF_ERROR(next.try_push_back(range(one)));
    }
    return next;
  }

  epoch_ptr<table> ranges_;
  allocator_ref alloc_;
};

} // namespace reloco
