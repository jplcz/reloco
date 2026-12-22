// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flat_container_base.hpp
 * @brief Shared implementation for reloco's sorted, contiguous associative
 * containers (`flat_set`, `flat_map`, `inline_flat_set`, `inline_flat_map`).
 *
 * `flat_container_base<Storage, Compare, KeyOf>` factors out everything a
 * sorted-vector-backed associative container needs -- `try_insert`,
 * `contains`, `try_find`, `try_remove`, iteration, cloning -- so that
 * `flat_set<T, Compare>` and `flat_map<Key, Mapped, Compare>` (and their
 * fixed-capacity `inline_flat_set`/`inline_flat_map` counterparts) are thin
 * derived classes that only need to plug in:
 *
 * - `Storage`: the backing contiguous container, either `vector<T>`
 *   (heap-allocated, growable) or `inline_vector<T, Capacity>`
 *   (allocation-free, fixed-capacity) -- both already implement the exact
 *   same `try_insert_at`/`try_erase_at`/`try_clone`/`begin`/`end` surface
 *   (see `vector.hpp`/`inline_vector.hpp`), so the base needs no
 *   `if constexpr` branching to use either one as `Storage`.
 * - `Compare`: an ordering over `key_type`, exactly like
 *   `std::map`/`std::set`'s comparator.
 * - `KeyOf`: a stateless functor extracting `key_type` from `value_type`
 *   (`identity_key_of` for sets, where the element *is* the key;
 *   `pair_key_of` for maps, where `value_type` is `std::pair<Key, Mapped>`
 *   and the key is `.first`).
 *
 * Only two container-level operations are gated by whether `Storage`
 * supports them at all: `try_allocate`/`try_create` (present only for
 * `vector<T>`-backed containers, since `inline_vector<T, Capacity>` has no
 * allocator-taking factory to forward to) and `get_allocator()` (present
 * only when `Storage` exposes one). Everything else -- `try_clone`,
 * `size`/`capacity`/`empty`, mutation, lookup, iteration -- is available
 * unconditionally, because both `Storage` candidates already implement it
 * identically.
 *
 * The base is deliberately *not* a public reloco type: it is an
 * implementation detail (`reloco::detail`) that only concrete containers
 * derive from, exactly like `detail::has_try_clone_at_impl` and friends in
 * `concepts.hpp` are internal detection machinery rather than public API.
 */

#include "../concepts.hpp"
#include "../construction_helpers.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../rvalue_safety.hpp"

#include <algorithm>
#include <functional>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco::detail {

/**
 * @brief Key-extraction functor for set-like flat containers, where the
 * stored element *is* the key (used by `flat_set`/`inline_flat_set`).
 */
struct identity_key_of {
  template <typename T> constexpr const T &operator()(const T &value RELOCO_LIFETIMEBOUND) const noexcept {
    return value;
  }
};

/**
 * @brief Key-extraction functor for map-like flat containers storing
 * `std::pair<Key, Mapped>` elements (used by `flat_map`/`inline_flat_map`).
 */
struct pair_key_of {
  template <typename Pair> constexpr const auto &operator()(const Pair &value RELOCO_LIFETIMEBOUND) const noexcept {
    return value.first;
  }
};

/**
 * @brief Shared base for `flat_set`/`flat_map`/`inline_flat_set`/
 * `inline_flat_map`: a sorted, unique-key sequence backed directly by
 * `Storage` (a `vector<T>` or `inline_vector<T, Capacity>`), searched with
 * `std::lower_bound` rather than a node-based tree.
 */
template <typename Storage, typename Compare, typename KeyOf> class RELOCO_OWNER flat_container_base {
public:
  using storage_type = Storage;
  using value_type = typename Storage::value_type;
  using key_type = std::decay_t<decltype(KeyOf{}(std::declval<const value_type &>()))>;
  using size_type = typename Storage::size_type;
  using difference_type = typename Storage::difference_type;
  using reference = typename Storage::reference;
  using const_reference = typename Storage::const_reference;
  using pointer = typename Storage::pointer;
  using const_pointer = typename Storage::const_pointer;
  using iterator = typename Storage::iterator;
  using const_iterator = typename Storage::const_iterator;

  RELOCO_BLOCK_RVALUE_ACCESS(value_type);

  constexpr flat_container_base() noexcept = default;

  /**
   * @brief Constructs with an explicit allocator. Only participates in
   * overload resolution when `Storage` itself accepts one (i.e. `vector<T>`,
   * not `inline_vector<T, Capacity>`).
   */
  template <typename S = Storage, typename = std::enable_if_t<std::is_constructible_v<S, allocator_ref>>>
  constexpr explicit flat_container_base(allocator_ref alloc) noexcept : data_(alloc) {}

  /**
   * @brief Builds, optionally reserving capacity, using an explicit
   * allocator. Only available when `Storage::try_allocate` exists.
   */
  template <typename S = Storage, typename = std::enable_if_t<has_try_allocate_v<S, size_type>>>
  [[nodiscard]] static result<flat_container_base> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                size_type initial_cap = 0) noexcept {
    auto storage_res = Storage::try_allocate(alloc, initial_cap);
    if (!storage_res)
      return reloco::unexpected(storage_res.error());
    return flat_container_base(std::move(*storage_res));
  }

  /**
   * @brief Builds, optionally reserving capacity, using
   * `default_allocator()`. Only available when `Storage::try_create`
   * exists.
   */
  template <typename S = Storage, typename = std::enable_if_t<has_try_create_v<S, size_type>>>
  [[nodiscard]] static result<flat_container_base> try_create(size_type initial_cap = 0) noexcept {
    return try_allocate(default_allocator(), initial_cap);
  }

  /**
   * @brief Performs a deep copy using a specific allocator.
   */
  [[nodiscard]] result<flat_container_base> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto cloned_data = data_.try_clone(alloc);
    if (!cloned_data)
      return reloco::unexpected(cloned_data.error());
    return flat_container_base(std::move(*cloned_data));
  }

  /**
   * @brief Performs a deep copy, delegating to `Storage::try_clone()` for
   * the allocator choice (the storage's own bound allocator for
   * `vector<T>`, `default_allocator()` for `inline_vector<T, Capacity>`).
   */
  [[nodiscard]] result<flat_container_base> try_clone() const noexcept {
    auto cloned_data = data_.try_clone();
    if (!cloned_data)
      return reloco::unexpected(cloned_data.error());
    return flat_container_base(std::move(*cloned_data));
  }

  /**
   * @brief Returns the bound allocator. Only available when `Storage`
   * itself exposes one (i.e. `vector<T>`, not `inline_vector<T, Capacity>`).
   */
  template <typename S = Storage>
  [[nodiscard]] auto get_allocator() const noexcept -> decltype(std::declval<const S &>().get_allocator()) {
    return data_.get_allocator();
  }

  [[nodiscard]] size_type size() const noexcept { return data_.size(); }
  [[nodiscard]] size_type capacity() const noexcept { return data_.capacity(); }
  [[nodiscard]] bool empty() const noexcept { return data_.empty(); }

  /**
   * @brief Ensures storage for at least @p new_cap elements so later inserts
   * up to that count don't allocate. Fails with whatever
   * `Storage::try_reserve` fails with (allocation failure, or
   * `error::capacity_exceeded` for fixed-capacity storage); the container is
   * unchanged on failure.
   */
  [[nodiscard]] result<void> try_reserve(size_type new_cap) & noexcept { return data_.try_reserve(new_cap); }

  /**
   * @brief Releases unused capacity back to the allocator, if the storage
   * supports it.
   */
  [[nodiscard]] result<void> shrink_to_fit() & noexcept { return data_.shrink_to_fit(); }

  void clear() noexcept { data_.clear(); }

  /**
   * @brief Inserts @p value in sorted position, keyed by `KeyOf{}(value)`.
   * Fails with `error::already_exists` if an element with an equivalent key
   * is already present, or with whatever `Storage::try_insert_at` itself
   * can fail with (e.g. `error::capacity_exceeded` for a full
   * `inline_vector`-backed container).
   *
   * Takes @p value by value (the same "sink parameter" convention used by
   * `vector<T>::try_push_back`/`inline_vector<T,
   * Capacity>::try_push_back`/`sso_vector<T, InlineCapacity>::
   * try_push_back`), not by `value_type &&`: an rvalue-reference-only
   * parameter accepts only rvalues, rejecting an lvalue like a loop
   * variable outright and forcing callers to wrap every call site in an
   * explicit `std::move`/cast just to construct one; some compilers (e.g.
   * MSVC, for a same-type functional-style cast like `int(i)`) have also
   * been observed to not treat such a cast as a true rvalue in this
   * position. By-value sidesteps both problems: an rvalue argument moves
   * into @p value with no extra copy, and an lvalue argument copies once,
   * exactly as if `try_insert` had been written as two overloads (`const
   * value_type &`/`value_type &&`).
   */
  [[nodiscard]] result<value_type &>
  try_insert(value_type value) & noexcept RELOCO_LIFETIMEBOUND {
    // Bind through a named functor instance (rather than calling operator() on
    // a temporary `KeyOf{}`) to avoid a GCC -Wdangling-reference false
    // positive: GCC's escape analysis conservatively assumes a reference
    // returned from a call on a temporary object may dangle, even though
    // `KeyOf::operator()` merely forwards a reference into `value`.
    const KeyOf key_of{};
    const key_type &key = key_of(value);
    // An index, found through shared access, then the insert (Rust: `binary_search`, then `insert`).
    const size_type index = lower_index(key);
    if (holds_key_at(index, key)) {
      return reloco::unexpected(error::already_exists);
    }
    return data_.try_insert_at(index, std::move(value));
  }

  template <typename Key> [[nodiscard]] bool contains(const Key &key) const noexcept {
    auto it = find_pos(key);
    const KeyOf key_of{};
    return it != data_.end() && !comp_(key, key_of(*it));
  }

  template <typename Key>
  [[nodiscard]] result<const value_type &>
  try_find(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    auto it = find_pos(key);
    const KeyOf keyOf;
    if (it != data_.end() && !comp_(key, keyOf(*it))) {
      return *it;
    }
    return reloco::unexpected(error::not_found);
  }

  template <typename Key> [[nodiscard]] result<void> try_remove(const Key &key) & noexcept {
    const size_type index = lower_index(key);
    if (!holds_key_at(index, key)) {
      return reloco::unexpected(error::not_found);
    }
    auto res = data_.try_erase_at(index);
    if (!res) {
      return reloco::unexpected(res.error());
    }
    return {};
  }

  /**
   * @brief The first element whose key is not less than @p key (`std::map::lower_bound`), or `end()`. Binary
   * search: `O(log n)`.
   */
  template <typename Key>
  [[nodiscard]] const_iterator lower_bound(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    return find_pos(key);
  }
  template <typename Key> const_iterator lower_bound(const Key &) const && = delete;

  /** @brief The first element whose key is greater than @p key (`std::map::upper_bound`), or `end()`. */
  template <typename Key>
  [[nodiscard]] const_iterator upper_bound(const Key &key) const & noexcept RELOCO_LIFETIMEBOUND {
    return std::upper_bound(
        data_.begin(), data_.end(), key,
        [this](const Key &target, const value_type &elem) noexcept { return comp_(target, KeyOf{}(elem)); });
  }
  template <typename Key> const_iterator upper_bound(const Key &) const && = delete;

  /**
   * @brief Removes and returns the element with the smallest key (Rust `BTreeMap::pop_first`). Fails with
   * `error::container_empty` if there is none. Shifts every other element down: `O(n)`.
   */
  [[nodiscard]] result<value_type> try_pop_first() & noexcept { return try_take_at(0); }

  /**
   * @brief Removes and returns the element with the greatest key (Rust `BTreeMap::pop_last`). Fails with
   * `error::container_empty` if there is none. `O(1)`.
   */
  [[nodiscard]] result<value_type> try_pop_last() & noexcept {
    return data_.empty() ? result<value_type>(reloco::unexpected(error::container_empty))
                         : try_take_at(data_.size() - 1);
  }

  /**
   * @brief Keeps only the elements for which @p pred(element) returns `true`, in one pass that preserves their
   * order (Rust `Vec::retain`). @p pred sees each element as const.
   */
  template <typename Pred> void retain(Pred &&pred) & noexcept {
    data_.retain([&pred](const value_type &elem) noexcept { return pred(elem); });
  }

  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND { return data_.begin(); }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND { return data_.end(); }
  [[nodiscard]] const_iterator cbegin() const & noexcept RELOCO_LIFETIMEBOUND { return data_.cbegin(); }
  [[nodiscard]] const_iterator cend() const & noexcept RELOCO_LIFETIMEBOUND { return data_.cend(); }

  template <typename Fn> void for_each(Fn &&fn) const {
    for (size_type i = 0; i < data_.size(); ++i) {

      fn(data_[i]);
    }
  }

protected:
  /**
   * @brief Adopts an already-built `Storage` (e.g. the result of
   * `Storage::try_allocate`/`try_clone`). Used internally by this class and
   * by derived classes implementing their own factories.
   */
  explicit flat_container_base(Storage &&storage) noexcept : data_(std::move(storage)) {}

private:
  /** @brief Moves out the element at @p index and erases its slot. */
  [[nodiscard]] result<value_type> try_take_at(size_type index) noexcept {
    if (index >= data_.size()) {
      return reloco::unexpected(error::container_empty);
    }

    RELOCO_UNSAFE("moves the element out of its slot, which is erased right after; nothing reads the moved-from "
                  "element (Rust's Vec::remove reads it with ptr::read)") {
      value_type taken(std::move(data_[index]));
      if (auto res = data_.try_erase_at(index); !res) {
        return reloco::unexpected(res.error());
      }
      return taken;
    }
  }

  template <typename Key> [[nodiscard]] auto find_pos(const Key &key) const noexcept RELOCO_LIFETIMEBOUND {
    return std::lower_bound(
        data_.begin(), data_.end(), key,
        [this](const value_type &elem, const Key &target) noexcept { return comp_(KeyOf{}(elem), target); });
  }

  // The index find_pos(key) names: where key is, or would be inserted.
  template <typename Key> [[nodiscard]] size_type lower_index(const Key &key) const noexcept {
    return static_cast<size_type>(std::distance(data_.begin(), find_pos(key)));
  }

  // Whether the element at index (from lower_index) has a key equivalent to key.
  template <typename Key> [[nodiscard]] bool holds_key_at(size_type index, const Key &key) const noexcept {
    const auto it = data_.begin() + static_cast<std::ptrdiff_t>(index);
    return it != data_.end() && !comp_(key, KeyOf{}(*it));
  }

  template <typename Key> [[nodiscard]] auto find_pos(const Key &key) noexcept RELOCO_LIFETIMEBOUND {
    return std::lower_bound(
        data_.begin(), data_.end(), key,
        [this](const value_type &elem, const Key &target) noexcept { return comp_(KeyOf{}(elem), target); });
  }

  Storage data_;
  Compare comp_;
};

} // namespace reloco::detail
