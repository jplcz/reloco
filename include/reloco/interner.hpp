// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file interner.hpp
 * @brief Stores each distinct value once and gives it a number: equal values have the same one, so whole structures are
 * compared by comparing numbers (hash-consing). For types, constants and expressions; for text see
 * `string_interner.hpp`.
 *
 * @code
 * struct expression { op what; expr_id left, right; };             // with == and a std::hash
 * reloco::interner<expression, expr_id> all(alloc);
 * auto sum = all.try_intern({op::add, x, y});                      // result<expr_id>
 * auto same = all.try_intern({op::add, x, y});                     // the same number, and nothing new is stored
 * all[*sum].left;
 * @endcode
 *
 * The numbers are given in order from 0 on. Nothing is removed except by `truncate`, which forgets the newest. Values
 * that others choose need a keyed hash (`keyed_hash.hpp`), or they may all land in one place.
 */

#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "typed_index.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

namespace reloco {

/** @brief Each distinct @p T once, named by an @p Id, a `typed_index`. Move-only. */
template <typename T, typename Id, typename Hash = std::hash<T>, typename Equal = std::equal_to<>>
class RELOCO_OWNER interner {
public:
  explicit interner(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(), Hash hash = Hash(),
                    Equal equal = Equal()) noexcept
      : items_(alloc), table_(alloc), hash_(std::move(hash)), equal_(std::move(equal)) {}

  /** @brief The number of @p value, which is stored if it is new. After an error all is as before. */
  [[nodiscard]] result<Id> try_intern(T value) noexcept {
    const std::uint32_t hash = hash_of(value);
    if (const auto known = look_up(value, hash); known.has_value()) {
      return *known;
    }
    RELOCO_RETURN_IF_ERROR(try_make_room());
    RELOCO_ASSIGN_OR_RETURN(const Id id, items_.try_push_back(item{std::move(value), hash}));
    put(id.raw(), hash);
    return id;
  }
  /** @brief The number of a value that is equal to @p key and has the same hash, if there is one. */
  template <typename Key> [[nodiscard]] optional<Id> find(const Key &key) const noexcept {
    return look_up(key, hash_of(key));
  }
  /** @brief The value; the reference is good until another one is stored. */
  [[nodiscard]] const T &operator[](Id id) const & noexcept RELOCO_LIFETIMEBOUND { return items_[id].value; }
  const T &operator[](Id id) const && = delete;

  [[nodiscard]] bool contains(Id id) const noexcept { return items_.contains(id); }
  [[nodiscard]] index_range<Id> ids() const noexcept { return items_.ids(); }
  [[nodiscard]] std::size_t size() const noexcept { return items_.size(); }
  [[nodiscard]] bool empty() const noexcept { return items_.empty(); }

  /** @brief Forgets all but the first @p size values, to go back to an earlier state. */
  void truncate(std::size_t size) noexcept {
    if (size >= items_.size()) {
      return;
    }
    items_.truncate(size);
    fill();
  }
  void clear() noexcept { truncate(0); }

private:
  struct item {
    T value;
    std::uint32_t hash;
  };
  template <typename Key> [[nodiscard]] std::uint32_t hash_of(const Key &key) const noexcept {
    // Many hashes of integers are the integer: spread them over all bits.
    const std::uint64_t h = static_cast<std::uint64_t>(hash_(key)) * 0x9E3779B97F4A7C15U;
    return static_cast<std::uint32_t>(h >> 32U);
  }
  template <typename Key> [[nodiscard]] optional<Id> look_up(const Key &key, std::uint32_t hash) const noexcept {
    if (table_.size() == 0) {
      return nullopt;
    }
    for (std::size_t at = hash & (table_.size() - 1);; at = (at + 1) & (table_.size() - 1)) {
      const std::uint32_t n = table_[at];
      if (n == 0) {
        return nullopt;
      }
      const Id id(n - 1);
      if (items_[id].hash == hash && equal_(items_[id].value, key)) {
        return id;
      }
    }
  }
  void put(std::uint32_t number, std::uint32_t hash) noexcept {
    std::size_t at = hash & (table_.size() - 1);
    while (table_[at] != 0) {
      at = (at + 1) & (table_.size() - 1);
    }
    table_[at] = number + 1;
  }
  void fill() noexcept {
    for (std::uint32_t &n : table_) {
      n = 0;
    }
    for (const Id id : items_.ids()) {
      put(id.raw(), items_[id].hash);
    }
  }
  // A quarter of the table is always free, and its size is a power of two.
  [[nodiscard]] result<void> try_make_room() noexcept {
    if (items_.size() < table_.size() / 4 * 3) {
      return {};
    }
    if (table_.size() > SIZE_MAX / 2 / sizeof(std::uint32_t)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_RETURN_IF_ERROR(table_.try_resize(table_.size() == 0 ? 16 : table_.size() * 2));
    fill();
    return {};
  }

  index_vector<Id, item> items_;
  vector<std::uint32_t> table_; // numbers plus 1; 0: free
  Hash hash_;
  Equal equal_;
};

} // namespace reloco
