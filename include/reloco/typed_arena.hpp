// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file typed_arena.hpp
 * @brief `typed_arena<T>`: an arena that hands out its objects through shared access (Rust's
 * `typed_arena::Arena<T>`).
 *
 * `try_alloc` takes the arena by `const` reference and returns the new object by mutable reference, as Rust's
 * `fn alloc(&self, value: T) -> &mut T` does. Each object is handed out once and stays where it is, owned by the
 * arena, until the arena is truncated, cleared or destroyed: the newest first. So a builder can keep making objects
 * while it holds the ones it made, which only borrow the arena, never each other. Objects may be of a class derived
 * from `T`, each in its own allocation (`unique_polymorphic_ptr<T>`).
 *
 * Reaching the objects again (`at`, `for_each`) and destroying them take the arena exclusively, so no reference
 * handed out is live then. The arena is never `Sync`: `try_alloc` changes it through shared access, unsynchronized.
 *
 * @code
 * reloco::typed_arena<node> nodes(alloc);
 * node &a = nodes.try_alloc(1).value();
 * node &b = nodes.try_alloc(2).value(); // a is still valid
 * a.next = b;
 * @endcode
 */

#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "unique_polymorphic_ptr.hpp"
#include "unsafe_cell.hpp"
#include "vector.hpp"

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class RELOCO_OWNER typed_arena : private detail::requires_explicit_send_sync {
public:
  explicit typed_arena(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : alloc_(alloc), items_(std::in_place, alloc) {}
  ~typed_arena() { clear(); }
  typed_arena(const typed_arena &) = delete;
  typed_arena &operator=(const typed_arena &) = delete;
  typed_arena(typed_arena &&) noexcept = default;
  typed_arena &operator=(typed_arena &&other) noexcept {
    if (this != &other) {
      clear();
      alloc_ = other.alloc_;
      items_ = std::move(other.items_);
    }
    return *this;
  }

  /**
   * @brief Makes a `U` (a `T`, or a class derived from it) from @p args, owned by the arena; the object, or the
   * failure to allocate or construct it. Objects made before stay valid.
   */
  template <typename U = T, typename... Args>
  [[nodiscard]] result<U &> try_alloc(Args &&...args) const & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(std::is_base_of_v<T, U>, "typed_arena::try_alloc: U must be T or derive from it");
    // Made before the arena is touched: U's constructor may allocate from this arena too.
    result<unique_polymorphic_ptr<T>> made =
        unique_polymorphic_ptr<T>::template try_allocate<U>(alloc_, std::forward<Args>(args)...);
    if (!made) {
      return unexpected(made.error());
    }
    RELOCO_UNSAFE("the arena is not Sync, and no reference to its list outlives a call: an object is constructed "
                  "before the list is reached, and a grown list moves the owners, never an object handed out") {
      const result<unique_polymorphic_ptr<T> &> kept = items_.get().try_emplace_back(std::move(*made));
      if (!kept) {
        return unexpected(kept.error());
      }
      return static_cast<U &>(**kept);
    }
  }

  /** @brief How many objects the arena owns. */
  [[nodiscard]] std::size_t size() const noexcept {
    RELOCO_UNSAFE("the arena is not Sync, and no reference to its list outlives a call: this only reads its length") {
      return items_.get().size();
    }
  }
  [[nodiscard]] bool empty() const noexcept { return size() == 0; }

  /** @brief The object made @p i-th (from 0); asserts (always on) that there is one. Needs the arena exclusively. */
  [[nodiscard]] T &at(std::size_t i) & noexcept RELOCO_LIFETIMEBOUND {
    vector<unique_polymorphic_ptr<T>> &items = items_.get_mut();
    RELOCO_ASSERT(i < items.size(), "typed_arena::at: no such object");
    return *items[i];
  }

  /**
   * @brief The object made @p i-th (from 0), shared; asserts (always on) that there is one. The arena may make more
   * while it is held: each object is boxed, so that never moves it (Rust's arenas hand out `&T` from `&self`).
   */
  [[nodiscard]] const T &at(std::size_t i) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the arena is not Sync, and no reference to its list outlives this call: the object it returns is "
                  "boxed, so growing the list never moves it") {
      const vector<unique_polymorphic_ptr<T>> &items = items_.get();
      RELOCO_ASSERT(i < items.size(), "typed_arena::at: no such object");
      return *items[i];
    }
  }

  /**
   * @brief The objects made @p i-th and @p j-th at once, both mutably (Rust's `get_disjoint_mut`); asserts (always
   * on) that both are there and that they are two. Needs the arena exclusively.
   */
  [[nodiscard]] std::pair<T &, T &> at_pair(std::size_t i, std::size_t j) & noexcept RELOCO_LIFETIMEBOUND {
    vector<unique_polymorphic_ptr<T>> &items = items_.get_mut();
    RELOCO_ASSERT(i < items.size() && j < items.size(), "typed_arena::at_pair: no such object");
    RELOCO_ASSERT(i != j, "typed_arena::at_pair: the same object twice");
    RELOCO_UNSAFE("i and j differ, so the two references are to two objects, each in its own allocation: as "
                  "Rust's get_disjoint_mut, they are taken through raw pointers, which the arena outlives") {
      T *const first = items[i].get();
      T *const second = items[j].get();
      return {*first, *second};
    }
  }

  /** @brief Where @p object is in the arena (the order made), comparing addresses only; none when not its own. */
  [[nodiscard]] optional<std::size_t> index_of(const T &object) const noexcept {
    RELOCO_UNSAFE("the arena is not Sync, and no reference to its list outlives a call: this only compares the "
                  "addresses its owners hold, reaching no object") {
      const vector<unique_polymorphic_ptr<T>> &items = items_.get();
      for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].get() == std::addressof(object)) {
          return i;
        }
      }
      return nullopt;
    }
  }

  /** @brief Calls @p f(T &) for each object, in the order made. Needs the arena exclusively. */
  template <typename F> void for_each(F &&f) & noexcept {
    vector<unique_polymorphic_ptr<T>> &items = items_.get_mut();
    for (std::size_t i = 0; i < items.size(); ++i) {
      f(*items[i]);
    }
  }

  /** @brief Destroys the objects past the first @p n, the newest first. */
  void truncate(std::size_t n) & noexcept {
    vector<unique_polymorphic_ptr<T>> &items = items_.get_mut();
    while (items.size() > n) {
      (void)items.try_pop_back();
    }
  }
  /** @brief Destroys every object, the newest first. */
  void clear() & noexcept { truncate(0); }

  [[nodiscard]] allocator_ref get_allocator() const noexcept { return alloc_; }

private:
  allocator_ref alloc_;
  unsafe_cell<vector<unique_polymorphic_ptr<T>>> items_; // the owners, in the order made
};

template <typename T>
struct RELOCO_UNSAFE("it owns its objects and an allocator handle; moved to another thread, only that thread reaches "
                     "them, if both may move")
    is_send<typed_arena<T>> : std::bool_constant<is_send_v<T> && is_send_v<allocator_ref>> {};

/** @brief `try_alloc` changes the arena through shared access without synchronization: never `Sync`. */
template <typename T> struct is_sync<typed_arena<T>> : std::false_type {};

} // namespace reloco
