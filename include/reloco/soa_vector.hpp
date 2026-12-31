// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file soa_vector.hpp
 * @brief Records whose fields are apart: all first fields after each other, then all second ones (a structure of
 * arrays). A loop that needs one field reads only that one, and there is no padding between them.
 *
 * @code
 * reloco::soa_vector<opcode, value_id, std::uint32_t> code(alloc);       // for each instruction
 * auto ok = code.try_push_back(opcode::add, x, 0U);
 * for (const opcode op : code.column<0>()) ...                           // a span
 * code.get<2>(5) = 7;
 * @endcode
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
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief A vector for each of @p Ts, all of the same size. Move-only. */
template <typename... Ts> class RELOCO_OWNER soa_vector {
  static_assert(sizeof...(Ts) != 0);
  static_assert((std::is_nothrow_move_constructible_v<Ts> && ...) && (std::is_nothrow_swappable_v<Ts> && ...),
                "soa_vector: fields must be moved without failing");

public:
  static constexpr std::size_t columns = sizeof...(Ts);
  template <std::size_t I> using field_type = std::tuple_element_t<I, std::tuple<Ts...>>;

  explicit soa_vector(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : columns_(vector<Ts>(alloc)...) {}
  soa_vector(soa_vector &&other) noexcept
      : columns_(std::move(other.columns_)), size_(std::exchange(other.size_, 0)),
        capacity_(std::exchange(other.capacity_, 0)) {}
  soa_vector &operator=(soa_vector &&other) noexcept {
    if (this != &other) {
      columns_ = std::move(other.columns_);
      size_ = std::exchange(other.size_, 0);
      capacity_ = std::exchange(other.capacity_, 0);
    }
    return *this;
  }
  soa_vector(const soa_vector &) = delete;
  soa_vector &operator=(const soa_vector &) = delete;
  ~soa_vector() = default;

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }

  /** @brief One field of all records. */
  template <std::size_t I> [[nodiscard]] span<field_type<I>> column() & noexcept RELOCO_LIFETIMEBOUND {
    return span<field_type<I>>(std::get<I>(columns_));
  }
  template <std::size_t I> [[nodiscard]] span<const field_type<I>> column() const & noexcept RELOCO_LIFETIMEBOUND {
    return span<const field_type<I>>(std::get<I>(columns_));
  }
  template <std::size_t I> span<const field_type<I>> column() const && = delete;
  /** @brief One field of one record; asserts that there is one. */
  template <std::size_t I> [[nodiscard]] field_type<I> &get(std::size_t at) & noexcept RELOCO_LIFETIMEBOUND {
    return std::get<I>(columns_)[at];
  }
  template <std::size_t I>
  [[nodiscard]] const field_type<I> &get(std::size_t at) const & noexcept RELOCO_LIFETIMEBOUND {
    return std::get<I>(columns_)[at];
  }
  template <std::size_t I> const field_type<I> &get(std::size_t at) const && = delete;

  /** @brief Adds a record, whole or not at all. */
  [[nodiscard]] result<void> try_push_back(Ts... fields) noexcept {
    // With room in all columns none of them can fail.
    if (size_ == capacity_) {
      if (size_ > std::numeric_limits<std::size_t>::max() / 2) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      RELOCO_RETURN_IF_ERROR(try_reserve(size_ < 8 ? 16 : size_ * 2));
    }
    push(std::index_sequence_for<Ts...>(), std::move(fields)...);
    ++size_;
    return {};
  }
  /** @brief Room for @p size records. */
  [[nodiscard]] result<void> try_reserve(std::size_t size) noexcept {
    result<void> done;
    std::apply(
        [&done, size](auto &...column) noexcept { (void)((done = column.try_reserve(size), done.has_value()) && ...); },
        columns_);
    if (done.has_value() && size > capacity_) {
      capacity_ = size;
    }
    return done;
  }
  /** @brief Takes one out; the last one moves to its place. */
  void swap_remove(std::size_t at) noexcept {
    RELOCO_ASSERT(at < size_, "soa_vector: no such record");
    bool all = true;
    std::apply([at, &all](auto &...column) noexcept { ((all = column.try_swap_remove(at).has_value() && all), ...); },
               columns_);
    RELOCO_ASSERT(all, "soa_vector: the record was there");
    --size_;
  }
  /** @brief Keeps the first @p size records, if there are more. */
  void truncate(std::size_t size) noexcept {
    if (size < size_) {
      std::apply([size](auto &...column) noexcept { (shorten(column, size), ...); }, columns_);
      size_ = size;
    }
  }
  void clear() noexcept { truncate(0); }

private:
  template <typename Column> static void shorten(Column &column, std::size_t size) noexcept {
    while (column.size() > size) {
      column.pop_back();
    }
  }
  template <std::size_t... I> void push(std::index_sequence<I...>, Ts &&...fields) noexcept {
    const bool all = (std::get<I>(columns_).try_push_back(std::move(fields)).has_value() && ...);
    RELOCO_ASSERT(all, "soa_vector: there was room");
  }

  std::tuple<vector<Ts>...> columns_;
  std::size_t size_{0};
  std::size_t capacity_{0}; // that all columns have
};

} // namespace reloco
