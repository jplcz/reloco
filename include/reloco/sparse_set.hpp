// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sparse_set.hpp
 * @brief `sparse_set` / `inline_sparse_set<Universe>`: a set of small
 * unsigned integers with O(1) insert, erase and lookup, iterable as one
 * gap-free array.
 *
 * Two arrays back it. `dense` lists the members in insertion order (until
 * an erase reorders it); `sparse[k]` holds `k`'s position in `dense`. A
 * key is a member when `sparse[k] < size()` and `dense[sparse[k]] == k`, so
 * `clear()` only resets the size. `erase` moves the last member into the
 * freed slot ("swap-remove").
 *
 * Use it for entity or handle IDs, active-object lists, free-slot tracking
 * and anything else keyed by a dense integer range where iteration must
 * not skip holes. To attach data to each member, keep a parallel array
 * indexed by `position(k)` and mirror `erase` with a swap-remove at the
 * position `erase` reports.
 *
 * - `sparse_set<Index>` grows on demand: inserting key `k` extends the
 *   sparse array to `k + 1` entries, through the allocator. Memory is
 *   proportional to the largest key, so keep keys dense.
 * - `inline_sparse_set<Universe, Index>` holds keys `0 .. Universe-1`
 *   in fixed inline storage, with no allocation.
 *
 * @code
 * reloco::inline_sparse_set<64> active;
 * (void)active.try_insert(7);
 * (void)active.try_insert(3);
 * for (const std::uint32_t id : active) { ... } // 7, 3
 * active.erase(7);                            // 3 moves to position 0
 * @endcode
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "inline_vector.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief What `erase` did, for callers keeping a parallel array: the member at `from` moved to `to`. When the
 * erased key was the last member, `from == to` and nothing moved. */
struct sparse_set_erase_result {
  std::size_t to = 0;
  std::size_t from = 0;
};

namespace detail {

template <typename Index, typename Dense, typename Sparse> class sparse_set_base {
  static_assert(std::is_unsigned_v<Index>, "sparse_set: Index must be an unsigned integer type");

public:
  using index_type = Index;
  using size_type = std::size_t;

  /** @brief Whether @p key is a member. */
  [[nodiscard]] bool contains(Index key) const noexcept {
    if (static_cast<std::size_t>(key) >= sparse_.size())
      return false;

    const Index slot = sparse_[key];
    return static_cast<std::size_t>(slot) < dense_.size() && dense_[slot] == key;
  }

  /** @brief @p key's position in `dense()`, or none when it is not a member. */
  [[nodiscard]] optional<size_type> position(Index key) const noexcept {
    if (!contains(key))
      return nullopt;
    return static_cast<size_type>(sparse_[key]);
  }

  /** @brief Removes @p key by moving the last member into its slot. None when @p key was not a member. */
  [[nodiscard]] optional<sparse_set_erase_result> erase(Index key) & noexcept {
    if (!contains(key))
      return nullopt;

    const size_type to = sparse_[key];
    const size_type from = dense_.size() - 1;
    const Index last = dense_[from];
    dense_[to] = last;
    sparse_[last] = static_cast<Index>(to);
    dense_.pop_back();
    return sparse_set_erase_result{to, from};
  }

  /** @brief Removes every member in O(1): stale `sparse` entries fail the membership check. */
  void clear() & noexcept { dense_.clear(); }

  [[nodiscard]] size_type size() const noexcept { return dense_.size(); }
  [[nodiscard]] bool empty() const noexcept { return dense_.size() == 0; }

  /** @brief The members, gap-free, in insertion order until an `erase` reorders them. */
  [[nodiscard]] span<const Index> dense() const & noexcept RELOCO_LIFETIMEBOUND { return span<const Index>(dense_); }
  [[nodiscard]] auto begin() const & noexcept RELOCO_LIFETIMEBOUND { return dense_.begin(); }
  [[nodiscard]] auto end() const & noexcept RELOCO_LIFETIMEBOUND { return dense_.end(); }

protected:
  sparse_set_base() noexcept = default;
  explicit sparse_set_base(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : dense_(alloc), sparse_(alloc) {}

  /** Appends @p key, which the caller checked is in range and not a member. */
  [[nodiscard]] result<void> push(Index key) noexcept {
    const size_type slot = dense_.size();
    auto pushed = dense_.try_push_back(key);
    if (!pushed)
      return pushed;
    sparse_[key] = static_cast<Index>(slot);
    return {};
  }

  Dense dense_;
  Sparse sparse_;
};

} // namespace detail

/** @brief Heap-backed sparse set; the key range grows on demand through the allocator. */
template <typename Index = std::uint32_t>
class sparse_set : public detail::sparse_set_base<Index, vector<Index>, vector<Index>> {
  using base_t = detail::sparse_set_base<Index, vector<Index>, vector<Index>>;

public:
  explicit sparse_set(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept : base_t(alloc) {}

  /** @brief Adds @p key. `true` if it was added, `false` if it already was a member; an error only when growing
   * the storage failed (the set is then unchanged). */
  [[nodiscard]] result<bool> try_insert(Index key) & noexcept {
    if (this->contains(key))
      return false;
    const std::size_t needed = static_cast<std::size_t>(key) + 1;
    if (this->sparse_.size() < needed) {
      // Grow geometrically so ascending keys do not resize on every insert.
      std::size_t target = this->sparse_.size() * 2;
      if (target < needed)
        target = needed;
      auto grown = this->sparse_.try_resize(target);
      if (!grown) {
        grown = this->sparse_.try_resize(needed);
        if (!grown)
          return reloco::unexpected(grown.error());
      }
    }
    auto pushed = this->push(key);
    if (!pushed)
      return reloco::unexpected(pushed.error());
    return true;
  }

  /** @brief Reserves room for @p members members with keys below @p universe. */
  [[nodiscard]] result<void> try_reserve(std::size_t members, std::size_t universe) & noexcept {
    auto dense = this->dense_.try_reserve(members);
    if (!dense)
      return dense;
    if (this->sparse_.size() < universe)
      return this->sparse_.try_resize(universe);
    return {};
  }
};

/** @brief Allocation-free sparse set over the keys `0 .. Universe-1`. */
template <std::size_t Universe, typename Index = std::uint32_t>
class inline_sparse_set
    : public detail::sparse_set_base<Index, inline_vector<Index, Universe>, array<Index, Universe>> {
  static_assert(Universe != 0, "inline_sparse_set: Universe must be at least 1");
  static_assert(Universe - 1 <= static_cast<std::size_t>(static_cast<Index>(~Index{0})),
                "inline_sparse_set: Index cannot hold every key below Universe");

public:
  /** @brief The exclusive upper bound on keys. */
  static constexpr std::size_t universe = Universe;

  inline_sparse_set() noexcept = default;

  /** @brief Adds @p key. `true` if added, `false` if already a member; `error::out_of_range` when
   * `key >= Universe`. */
  [[nodiscard]] result<bool> try_insert(Index key) & noexcept {
    if (static_cast<std::size_t>(key) >= Universe)
      return reloco::unexpected(error::out_of_range);
    if (this->contains(key))
      return false;
    auto pushed = this->push(key);
    RELOCO_ASSERT(pushed.has_value(), "inline_sparse_set: dense storage holds Universe members");
    (void)pushed;
    return true;
  }
};

} // namespace reloco
