// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file btree_set.hpp
 * @brief Unique-element ordered set backed by a B-tree, with the same interface as `tree_set`.
 *
 * `btree_set<T, Compare, B>` stores up to `2B - 1` elements per node: fewer allocations and cache misses than the
 * node-per-element `tree_set`, always balanced, fast range scans. Same API as `tree_set` (`try_insert`, `contains`,
 * `try_find`, `try_remove`, `try_first`/`try_last`, `try_pop_first`/`try_pop_last`, `lower_bound`/`upper_bound`,
 * `range`, `retain`, `is_subset`/`is_superset`/`is_disjoint`, `try_clone`). Differences: `T` needs a `noexcept`
 * move constructor, any insertion or removal invalidates iterators and references, and `append` is the fallible
 * `try_append`. See `btree_map.hpp` and `detail/btree_base.hpp`.
 *
 * @code
 * auto ids = reloco::btree_set<std::uint32_t>::try_create();
 * std::ignore = ids->try_insert(42);
 * bool has = ids->contains(42U);
 * @endcode
 */

#include "container_ref.hpp"
#include "default_allocator.hpp"
#include "detail/btree_base.hpp"
#include "relocatable.hpp"

namespace reloco {

template <typename T, typename Compare = std::less<T>, std::size_t B = detail::btree_default_degree<T>()>
class RELOCO_OWNER btree_set : public detail::btree_base<T, Compare, detail::identity_key_of, B> {
  using base = detail::btree_base<T, Compare, detail::identity_key_of, B>;

public:
  using base::base;
  using base::is_disjoint;
  using base::is_subset;
  using base::is_superset;
  using base::retain;
  using base::try_append;
  using base::try_first;
  using base::try_insert;
  using base::try_last;
  using base::try_pop_first;
  using base::try_pop_last;
  using typename base::size_type;
  using typename base::value_type;

  [[nodiscard]] static result<btree_set> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    auto res = base::try_allocate(alloc);
    if (!res)
      return reloco::unexpected(res.error());
    return btree_set(std::move(*res));
  }

  [[nodiscard]] static result<btree_set> try_create() noexcept { return try_allocate(default_allocator()); }

  /**
   * @brief Performs a deep copy of the set using a specific allocator.
   */
  [[nodiscard]] result<btree_set> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto res = base::try_clone(alloc);
    if (!res)
      return reloco::unexpected(res.error());
    return btree_set(std::move(*res));
  }

  [[nodiscard]] result<btree_set> try_clone() const noexcept {
    auto res = base::try_clone();
    if (!res)
      return reloco::unexpected(res.error());
    return btree_set(std::move(*res));
  }

private:
  explicit btree_set(base &&b) noexcept : base(std::move(b)) {}
};

/** @brief Adapts `reloco::btree_set` for `mutable_container_ref`, like `container_ref_traits<tree_set>`. */
template <typename T, typename Compare, std::size_t B> struct container_ref_traits<btree_set<T, Compare, B>> {
  static constexpr bool is_associative = true;

  using element_type = T;
  using key_type = T;
  using container_type = btree_set<T, Compare, B>;

  static std::size_t size(const container_type &c) noexcept { return c.size(); }

  static bool empty(const container_type &c) noexcept { return c.empty(); }

  static void clear(container_type &c) noexcept { c.clear(); }

  static result<void> try_insert_at(container_type &c, key_type &&key, element_type &&value) noexcept {
    if (key != value) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto res = c.try_insert(std::move(value));
    if (!res) {
      return reloco::unexpected(res.error());
    }
    return {};
  }

  static result<void> try_erase(container_type &c, const key_type &key) noexcept { return c.try_remove(key); }

  static element_type *find(container_type &c, const key_type &key) noexcept {
    auto found_res = c.try_find(key);
    if (!found_res) {
      return nullptr;
    }
    // elements are stored const to protect the key; the mapped value is mutable by the API contract.
    RELOCO_UNSAFE("the set is borrowed mutably (c), and its elements are non-const objects; the caller must not change "
                  "what the ordering or hash reads (see findings: set elements handed out writable)") {
      return const_cast<element_type *>(&found_res.value());
    }
  }

  // Type-erased visitor context handed back to the visitor unchanged.
  static void for_each(container_type &c, void *visitor_ctx,
                       void (*visit)(void *, const key_type &, element_type &) noexcept) noexcept {
    // elements are stored const to protect the key; the mapped value is mutable by the API contract.
    c.for_each([visitor_ctx, visit](const T &val) noexcept {
      RELOCO_UNSAFE("the set is borrowed mutably (c), and its elements are non-const objects; the caller must not "
                    "change what the ordering or hash reads (see findings: set elements handed out writable)") {
        visit(visitor_ctx, val, const_cast<T &>(val));
      }
    });
  }
};

/** @brief Trivially relocatable when `Compare` is: the nodes never point back into the set object. */
template <typename T, typename Compare, std::size_t B>
struct RELOCO_UNSAFE("its elements live in memory it points to, which never points back to it: it relocates when its "
                     "inline comparator does")
    is_trivially_relocatable<btree_set<T, Compare, B>> : is_trivially_relocatable<Compare> {};

} // namespace reloco
