// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file typed_index.hpp
 * @brief Numbers of things that cannot be mixed up: `typed_index<Tag>`, the vector that they index, and tables with
 * more about the same things.
 *
 * @code
 * using block_id = reloco::typed_index<struct block_tag>;
 * using value_id = reloco::typed_index<struct value_tag>;
 *
 * reloco::index_vector<block_id, block> blocks(alloc);
 * auto entry = blocks.try_push_back(block{});              // result<block_id>
 * blocks[*entry].size = 3;                                 // blocks[some_value_id] does not compile
 * for (const block_id b : blocks.ids()) ...
 *
 * reloco::index_map<block_id, std::uint32_t> depth(0, alloc); // 0 for all that nobody has set
 * auto ok = depth.try_set(*entry, 1);
 * depth[*entry];                                           // 1
 * @endcode
 *
 * An index made without a number names nothing, and takes no more room than one that does. For things that are removed
 * again see `slot_map.hpp`.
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
#include <functional>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief The number of a thing of the kind that @p Tag stands for, or of none. */
template <typename Tag, typename Rep = std::uint32_t> class typed_index {
  static_assert(std::is_unsigned_v<Rep>, "typed_index: Rep must be an unsigned integer type");

public:
  using rep = Rep;
  /** @brief The largest number; the one after it stands for none. */
  static constexpr Rep max = std::numeric_limits<Rep>::max() - 1;

  /** @brief None. */
  constexpr typed_index() noexcept = default;
  constexpr explicit typed_index(Rep value) noexcept : value_(value) {}

  [[nodiscard]] constexpr bool is_none() const noexcept { return value_ == none; }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return value_ != none; }
  /** @brief The number; asserts that there is one. */
  [[nodiscard]] constexpr Rep value() const noexcept {
    RELOCO_ASSERT(value_ != none, "typed_index: it names nothing");
    return value_;
  }
  /** @brief The number as it is stored: all ones for none. */
  [[nodiscard]] constexpr Rep raw() const noexcept { return value_; }

  [[nodiscard]] friend constexpr bool operator==(typed_index a, typed_index b) noexcept { return a.value_ == b.value_; }
  [[nodiscard]] friend constexpr bool operator!=(typed_index a, typed_index b) noexcept { return a.value_ != b.value_; }
  [[nodiscard]] friend constexpr bool operator<(typed_index a, typed_index b) noexcept { return a.value_ < b.value_; }
  [[nodiscard]] friend constexpr bool operator>(typed_index a, typed_index b) noexcept { return a.value_ > b.value_; }
  [[nodiscard]] friend constexpr bool operator<=(typed_index a, typed_index b) noexcept { return a.value_ <= b.value_; }
  [[nodiscard]] friend constexpr bool operator>=(typed_index a, typed_index b) noexcept { return a.value_ >= b.value_; }

private:
  static constexpr Rep none = std::numeric_limits<Rep>::max();
  Rep value_{none};
};

namespace detail {
template <typename T> struct is_typed_index : std::false_type {};
template <typename Tag, typename Rep> struct is_typed_index<typed_index<Tag, Rep>> : std::true_type {};
} // namespace detail

/** @brief The indices from 0 up to a number, for a loop. */
template <typename Id> class index_range {
public:
  class iterator {
  public:
    constexpr explicit iterator(std::size_t at) noexcept : at_(at) {}
    [[nodiscard]] constexpr Id operator*() const noexcept { return Id(static_cast<typename Id::rep>(at_)); }
    constexpr iterator &operator++() noexcept RELOCO_LIFETIMEBOUND {
      ++at_;
      return *this;
    }
    [[nodiscard]] constexpr bool operator==(const iterator &other) const noexcept { return at_ == other.at_; }
    [[nodiscard]] constexpr bool operator!=(const iterator &other) const noexcept { return at_ != other.at_; }

  private:
    std::size_t at_;
  };
  constexpr explicit index_range(std::size_t size) noexcept : size_(size) {}
  [[nodiscard]] constexpr iterator begin() const noexcept { return iterator(0); }
  [[nodiscard]] constexpr iterator end() const noexcept { return iterator(size_); }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

private:
  std::size_t size_;
};

/** @brief A vector whose elements are named by an @p Id, a `typed_index`. An index that is too large, or names nothing,
 * is an error of the program (asserted). Move-only. */
template <typename Id, typename T> class RELOCO_OWNER index_vector {
  static_assert(detail::is_typed_index<Id>::value, "index_vector: Id must be a typed_index");

public:
  using index_type = Id;
  using value_type = T;

  explicit index_vector(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : items_(alloc) {}

  /** @brief Adds an element: its index. `capacity_exceeded` once all numbers are taken. */
  [[nodiscard]] result<Id> try_push_back(T value) noexcept {
    const Id id = next_id();
    if (id.is_none()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(items_.try_push_back(std::move(value)));
    return id;
  }
  /** @brief The index that the next element gets; none if there are no more numbers. */
  [[nodiscard]] Id next_id() const noexcept {
    return items_.size() <= Id::max ? Id(static_cast<typename Id::rep>(items_.size())) : Id();
  }

  [[nodiscard]] T &operator[](Id id) & noexcept RELOCO_LIFETIMEBOUND { return items_[id.value()]; }
  [[nodiscard]] const T &operator[](Id id) const & noexcept RELOCO_LIFETIMEBOUND { return items_[id.value()]; }
  const T &operator[](Id id) const && = delete;
  [[nodiscard]] bool contains(Id id) const noexcept { return !id.is_none() && id.raw() < items_.size(); }

  /** @brief All indices, for a loop; elements that are added meanwhile are not in it. */
  [[nodiscard]] index_range<Id> ids() const noexcept { return index_range<Id>(items_.size()); }
  [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }
  [[nodiscard]] bool empty() const noexcept { return items_.size() == 0; }
  [[nodiscard]] span<T> as_span() & noexcept RELOCO_LIFETIMEBOUND { return span<T>(items_); }
  [[nodiscard]] span<const T> as_span() const & noexcept RELOCO_LIFETIMEBOUND { return span<const T>(items_); }
  span<const T> as_span() const && = delete;
  [[nodiscard]] auto begin() & noexcept RELOCO_LIFETIMEBOUND { return items_.begin(); }
  [[nodiscard]] auto end() & noexcept RELOCO_LIFETIMEBOUND { return items_.end(); }
  [[nodiscard]] auto begin() const & noexcept RELOCO_LIFETIMEBOUND { return items_.begin(); }
  [[nodiscard]] auto end() const & noexcept RELOCO_LIFETIMEBOUND { return items_.end(); }

  [[nodiscard]] result<void> try_reserve(std::size_t size) noexcept { return items_.try_reserve(size); }
  [[nodiscard]] std::size_t capacity() const noexcept { return items_.capacity(); }
  /** @brief Keeps the first @p size elements, if there are more. */
  void truncate(std::size_t size) noexcept {
    while (items_.size() > size) {
      items_.pop_back();
    }
  }
  void clear() noexcept { items_.clear(); }
  [[nodiscard]] allocator_ref get_allocator() const noexcept { return items_.get_allocator(); }

private:
  vector<T> items_;
};

/** @brief One @p T for each @p Id, which is the same for all that were not set. It takes memory up to the largest index
 * that was. Move-only. */
template <typename Id, typename T> class RELOCO_OWNER index_map {
  static_assert(detail::is_typed_index<Id>::value, "index_map: Id must be a typed_index");
  static_assert(std::is_nothrow_copy_constructible_v<T>, "index_map: T must be copied without failing");

public:
  explicit index_map(T fallback = T(), allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : fallback_(std::move(fallback)), items_(alloc) {}

  /** @brief What was set for @p id, or else the value for all others. */
  [[nodiscard]] const T &operator[](Id id) const & noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t at = id.value();
    return at < items_.size() ? items_[at] : fallback_;
  }
  const T &operator[](Id id) const && = delete;
  [[nodiscard]] result<void> try_set(Id id, T value) noexcept {
    RELOCO_RETURN_IF_ERROR(try_reach(id));
    items_[id.value()] = std::move(value);
    return {};
  }
  /** @brief The one for @p id, to be changed. */
  [[nodiscard]] result<T &> try_edit(Id id) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_RETURN_IF_ERROR(try_reach(id));
    return items_[id.value()];
  }
  /** @brief As if none had been set; the memory stays. */
  void clear() noexcept { items_.clear(); }

private:
  [[nodiscard]] result<void> try_reach(Id id) noexcept {
    const std::size_t at = id.value();
    while (items_.size() <= at) {
      RELOCO_RETURN_IF_ERROR(items_.try_push_back(T(fallback_)));
    }
    return {};
  }
  T fallback_;
  vector<T> items_;
};

} // namespace reloco

template <typename Tag, typename Rep> struct std::hash<reloco::typed_index<Tag, Rep>> {
  std::size_t operator()(reloco::typed_index<Tag, Rep> id) const noexcept { return std::hash<Rep>()(id.raw()); }
};
