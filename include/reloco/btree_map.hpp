// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file btree_map.hpp
 * @brief Unique-key ordered map backed by a B-tree, with the same interface as `tree_map`.
 *
 * `btree_map<Key, Mapped, Compare, B>` stores up to `2B - 1` entries per node, so it allocates and chases pointers
 * far less than the node-per-entry `tree_map`, stays balanced (every leaf at the same depth: O(log n) lookups,
 * insertions and removals, whatever the insertion order), and scans ranges along contiguous runs of entries. `B`
 * defaults to nodes of about 256 bytes of entries.
 *
 * Same API as `tree_map`: `try_insert`, `try_at`, `try_entry_or_insert{,_with}`, `try_entry_and_modify`,
 * `contains`, `try_remove`, `try_first_key_value`/`try_last_key_value`, `try_pop_first`/`try_pop_last`,
 * `lower_bound`/`upper_bound`, `range`/`range_mut`, `retain`, `into_keys`/`into_values`, `try_clone`, iteration in
 * key order. Differences, from entries moving between nodes as the tree changes:
 * - `Key` and `Mapped` need `noexcept` move constructors.
 * - Any insertion or removal invalidates iterators and references to entries (in `tree_map` only removing that
 *   entry does).
 * - `append` is `try_append`, which can fail with an allocation error.
 *
 * A failed `try_insert` leaves the map unchanged (all nodes a split needs are allocated first); removal never
 * allocates. Nothing recurses: stack use is a few locals plus one entry in flight.
 *
 * @code
 * auto map = reloco::btree_map<std::uint64_t, region>::try_create();
 * std::ignore = map->try_insert(0x1000, region{...});
 * for (const auto &[base, r] : map->range(reloco::range_from<std::uint64_t>{0x800}))
 *   visit(base, r);
 * @endcode
 */

#include "construction_helpers.hpp"
#include "container_ref.hpp"
#include "default_allocator.hpp"
#include "detail/btree_base.hpp"
#include "detail/map_extras.hpp"
#include "relocatable.hpp"

#include <utility>

namespace reloco {

template <typename Key, typename Mapped, typename Compare = std::less<Key>,
          std::size_t B = detail::btree_default_degree<std::pair<Key, Mapped>>()>
class RELOCO_OWNER btree_map : public detail::btree_base<std::pair<Key, Mapped>, Compare, detail::pair_key_of, B>,
                               public detail::map_extras<btree_map<Key, Mapped, Compare, B>, Key, Mapped> {
  using base = detail::btree_base<std::pair<Key, Mapped>, Compare, detail::pair_key_of, B>;

public:
  using key_type = Key;
  using mapped_type = Mapped;

  using base::base;
  using typename base::size_type;
  using typename base::value_type;

  [[nodiscard]] static result<btree_map> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    auto res = base::try_allocate(alloc);
    if (!res)
      return reloco::unexpected(res.error());
    return btree_map(std::move(*res));
  }

  [[nodiscard]] static result<btree_map> try_create() noexcept { return try_allocate(default_allocator()); }

  /**
   * @brief Performs a deep copy of the map using a specific allocator.
   */
  [[nodiscard]] result<btree_map> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto res = base::try_clone(alloc);
    if (!res)
      return reloco::unexpected(res.error());
    return btree_map(std::move(*res));
  }

  [[nodiscard]] result<btree_map> try_clone() const noexcept {
    auto res = base::try_clone();
    if (!res)
      return reloco::unexpected(res.error());
    return btree_map(std::move(*res));
  }

  /**
   * @brief Inserts (@p key, @p mapped) keyed by @p key. Fails with
   * `error::already_exists` if @p key is already present, returning a
   * reference to the newly inserted mapped value on success.
   */
  [[nodiscard]] result<mapped_type &>
  try_insert(key_type key, mapped_type mapped) & noexcept RELOCO_LIFETIMEBOUND {
    auto res = base::try_insert(value_type(std::move(key), std::move(mapped)));
    if (!res)
      return reloco::unexpected(res.error());
    return res->second;
  }

  /**
   * @brief Looks up @p key, returning a mutable reference to its mapped
   * value on success or `error::not_found` otherwise.
   */
  template <typename K>
  [[nodiscard]] result<mapped_type &> try_at(const K &key) & noexcept RELOCO_LIFETIMEBOUND {
    auto found = base::try_find(key);
    if (!found)
      return reloco::unexpected(found.error());
    // base::try_find only ever hands back const references (the *key* half
    // of the pair must stay immutable so the tree's ordering invariant
    // holds). Mutating just the mapped half cannot break that invariant,
    // exactly like flat_map::try_at's identical const_cast.
    // elements are stored const to protect the key; the mapped value is mutable by the API contract.
    RELOCO_UNSAFE("this map is borrowed mutably here; its entries are non-const value_type objects, and only the "
                  "mapped half, which the ordering and hashing ignore, is written through the result") {
      auto &mutable_pair = const_cast<value_type &>(found.value());
      return mutable_pair.second;
    }
  }

  /**
   * @brief Looks up @p key, returning a read-only reference to its mapped
   * value on success or `error::not_found` otherwise.
   */
  template <typename K>
  [[nodiscard]] result<const mapped_type &>
  try_at(const K &key) const & noexcept RELOCO_LIFETIMEBOUND {
    auto found = base::try_find(key);
    if (!found)
      return reloco::unexpected(found.error());
    return found->second;
  }

  /**
   * @brief Rust `HashMap::entry(key).or_insert(default_value)`
   * equivalent: returns a reference to the existing mapped value for
   * @p key, or inserts @p default_value and returns a reference to that.
   * Only fails if the insertion itself fails (e.g.
   * `error::allocation_failed`); an existing key is never overwritten.
   */
  [[nodiscard]] result<mapped_type &>
  try_entry_or_insert(key_type key, mapped_type default_value) & noexcept RELOCO_LIFETIMEBOUND {
    auto found = try_at(key);
    if (found)
      return found;
    return try_insert(std::move(key), std::move(default_value));
  }

  /**
   * @brief Rust `HashMap::entry(key).or_insert_with(f)` equivalent: like
   * `try_entry_or_insert`, but only invokes @p default_factory (and
   * constructs the mapped value) when @p key is actually absent.
   */
  template <typename F>
  [[nodiscard]] result<mapped_type &>
  try_entry_or_insert_with(key_type key, F &&default_factory) & noexcept RELOCO_LIFETIMEBOUND {
    auto found = try_at(key);
    if (found)
      return found;
    return try_insert(std::move(key), default_factory());
  }

  /**
   * @brief Rust `HashMap::entry(key).and_modify(f)` equivalent: invokes
   * @p modify with a mutable reference to the mapped value for @p key if
   * present, returning that reference; otherwise fails with
   * `error::not_found` without inserting anything.
   */
  template <typename K, typename F>
  [[nodiscard]] result<mapped_type &>
  try_entry_and_modify(const K &key, F &&modify) & noexcept RELOCO_LIFETIMEBOUND {
    auto found = try_at(key);
    if (found)
      modify(found.value());
    return found;
  }

  /**
   * @brief Rust `BTreeMap::first_key_value` equivalent: the (key, mapped
   * value) pair with the smallest key by `Compare`, without removing it.
   * Fails with `error::container_empty` if the map is empty.
   */
  [[nodiscard]] result<std::pair<std::reference_wrapper<const key_type>, std::reference_wrapper<const mapped_type>>>
  try_first_key_value() const & noexcept RELOCO_LIFETIMEBOUND {
    auto found = base::try_first();
    if (!found)
      return reloco::unexpected(found.error());
    const value_type &entry = found.value();
    return std::make_pair(std::cref(entry.first), std::cref(entry.second));
  }

  /**
   * @brief Rust `BTreeMap::last_key_value` equivalent: the (key, mapped
   * value) pair with the greatest key by `Compare`, without removing it.
   * Fails with `error::container_empty` if the map is empty.
   */
  [[nodiscard]] result<std::pair<std::reference_wrapper<const key_type>, std::reference_wrapper<const mapped_type>>>
  try_last_key_value() const & noexcept RELOCO_LIFETIMEBOUND {
    auto found = base::try_last();
    if (!found)
      return reloco::unexpected(found.error());
    const value_type &entry = found.value();
    return std::make_pair(std::cref(entry.first), std::cref(entry.second));
  }

  auto try_first_key_value() const && = delete;
  auto try_last_key_value() const && = delete;

  /**
   * @brief Rust `BTreeMap::pop_first` equivalent: removes and returns the
   * (key, mapped value) pair with the smallest key by `Compare`. Fails
   * with `error::container_empty` if the map is empty.
   */
  using base::try_pop_first;

  /**
   * @brief Rust `BTreeMap::pop_last` equivalent: removes and returns the
   * (key, mapped value) pair with the greatest key by `Compare`. Fails
   * with `error::container_empty` if the map is empty.
   */
  using base::try_pop_last;

  /**
   * @brief Rust `BTreeMap::append` equivalent: moves every entry out of @p other into `*this`; on a key collision
   * @p other's entry replaces this one's. Fails only if a node cannot be allocated: entries moved so far stay moved,
   * the rest stay in @p other.
   */
  [[nodiscard]] result<void> try_append(btree_map &other) & noexcept { return base::try_append(other); }

  /**
   * @brief Rust `BTreeMap::retain` equivalent: keeps only the entries for
   * which @p pred(key, mapped) returns `true`. @p pred receives a mutable
   * reference to the mapped value (mutating it cannot break the tree's key
   * ordering, exactly like `try_at`'s mutable overload) but only a
   * `const key_type &` for the key itself.
   */
  template <typename Pred> void retain(Pred &&pred) & noexcept {
    base::retain([&pred](const value_type &entry) noexcept {
      // elements are stored const to protect the key; the mapped value is mutable by the API contract.
      RELOCO_UNSAFE("the map is borrowed mutably (c or this); its entries are non-const value_type objects, and only "
                    "the mapped half, which the ordering and hashing ignore, is written through the result") {
        return pred(entry.first, const_cast<mapped_type &>(entry.second));
      }
    });
  }

  /** @brief Iterator of `range_mut`: yields `(const key &, mapped &)` pairs in key order. */
  class RELOCO_POINTER mut_iterator {
  public:
    using iterator_category = std::bidirectional_iterator_tag;
    using value_type = std::pair<const key_type &, mapped_type &>;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    using reference = value_type;

    explicit mut_iterator(typename base::const_iterator it) noexcept : it_(it) {}

    // Same contract as the wrapped tree iterator, which is not checked either
    [[nodiscard]] reference operator*() const noexcept {
      const auto &entry = *it_;
      // The mapped value is mutable by the API contract; only the key participates in ordering.
      RELOCO_UNSAFE("the range_mut that made this iterator borrows the map mutably; entries are non-const value_type "
                    "objects, and only the mapped half is handed out writable") {
        return reference(entry.first, const_cast<mapped_type &>(entry.second));
      }
    }
    mut_iterator &operator++() noexcept {
      ++it_;
      return *this;
    }
    mut_iterator &operator--() noexcept {
      --it_;
      return *this;
    }
    [[nodiscard]] bool operator==(const mut_iterator &other) const noexcept { return it_ == other.it_; }
    [[nodiscard]] bool operator!=(const mut_iterator &other) const noexcept { return it_ != other.it_; }

  private:
    typename base::const_iterator it_;
  };

  /** @brief View returned by `range_mut`. */
  class RELOCO_POINTER mut_range {
  public:
    explicit mut_range(typename base::const_range r) noexcept : range_(r) {}
    [[nodiscard]] mut_iterator begin() const noexcept { return mut_iterator(range_.begin()); }
    [[nodiscard]] mut_iterator end() const noexcept { return mut_iterator(range_.end()); }
    [[nodiscard]] bool empty() const noexcept { return range_.empty(); }

  private:
    typename base::const_range range_;
  };

  /**
   * @brief Rust `BTreeMap::range_mut` equivalent: like `range()` but each item is
   * `(const key &, mapped &)`, so values can be edited in place while the key
   * ordering stays safe.
   */
  template <typename R> [[nodiscard]] mut_range range_mut(const R &bounds) & noexcept RELOCO_LIFETIMEBOUND {
    return mut_range(base::range(bounds));
  }

  /**
   * @brief Rust `BTreeMap::into_keys` equivalent: moves every key, in order, into a
   * new @p Container (anything with `try_reserve` and `try_push_back`, e.g. `vector`).
   * Capacity is reserved first, so on failure the map is left untouched; on success
   * the map is empty.
   */
  template <typename Container> [[nodiscard]] result<Container> into_keys() && noexcept {
    auto out = detail::empty_with<Container>(base::get_allocator());
    if (auto reserved = out.try_reserve(base::size()); !reserved) {
      return reloco::unexpected(reserved.error());
    }
    while (auto entry = base::try_pop_first()) {
      if (auto pushed = out.try_push_back(std::move(entry->first)); !pushed) {
        return reloco::unexpected(pushed.error());
      }
    }
    return out;
  }

  /** @brief Rust `BTreeMap::into_values` equivalent; see `into_keys`. Values come out in key order. */
  template <typename Container> [[nodiscard]] result<Container> into_values() && noexcept {
    auto out = detail::empty_with<Container>(base::get_allocator());
    if (auto reserved = out.try_reserve(base::size()); !reserved) {
      return reloco::unexpected(reserved.error());
    }
    while (auto entry = base::try_pop_first()) {
      if (auto pushed = out.try_push_back(std::move(entry->second)); !pushed) {
        return reloco::unexpected(pushed.error());
      }
    }
    return out;
  }

private:
  explicit btree_map(base &&b) noexcept : base(std::move(b)) {}
};

/** @brief Adapts `reloco::btree_map` for `mutable_container_ref`, like `container_ref_traits<tree_map>`. */
template <typename Key, typename Mapped, typename Compare, std::size_t B>
struct container_ref_traits<btree_map<Key, Mapped, Compare, B>> {
  static constexpr bool is_associative = true;

  using element_type = Mapped;
  using key_type = Key;
  using container_type = btree_map<Key, Mapped, Compare, B>;

  static std::size_t size(const container_type &c) noexcept { return c.size(); }

  static bool empty(const container_type &c) noexcept { return c.empty(); }

  static void clear(container_type &c) noexcept { c.clear(); }

  static result<void> try_insert_at(container_type &c, key_type &&key, element_type &&value) noexcept {
    auto res = c.try_insert(std::move(key), std::move(value));
    if (!res) {
      return reloco::unexpected(res.error());
    }
    return {};
  }

  static result<void> try_erase(container_type &c, const key_type &key) noexcept { return c.try_remove(key); }

  static element_type *find(container_type &c, const key_type &key) noexcept {
    auto found_res = c.try_at(key);
    if (!found_res) {
      return nullptr;
    }
    return &found_res.value();
  }

  // Type-erased visitor context handed back to the visitor unchanged.
  static void for_each(container_type &c, void *visitor_ctx,
                       void (*visit)(void *, const key_type &, element_type &) noexcept) noexcept {
    c.for_each([visitor_ctx, visit](const typename container_type::value_type &entry) noexcept {
      // elements are stored const to protect the key; the mapped value is mutable by the API contract.
      RELOCO_UNSAFE("the map is borrowed mutably (c or this); its entries are non-const value_type objects, and only "
                    "the mapped half, which the ordering and hashing ignore, is written through the result") {
        visit(visitor_ctx, entry.first, const_cast<element_type &>(entry.second));
      }
    });
  }
};

/** @brief Trivially relocatable when `Compare` is: the nodes never point back into the map object. */
template <typename Key, typename Mapped, typename Compare, std::size_t B>
struct RELOCO_UNSAFE("its elements live in memory it points to, which never points back to it: it relocates when its "
                     "inline comparator does")
    is_trivially_relocatable<btree_map<Key, Mapped, Compare, B>> : is_trivially_relocatable<Compare> {};

} // namespace reloco
