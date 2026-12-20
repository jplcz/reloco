// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file slot_map.hpp
 * @brief `reloco::slot_map<T>`: values addressed by generational keys.
 *
 * `try_insert` stores a value and returns a `slot_key`: a slot index plus the slot's generation. Removing the value
 * bumps the generation, so every key to it goes stale: `contains`, `try_get` and `remove` report it as missing even
 * after the slot holds a new value. Keys therefore work as safe weak references (entity ids, handles given to
 * other subsystems, graph nodes) where a plain index would silently reach the wrong object.
 *
 * Values sit in one dense array: iteration visits only live values and touches no holes. Insertion, lookup and
 * removal are O(1); removal moves the last value into the hole, so positions in `values()` change while keys do not.
 *
 * A slot whose generation would wrap is retired rather than reused, so a stale key can never match again. Each slot
 * survives 2^31 reuses before that happens.
 *
 * @code
 * reloco::slot_map<texture> textures;
 * auto key = textures.try_insert(load("grass.png"));
 * if (!key) return reloco::unexpected(key.error());
 * if (auto tex = textures.try_get(*key)) bind(*tex);
 * textures.remove(*key);          // *key is now stale
 * textures.contains(*key);        // false, also once the slot is reused
 * @endcode
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief Generational key into a `slot_map`. A default-constructed key is null and never matches a value. */
struct slot_key {
  std::uint32_t index = UINT32_MAX;
  std::uint32_t generation = 0; ///< Odd while the value lives; 0 only in the null key.

  [[nodiscard]] constexpr bool is_null() const noexcept { return generation == 0; }

  friend constexpr bool operator==(slot_key a, slot_key b) noexcept {
    return a.index == b.index && a.generation == b.generation;
  }
  friend constexpr bool operator!=(slot_key a, slot_key b) noexcept { return !(a == b); }
  friend constexpr bool operator<(slot_key a, slot_key b) noexcept {
    return a.index != b.index ? a.index < b.index : a.generation < b.generation;
  }
};

/** @brief Dense storage of `T` addressed by `slot_key`. Move-only. */
template <typename T> class RELOCO_OWNER slot_map {
public:
  using value_type = T;
  using key_type = slot_key;
  using size_type = std::size_t;

  /** @brief The most values a slot_map holds: indices are 32-bit and `UINT32_MAX` marks "none". */
  static constexpr size_type max_size = UINT32_MAX - 1;

  explicit slot_map(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : values_(alloc), owners_(alloc), slots_(alloc) {}

  slot_map(slot_map &&other) noexcept
      : values_(std::move(other.values_)), owners_(std::move(other.owners_)), slots_(std::move(other.slots_)),
        free_head_(std::exchange(other.free_head_, npos)) {}
  slot_map &operator=(slot_map &&other) noexcept {
    if (this != &other) {
      values_ = std::move(other.values_);
      owners_ = std::move(other.owners_);
      slots_ = std::move(other.slots_);
      free_head_ = std::exchange(other.free_head_, npos);
    }
    return *this;
  }
  slot_map(const slot_map &) = delete;
  slot_map &operator=(const slot_map &) = delete;

  /** @brief Makes room for @p count values in total, so that many inserts cannot fail for lack of memory. */
  [[nodiscard]] result<void> try_reserve(size_type count) & noexcept {
    if (count > max_size)
      return reloco::unexpected(error::capacity_exceeded);
    if (auto r = values_.try_reserve(count); !r)
      return r;
    if (auto r = owners_.try_reserve(count); !r)
      return r;
    return slots_.try_reserve(count);
  }

  /** @brief Constructs a value in place and returns its key. Nothing changes on failure. */
  template <typename... Args> [[nodiscard]] result<slot_key> try_emplace(Args &&...args) & noexcept {
    static_assert(std::is_nothrow_constructible_v<T, Args &&...>, "slot_map: T must construct without throwing");
    const size_type live = values_.size();
    const bool reuse = free_head_ != npos;
    if (live >= max_size || (!reuse && slots_.size() >= max_size))
      return reloco::unexpected(error::capacity_exceeded);
    // Grow every array first; after this, nothing below can fail.
    if (auto r = values_.try_reserve(live + 1); !r)
      return reloco::unexpected(r.error());
    if (auto r = owners_.try_reserve(live + 1); !r)
      return reloco::unexpected(r.error());
    if (!reuse) {
      if (auto r = slots_.try_reserve(slots_.size() + 1); !r)
        return reloco::unexpected(r.error());
    }
    if (auto r = values_.try_emplace_back(std::forward<Args>(args)...); !r)
      return reloco::unexpected(r.error());

    const std::uint32_t index = reuse ? free_head_ : static_cast<std::uint32_t>(slots_.size());
    if (reuse) {
      free_head_ = slots_[index].link;
    } else {
      const auto pushed = slots_.try_push_back(slot{0, npos});
      RELOCO_ASSERT(pushed.has_value(), "slot_map: reserved slot push failed");
      (void)pushed;
    }
    const auto owned = owners_.try_push_back(index);
    RELOCO_ASSERT(owned.has_value(), "slot_map: reserved owner push failed");
    (void)owned;

    slot &s = slots_[index];
    s.generation += 1; // even (free) -> odd (live)
    s.link = static_cast<std::uint32_t>(live);
    return slot_key{index, s.generation};
  }

  /** @brief Stores @p value and returns its key. */
  [[nodiscard]] result<slot_key> try_insert(T value) & noexcept { return try_emplace(std::move(value)); }

  /** @brief Whether @p key names a live value. */
  [[nodiscard]] bool contains(slot_key key) const noexcept { return live_position(key).has_value(); }

  /** @brief The value @p key names, or `error::not_found` when the key is null or stale. */
  [[nodiscard]] result<T &> try_get(slot_key key) & noexcept RELOCO_LIFETIMEBOUND {
    const auto pos = live_position(key);
    if (!pos)
      return reloco::unexpected(error::not_found);
    return values_[*pos];
  }

  /** @copydoc try_get */
  [[nodiscard]] result<const T &> try_get(slot_key key) const & noexcept RELOCO_LIFETIMEBOUND {
    const auto pos = live_position(key);
    if (!pos)
      return reloco::unexpected(error::not_found);
    return values_[*pos];
  }

  /** @brief Removes the value @p key names and returns it; none when the key is null or stale. */
  [[nodiscard]] optional<T> remove(slot_key key) & noexcept {
    const auto pos = live_position(key);
    if (!pos)
      return nullopt;

    RELOCO_UNSAFE("moves the value out of its slot, which is erased right after; nothing reads the moved-from value") {
      optional<T> out(std::move(values_[*pos]));
      erase_at(*pos);
      return out;
    }
  }

  /** @brief Removes the value @p key names. `false` when the key is null or stale. */
  bool erase(slot_key key) & noexcept {
    const auto pos = live_position(key);
    if (!pos)
      return false;
    erase_at(*pos);
    return true;
  }

  /** @brief Removes every value. Every key handed out so far goes stale; capacity is kept. */
  void clear() noexcept {
    for (size_type i = 0; i < owners_.size(); ++i)
      release_slot(owners_[i]);
    values_.clear();
    owners_.clear();
  }

  [[nodiscard]] size_type size() const noexcept { return values_.size(); }
  [[nodiscard]] bool empty() const noexcept { return values_.empty(); }

  /** @brief The live values, densely packed; positions change on removal. */
  [[nodiscard]] span<T> values() & noexcept RELOCO_LIFETIMEBOUND { return span<T>(values_); }
  [[nodiscard]] span<const T> values() const & noexcept RELOCO_LIFETIMEBOUND { return span<const T>(values_); }

  /** @brief The key of the value at @p position in `values()`. */
  [[nodiscard]] slot_key key_at(size_type position) const noexcept {
    RELOCO_ASSERT(position < owners_.size(), "slot_map::key_at: position out of range");
    const std::uint32_t index = owners_[position];
    return slot_key{index, slots_[index].generation};
  }

  [[nodiscard]] auto begin() & noexcept RELOCO_LIFETIMEBOUND { return values_.begin(); }
  [[nodiscard]] auto end() & noexcept RELOCO_LIFETIMEBOUND { return values_.end(); }
  [[nodiscard]] auto begin() const & noexcept RELOCO_LIFETIMEBOUND { return values_.begin(); }
  [[nodiscard]] auto end() const & noexcept RELOCO_LIFETIMEBOUND { return values_.end(); }

private:
  static constexpr std::uint32_t npos = UINT32_MAX;

  struct slot {
    std::uint32_t generation; ///< Even: free or retired. Odd: live.
    std::uint32_t link;       ///< Live: position in values_. Free: next free slot, or npos.
  };

  [[nodiscard]] optional<size_type> live_position(slot_key key) const noexcept {
    if (key.index >= slots_.size() || (key.generation & 1U) == 0)
      return nullopt;

    const slot &s = slots_[key.index];
    if (s.generation != key.generation)
      return nullopt;
    return static_cast<size_type>(s.link);
  }

  void release_slot(std::uint32_t index) noexcept {

    slot &s = slots_[index];
    if (s.generation == UINT32_MAX) {
      // The next generation would wrap to 0 and could revive stale keys: retire the slot for good.
      s.generation = 0;
      s.link = npos;
      return;
    }
    s.generation += 1; // odd (live) -> even (free)
    s.link = free_head_;
    free_head_ = index;
  }

  void erase_at(size_type pos) noexcept {
    release_slot(owners_[pos]);
    const size_type last = values_.size() - 1;
    const auto moved_value = values_.try_swap_remove(pos);
    const auto moved_owner = owners_.try_swap_remove(pos);
    RELOCO_ASSERT(moved_value.has_value() && moved_owner.has_value(), "slot_map: swap_remove of a live position");
    (void)moved_value;
    (void)moved_owner;

    if (pos != last)
      slots_[owners_[pos]].link = static_cast<std::uint32_t>(pos & UINT32_MAX);
    // pos < size() <= max_size
  }

  vector<T> values_;
  vector<std::uint32_t> owners_; ///< owners_[p] is the slot of values_[p].
  vector<slot> slots_;
  std::uint32_t free_head_ = npos;
};

} // namespace reloco
