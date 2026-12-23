// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file map_extras.hpp
 * @brief The part of Rust's map API every reloco map shares, written once: `keys()`/`values()` views,
 * `contains_key`, `try_get_key_value` and `try_entry_or_default`. Each map derives from `map_extras<Map, Key,
 * Mapped>` (CRTP), which reaches the map through its own `begin()`/`end()`, `contains`, `try_find` and
 * `try_entry_or_insert_with`.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"

#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco::detail {

/// Projects the `first` (key) of an entry.
struct entry_key {
  template <typename P> [[nodiscard]] const auto &operator()(const P &entry RELOCO_LIFETIMEBOUND) const noexcept {
    return entry.first;
  }
};

/// Projects the `second` (mapped value) of an entry.
struct entry_value {
  template <typename P> [[nodiscard]] const auto &operator()(const P &entry RELOCO_LIFETIMEBOUND) const noexcept {
    return entry.second;
  }
};

/** @brief A view of a map's entries through a projection (Rust's `Keys`/`Values`): iterates the map in place. */
template <typename It, typename Proj> class RELOCO_POINTER projected_entries {
public:
  class iterator {
  public:
    using iterator_category = std::forward_iterator_tag;
    using difference_type = std::ptrdiff_t;
    using reference = decltype(Proj{}(*std::declval<const It &>()));
    using value_type = std::remove_cv_t<std::remove_reference_t<reference>>;
    using pointer = void;

    iterator() noexcept = default;
    explicit iterator(It it) noexcept : it_(it) {}

    [[nodiscard]] reference operator*() const noexcept { return Proj{}(*it_); }
    iterator &operator++() noexcept {
      ++it_;
      return *this;
    }
    iterator operator++(int) noexcept {
      iterator old = *this;
      ++it_;
      return old;
    }
    [[nodiscard]] friend bool operator==(const iterator &a, const iterator &b) noexcept { return a.it_ == b.it_; }
    [[nodiscard]] friend bool operator!=(const iterator &a, const iterator &b) noexcept { return !(a == b); }

  private:
    It it_{};
  };

  projected_entries(It first, It last) noexcept : first_(first), last_(last) {}

  [[nodiscard]] iterator begin() const noexcept { return iterator(first_); }
  [[nodiscard]] iterator end() const noexcept { return iterator(last_); }
  [[nodiscard]] bool empty() const noexcept { return first_ == last_; }

private:
  It first_;
  It last_;
};

template <typename Map, typename Key, typename Mapped> class map_extras {
public:
  /** @brief The keys, in the map's order (Rust's `keys()`). */
  [[nodiscard]] auto keys() const & noexcept RELOCO_LIFETIMEBOUND {
    const Map &m = self();
    return projected_entries<decltype(m.begin()), entry_key>(m.begin(), m.end());
  }
  auto keys() const && = delete;

  /** @brief The mapped values, in the map's order (Rust's `values()`). */
  [[nodiscard]] auto values() const & noexcept RELOCO_LIFETIMEBOUND {
    const Map &m = self();
    return projected_entries<decltype(m.begin()), entry_value>(m.begin(), m.end());
  }
  auto values() const && = delete;

  /** @brief Whether @p key is present (Rust's `contains_key`). */
  template <typename K> [[nodiscard]] bool contains_key(const K &key) const noexcept { return self().contains(key); }

  /**
   * @brief The stored key and its mapped value for @p key (Rust's `get_key_value`), or `error::not_found`. The
   * stored key may differ from @p key where the comparison treats them as equal.
   */
  template <typename K>
  [[nodiscard]] result<std::pair<const Key &, const Mapped &>>
  try_get_key_value(const K &key) const & noexcept RELOCO_LIFETIMEBOUND {
    auto found = self().try_find(key);
    if (!found)
      return reloco::unexpected(found.error());
    return std::pair<const Key &, const Mapped &>(found->first, found->second);
  }
  template <typename K> auto try_get_key_value(const K &key) const && = delete;

  /**
   * @brief Rust's `entry(key).or_default()`: the mapped value for @p key, inserting `Mapped()` if it is absent.
   * Fails only if the insertion fails.
   */
  [[nodiscard]] result<Mapped &> try_entry_or_default(Key key) & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(std::is_nothrow_default_constructible_v<Mapped>, "or_default needs a default-constructible value");
    return self_mut().try_entry_or_insert_with(std::move(key), []() noexcept { return Mapped(); });
  }

protected:
  map_extras() noexcept = default;
  ~map_extras() = default;
  map_extras(const map_extras &) noexcept = default;
  map_extras(map_extras &&) noexcept = default;
  map_extras &operator=(const map_extras &) noexcept = default;
  map_extras &operator=(map_extras &&) noexcept = default;

private:
  // CRTP: every map_extras<Map, ...> is a base of a Map (each map derives from map_extras<itself, ...>).
  [[nodiscard]] const Map &self() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("map_extras<Map, ...> is only ever a base of Map, so *this is the base subobject of a Map") {
      return static_cast<const Map &>(*this);
    }
  }
  [[nodiscard]] Map &self_mut() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("map_extras<Map, ...> is only ever a base of Map, so *this is the base subobject of a Map") {
      return static_cast<Map &>(*this);
    }
  }
};

} // namespace reloco::detail
