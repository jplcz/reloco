// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cell.hpp
 * @brief Rust `Cell<T>`/`RefCell<T>` equivalents: interior mutability
 * through a shared (`const`) reference.
 *
 * Every other reloco container enforces exclusive/shared access through
 * C++'s ordinary `const`/non-`const` reference rules. `cell<T>` and
 * `ref_cell<T>` deliberately opt out of that for a single, contained
 * value, exactly like Rust's `std::cell::Cell`/`std::cell::RefCell`:
 *
 * - `cell<T>` allows `set()`/`replace()` through a `const cell<T>&` for
 *   any `T` (they only move the value in and out); `get()` additionally
 *   requires a `noexcept` copy constructor (Rust's `T: Copy` bound), and
 *   `take()` requires `T` to be default constructible (Rust's `T:
 *   Default` bound). No runtime bookkeeping is needed at all -- every
 *   access moves or copies the whole value in or out, so there is never
 *   a live reference into the cell for a concurrent mutation to
 *   invalidate.
 * - `ref_cell<T>` allows borrowing a reference to a non-`Copy` `T`
 *   in-place, tracking the borrow state at runtime (an exclusive borrow,
 *   any number of shared borrows, or none) instead of at compile time.
 *   `try_borrow()`/`try_borrow_mut()` return `result<ref_guard>`/
 *   `result<mut_guard>` (reloco's fallible tier: `error::busy` on
 *   conflict, never trapping), while `borrow()`/`borrow_mut()` are the
 *   checked tier that `RELOCO_ASSERT`s instead -- matching the
 *   checked/fallible/unsafe convention used throughout reloco (see
 *   `docs/hardened-containers.md`), and Rust's own `RefCell::borrow()`/
 *   `borrow_mut()`, which panic on conflict.
 *
 * Both types are single-threaded only, matching Rust's `Cell`/`RefCell`
 * (`!Sync`); see `mutex.hpp` for a thread-safe alternative.
 */

#include "detail/assert.hpp"
#include "detail/special_member_gates.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "span.hpp"

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Interior-mutability wrapper allowing mutation through a shared
 * (`const`) reference, matching Rust's `std::cell::Cell<T>`.
 *
 * `set()`/`replace()` move the value in and out, so they work for any
 * `T` (Rust's `Cell::set`/`Cell::replace` place no bound on `T` either).
 * Only `get()` requires a `noexcept` copy constructor (Rust's `T: Copy`
 * bound) since it is the sole accessor that hands back a copy rather
 * than moving; likewise `take()` only requires `T` to be default
 * constructible (Rust's `T: Default` bound on `Cell::take`), not
 * copyable. Because every access moves or copies the whole value in or
 * out, there is never a live reference into the cell for a concurrent
 * mutation to invalidate, so no runtime borrow tracking is needed.
 */
template <typename T> class cell : private detail::requires_explicit_send_sync {
public:
  constexpr cell() noexcept(std::is_nothrow_default_constructible_v<T>) : value_() {}
  constexpr explicit cell(T value) noexcept(std::is_nothrow_move_constructible_v<T>) : value_(std::move(value)) {}

  /**
   * @brief Returns a copy of the current value. Requires a `noexcept`
   * copy constructor (Rust's `Cell<T>: Copy` bound on `get()`); every
   * `cell<T>` method is `noexcept`, so a throwing copy could never be
   * reported and would call `std::terminate` instead.
   */
  [[nodiscard]] constexpr T get() const noexcept {
    static_assert(std::is_nothrow_copy_constructible_v<T>,
                  "cell<T>::get() requires a noexcept copy constructible T (Rust's Cell<T>::get() requires T: Copy)");
    return value_;
  }

  /**
   * @brief Overwrites the value with @p value, dropping the previous one.
   */
  constexpr void set(T value) const & noexcept(std::is_nothrow_move_assignable_v<T>) { value_ = std::move(value); }

  /**
   * @brief Overwrites the value with @p value, returning the previous one.
   */
  [[nodiscard]] constexpr T replace(T value) const & noexcept(std::is_nothrow_move_constructible_v<T> &&
                                                              std::is_nothrow_move_assignable_v<T>) {
    return std::exchange(value_, std::move(value));
  }

  /**
   * @brief Replaces the value with a default-constructed `T`, returning
   * the previous value. Requires a default constructible `T` (Rust's
   * `T: Default` bound on `Cell::take`), not a copyable one.
   */
  [[nodiscard]] constexpr T take() const & noexcept(std::is_nothrow_default_constructible_v<T> &&
                                                    std::is_nothrow_move_constructible_v<T> &&
                                                    std::is_nothrow_move_assignable_v<T>) {
    return replace(T());
  }

  /** @brief Swaps the values of two cells (Rust's `Cell::swap`); swapping a cell with itself does nothing. */
  constexpr void swap(const cell &other) const & noexcept(std::is_nothrow_swappable_v<T>) {
    if (this != &other) {
      using std::swap;
      swap(value_, other.value_);
    }
  }

  /**
   * @brief Sets the value to `f(get())` (Rust's `Cell::update`, for a `T: Copy`): `f` gets a copy, never a
   * reference into the cell, so it may use the cell itself.
   */
  template <typename F>
  constexpr void update(F &&f) const & noexcept(std::is_nothrow_invocable_v<F, T> &&
                                                std::is_nothrow_move_assignable_v<T>) {
    set(std::forward<F>(f)(get()));
  }

  /** @brief The value, through exclusive access to the cell: nothing else can reach it (Rust's `Cell::get_mut`). */
  [[nodiscard]] constexpr T &get_mut() & noexcept RELOCO_LIFETIMEBOUND { return value_; }

  /** @brief Takes the value out of the cell, which no one else can reach (Rust's `Cell::into_inner`). */
  [[nodiscard]] constexpr T into_inner() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    return std::move(value_);
  }

  /**
   * @brief The value's address (Rust's `Cell::as_ptr`). Taking it is safe; reading or writing through it is not,
   * as a `set` through any holder of the cell may overlap.
   */
  [[nodiscard]] T *as_ptr() const noexcept { return std::addressof(value_); }

  /**
   * @brief Views a value as a cell (Rust's `Cell::from_mut`): every holder of the view may get and set it through a
   * shared reference. @p value is lent for as long as the view lives.
   */
  [[nodiscard]] static const cell &from_mut(T &value RELOCO_LIFETIMEBOUND) noexcept {
    static_assert(sizeof(cell) == sizeof(T) && alignof(cell) == alignof(T) && std::is_standard_layout_v<cell>,
                  "cell<T> must be laid out as exactly one T");
    RELOCO_UNSAFE("cell<T> is a standard-layout wrapper of exactly one T (checked above), so the value is viewed in "
                  "place; the exclusive borrow becomes the cell's shared one, as Cell::from_mut") {
      return *reinterpret_cast<const cell *>(std::addressof(value));
    }
  }

private:
  // Interior mutability is the purpose of `cell` (Rust's Cell, which wraps an UnsafeCell); it stays copyable.
  RELOCO_UNSAFE(
      "cell is not Sync, and every access moves or copies the whole value: no reference to it is ever lent out")
  mutable T value_;
};

/**
 * @brief Views @p s as cells: every holder of the view may get and set its elements through a shared reference, as
 * Rust's `Cell::from_mut(s).as_slice_of_cells()`. @p s is lent for as long as the view lives. Single-threaded, as
 * `cell` (`!Sync`).
 */
template <typename T> [[nodiscard]] span<const cell<T>> cells_of(span<T> s RELOCO_LIFETIMEBOUND) noexcept {
  static_assert(!std::is_const_v<T>, "cells_of needs elements it may set (Rust's Cell::from_mut takes &mut)");
  static_assert(sizeof(cell<T>) == sizeof(T) && alignof(cell<T>) == alignof(T) && std::is_standard_layout_v<cell<T>>,
                "cell<T> must be laid out as exactly one T");
  RELOCO_UNSAFE("cell<T> is a standard-layout wrapper of exactly one T (checked above), so the elements are viewed "
                "in place; the span's exclusive borrow becomes the cells' shared one, as Cell::from_mut") {
    return span<const cell<T>>(reinterpret_cast<const cell<T> *>(s.data()), s.size());
  }
}

template <typename T> class ref_cell;

namespace detail {
/**
 * @brief A `ref_cell` borrow narrowed to a part of the value: `cell_ref<P>` and
 * `cell_ref_mut<P>`. Its type names only the part, as Rust's `Ref<'_, U>` does.
 */
template <typename P, bool Exclusive> class RELOCO_POINTER cell_borrow {
  using stored = std::conditional_t<std::is_lvalue_reference_v<P>, std::remove_reference_t<P> *, P>;
  // A view is handed out as a copy (`&str` from `Ref<str>`); a value that cannot be copied, by reference.
  using deref_type =
      std::conditional_t<std::is_lvalue_reference_v<P> || std::is_copy_constructible_v<P>, P, const P &>;

public:
  cell_borrow(cell_borrow &&other) noexcept
      : state_(other.state_), live_(other.live_), value_(std::move(other.value_)) {
    other.state_ = nullptr;
    other.live_ = false;
  }

  /**
   * @brief A value lent with no cell borrow: what a function returning a `cell_ref` gives when the value comes from
   * no cell (an empty value, or one computed from data held outside any cell). @p value must not refer into a cell.
   */
  [[nodiscard]] static cell_borrow unborrowed(P value) noexcept {
    if constexpr (std::is_lvalue_reference_v<P>) {
      return cell_borrow(nullptr, &value);
    } else {
      return cell_borrow(nullptr, std::move(value));
    }
  }
  cell_borrow(const cell_borrow &) = delete;
  cell_borrow &operator=(cell_borrow &&) = delete;
  cell_borrow &operator=(const cell_borrow &) = delete;

  ~cell_borrow() noexcept {
    RELOCO_UNSAFE("state_ is null (moved from, or unborrowed) or the borrow count of the cell whose borrow this took "
                  "over, which outlives it") {
      if (state_ != nullptr) {
        if constexpr (Exclusive) {
          ++*state_; // exclusive borrows count down from -1: map_split may hold it in two parts
        } else {
          --*state_;
        }
      }
    }
  }

  /**
   * @brief The part: the reference the projection returned, a copy of the view it made, or a reference to a value
   * that cannot be copied. Each borrows this object, as the `&str` a `Ref<str>` derefs to does: it is good while
   * this holds the cell's borrow.
   */
  [[nodiscard]] deref_type operator*() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(live_, "ref_cell borrow used after being moved from");
    if constexpr (std::is_lvalue_reference_v<P>) {
      RELOCO_UNSAFE("live_, checked above: the borrow is held (or none was needed), and value_ points into the "
                    "value") {
        return static_cast<P>(*value_);
      }
    } else {
      return value_;
    }
  }

  /**
   * @brief Another borrow of the same part (Rust's `Ref::clone`): the cell counts one more shared borrow. Only for a
   * shared borrow of a part that can be copied (a reference, or a view).
   */
  template <bool E = Exclusive, std::enable_if_t<!E && std::is_copy_constructible_v<stored>, int> = 0>
  [[nodiscard]] cell_borrow clone() const noexcept {
    RELOCO_ASSERT(live_, "ref_cell borrow used after being moved from");
    RELOCO_UNSAFE("live_, checked above: state_ is null (unborrowed) or the count of the cell this borrow holds, which "
                  "outlives it") {
      if (state_ != nullptr) {
        ++*state_;
      }
    }
    return cell_borrow(state_, value_);
  }

  [[nodiscard]] auto operator->() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(live_, "ref_cell borrow used after being moved from");
    if constexpr (std::is_lvalue_reference_v<P>) {
      return value_;
    } else {
      return &value_;
    }
  }

private:
  // What map hands its projection: the part with the cell's borrow, not a borrow of this object, which map consumes
  // (Rust's `Ref::map` takes the `Ref` by value and keeps only its `'b`). A reference into the value, a copy of a view
  // of it, or a value that cannot be copied, moved out.
  using map_arg = std::conditional_t<std::is_lvalue_reference_v<P> || std::is_copy_constructible_v<P>, P, P &&>;

public:
  /**
   * @brief Narrows this borrow further (Rust's `Ref::map` of a mapped `Ref`): `f` receives the part and returns a
   * reference into it or a view of it; the result keeps the same borrow. Consumes this one. A part that cannot be
   * copied is moved into `f`, which then cannot return a reference into it (it goes with this borrow).
   */
  template <typename F, typename Q = std::invoke_result_t<F, map_arg>>
  [[nodiscard]] cell_borrow<Q, Exclusive> map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, map_arg>) {
    static_assert(std::is_lvalue_reference_v<P> || std::is_copy_constructible_v<P> || !std::is_reference_v<Q>,
                  "cell_borrow::map: a part moved out of this borrow cannot be referred to after it");
    RELOCO_ASSERT(live_, "ref_cell borrow used after being moved from");
    Q projected = std::forward<F>(f)(take_part());
    std::ptrdiff_t *state = state_;
    state_ = nullptr;
    live_ = false;
    if constexpr (std::is_lvalue_reference_v<Q>) {
      return cell_borrow<Q, Exclusive>(state, &projected);
    } else {
      return cell_borrow<Q, Exclusive>(state, std::move(projected));
    }
  }

private:
  // The part, for map: see map_arg.
  [[nodiscard]] map_arg take_part() noexcept {
    if constexpr (std::is_lvalue_reference_v<P>) {
      RELOCO_UNSAFE("map asserted live_: value_ points into the value the cell's borrow, which map passes on, holds") {
        return static_cast<P>(*value_);
      }
    } else if constexpr (std::is_copy_constructible_v<P>) {
      return value_;
    } else {
      return std::move(value_);
    }
  }

  template <typename> friend class reloco::ref_cell;
  template <typename, bool> friend class cell_borrow;
  cell_borrow(std::ptrdiff_t *state RELOCO_LIFETIMEBOUND, stored value) noexcept
      : state_(state), live_(true), value_(std::move(value)) {}
  std::ptrdiff_t *state_;
  bool live_;
  stored value_;
};
} // namespace detail

namespace detail {
/**
 * @brief The value and borrow count of a `ref_cell`, with the copy and move Rust gives `RefCell`. A copy is
 * `RefCell::clone` (a shared borrow of the source, trapping if it is borrowed mutably, and a fresh unborrowed cell);
 * an assignment is `clone_from` (this cell exclusively). A move needs the source unborrowed, as Rust's static rule
 * does: no guard may still point into it. The gates on `ref_cell` delete whichever of these `T` lacks.
 */
template <typename T> class ref_cell_storage {
protected:
  template <typename... Args>
  constexpr explicit ref_cell_storage(std::in_place_t, Args &&...args) noexcept(
      std::is_nothrow_constructible_v<T, Args &&...>)
      : value_(std::forward<Args>(args)...), borrow_state_(0) {}
  ref_cell_storage(const ref_cell_storage &other) noexcept(std::is_nothrow_copy_constructible_v<T>)
      : value_(other.lent()), borrow_state_(0) {}
  ref_cell_storage(ref_cell_storage &&other) noexcept(std::is_nothrow_move_constructible_v<T>)
      : value_(other.released()), borrow_state_(0) {}
  ref_cell_storage &operator=(const ref_cell_storage &other) noexcept(std::is_nothrow_copy_assignable_v<T>) {
    if (this != &other) {
      RELOCO_ASSERT(borrow_state_ == 0, "ref_cell: assigned to while borrowed");
      value_ = other.lent();
    }
    return *this;
  }
  ref_cell_storage &operator=(ref_cell_storage &&other) noexcept(std::is_nothrow_move_assignable_v<T>) {
    if (this != &other) {
      RELOCO_ASSERT(borrow_state_ == 0, "ref_cell: assigned to while borrowed");
      value_ = other.released();
    }
    return *this;
  }
  ~ref_cell_storage() = default;

  // Interior mutability is the purpose of `ref_cell` (Rust's RefCell, which wraps UnsafeCells).
  RELOCO_UNSAFE("ref_cell is not Sync; a reference to the value is lent only by a guard the borrow count admitted")
  mutable T value_;
  RELOCO_UNSAFE("ref_cell is not Sync, so one thread at a time counts borrows")
  mutable std::ptrdiff_t borrow_state_;

private:
  // The source of a copy: read as a shared borrow would, which a mutable borrow excludes.
  [[nodiscard]] const T &lent() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(borrow_state_ >= 0, "ref_cell: copied while mutably borrowed");
    return value_;
  }
  // The source of a move: no guard may point into it.
  [[nodiscard]] T &&released() noexcept {
    RELOCO_ASSERT(borrow_state_ == 0, "ref_cell: moved while borrowed");
    return std::move(value_);
  }
};
} // namespace detail

/**
 * @brief A shared `ref_cell` borrow of a part of its value, made by
 * `ref_guard::map` (Rust's `std::cell::Ref<U>` as `Ref::map` makes it).
 *
 * @tparam P What the projection returned: a reference into the value
 * (`const U &`), or a view of it such as a `string_view` or a `span` (C++'s
 * `&str` and `&[T]`), kept by value. Keeps the shared borrow until destroyed.
 */
template <typename P> using cell_ref = detail::cell_borrow<P, false>;

/**
 * @brief The exclusive counterpart of `cell_ref`, made by `mut_guard::map`
 * (Rust's `RefMut<U>` as `RefMut::map` makes it).
 */
template <typename P> using cell_ref_mut = detail::cell_borrow<P, true>;

/**
 * @brief Interior-mutability wrapper that tracks its borrow state at
 * runtime, matching Rust's `std::cell::RefCell<T>`.
 *
 * At most one exclusive (`mut_guard`) borrow, or any number of concurrent
 * shared (`ref_guard`) borrows, may be outstanding at once; both guard
 * types release their borrow automatically on destruction (they are
 * move-only, matching every other reloco RAII guard).
 */
template <typename T>
class RELOCO_OWNER ref_cell
    : private detail::requires_explicit_send_sync,
      private detail::ref_cell_storage<T>,
      private detail::copy_ctor_gate<std::is_copy_constructible_v<T>>,
      private detail::move_ctor_gate<std::is_move_constructible_v<T>>,
      private detail::copy_assign_gate<std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>>,
      private detail::move_assign_gate<std::is_move_constructible_v<T> && std::is_move_assignable_v<T>> {
  using storage = detail::ref_cell_storage<T>;
  using storage::borrow_state_;
  using storage::value_;

public:
  /**
   * @brief A live shared borrow of the wrapped value. Move-only; releases
   * the borrow on destruction.
   */
  class RELOCO_POINTER ref_guard {
  public:
    RELOCO_BLOCK_RVALUE_ACCESS(T);

    ref_guard(ref_guard &&other) noexcept : cell_(other.cell_) { other.cell_ = nullptr; }
    ref_guard(const ref_guard &) = delete;
    ref_guard &operator=(ref_guard &&) = delete;
    ref_guard &operator=(const ref_guard &) = delete;

    ~ref_guard() noexcept {
      RELOCO_UNSAFE("cell_ is null (moved from) or the cell this guard borrows, which outlives it") {
        if (cell_ != nullptr)
          --cell_->borrow_state_;
      }
    }

    [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "ref_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null, checked above: the cell this guard borrows, which outlives it") {
        return cell_->value_;
      }
    }

    [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "ref_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null, checked above: the cell this guard borrows, which outlives it") {
        return &cell_->value_;
      }
    }

    /**
     * @brief Narrows this borrow to a part of the value (Rust's `Ref::map`).
     * `f` receives `const T &` and returns a reference into it, or a view of
     * it such as a `string_view`; the result keeps the shared borrow until
     * destroyed. Consumes this guard.
     *
     * Use it to return "a borrow of just this field" from a function, such
     * as a view of text the cell holds.
     */
    template <typename F, typename P = std::invoke_result_t<F, const T &>>
    [[nodiscard]] cell_ref<P> map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, const T &>) {
      RELOCO_ASSERT(cell_ != nullptr, "ref_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above) and this guard holds a shared borrow of it; the borrow "
                    "passes to the result (this guard is consumed), which keeps the projection only while it holds it") {
        P projected = std::forward<F>(f)(static_cast<const T &>(cell_->value_));
        const ref_cell *cell = cell_;
        cell_ = nullptr;
        if constexpr (std::is_lvalue_reference_v<P>) {
          return cell_ref<P>(&cell->borrow_state_, &projected);
        } else {
          return cell_ref<P>(&cell->borrow_state_, std::move(projected));
        }
      }
    }

    /**
     * @brief `map` whose projection may fail (Rust's `Ref::filter_map`, keeping the error): `f` receives `const T &`
     * and returns an `expected` of the part. On success the result keeps the shared borrow, as `map`'s does; on
     * failure the borrow ends here and the error is returned. Consumes this guard.
     *
     * Use it to build a value from the cell's contents that may borrow them (a view of its text) where building can
     * fail, such as by allocating.
     */
    template <typename F, typename R = std::invoke_result_t<F, const T &>>
    [[nodiscard]] expected<cell_ref<typename R::value_type>, typename R::error_type>
    try_map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, const T &>) {
      using P = typename R::value_type;
      RELOCO_ASSERT(cell_ != nullptr, "ref_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above) and this guard holds a shared borrow of it; on success the "
                    "borrow passes to the result (this guard is consumed), on failure it ends here") {
        R projected = std::forward<F>(f)(static_cast<const T &>(cell_->value_));
        const ref_cell *cell = cell_;
        cell_ = nullptr;
        if (!projected) {
          --cell->borrow_state_;
          return unexpected<typename R::error_type>(std::move(projected).error());
        }
        if constexpr (std::is_lvalue_reference_v<P>) {
          return cell_ref<P>(&cell->borrow_state_, &*projected);
        } else {
          return cell_ref<P>(&cell->borrow_state_, std::move(*projected));
        }
      }
    }

    /** @brief Another shared borrow of the cell (Rust's `Ref::clone`): the cell counts one more. */
    [[nodiscard]] ref_guard clone() const noexcept {
      RELOCO_ASSERT(cell_ != nullptr, "ref_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null, checked above: the cell this guard borrows, which outlives it") {
        ++cell_->borrow_state_;
      }
      return ref_guard(cell_);
    }

    /**
     * @brief Splits this borrow into two parts of the value (Rust's `Ref::map_split`): `f` receives `const T &` and
     * returns a `std::pair` of references into it or views of it; each part keeps a shared borrow until destroyed.
     * Consumes this guard.
     */
    template <typename F, typename R = std::invoke_result_t<F, const T &>>
    [[nodiscard]] std::pair<cell_ref<typename R::first_type>, cell_ref<typename R::second_type>>
    map_split(F &&f) && noexcept(std::is_nothrow_invocable_v<F, const T &>) {
      RELOCO_ASSERT(cell_ != nullptr, "ref_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above) and this guard holds a shared borrow of it; the borrow "
                    "passes to the first part and the cell counts one more for the second") {
        R parts = std::forward<F>(f)(static_cast<const T &>(cell_->value_));
        const ref_cell *cell = cell_;
        cell_ = nullptr;
        ++cell->borrow_state_;
        return {part<typename R::first_type, false>(&cell->borrow_state_,
                                                    std::forward<typename R::first_type>(parts.first)),
                part<typename R::second_type, false>(&cell->borrow_state_,
                                                     std::forward<typename R::second_type>(parts.second))};
      }
    }

  private:
    friend class ref_cell;
    explicit ref_guard(const ref_cell *cell RELOCO_LIFETIMEBOUND) noexcept : cell_(cell) {}
    const ref_cell *cell_;
  };

  /**
   * @brief A live exclusive borrow of the wrapped value. Move-only;
   * releases the borrow on destruction.
   */
  class RELOCO_POINTER mut_guard {
  public:
    RELOCO_BLOCK_RVALUE_ACCESS(T);

    mut_guard(mut_guard &&other) noexcept : cell_(other.cell_) { other.cell_ = nullptr; }
    mut_guard(const mut_guard &) = delete;
    mut_guard &operator=(mut_guard &&) = delete;
    mut_guard &operator=(const mut_guard &) = delete;

    ~mut_guard() noexcept {
      RELOCO_UNSAFE("cell_ is null (moved from) or the cell this guard borrows, which outlives it") {
        if (cell_ != nullptr)
          ++cell_->borrow_state_;
      }
    }

    [[nodiscard]] T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "mut_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null, checked above: the cell this guard borrows, which outlives it") {
        return cell_->value_;
      }
    }

    [[nodiscard]] T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(cell_ != nullptr, "mut_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null, checked above: the cell this guard borrows, which outlives it") {
        return &cell_->value_;
      }
    }

    /**
     * @brief Narrows this borrow to a part of the value (Rust's
     * `RefMut::map`). `f` receives `T &` and returns a reference into it, or
     * a view of it such as a `span`; the result keeps the exclusive borrow
     * until destroyed. Consumes this guard.
     */
    template <typename F, typename P = std::invoke_result_t<F, T &>>
    [[nodiscard]] cell_ref_mut<P> map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, T &>) {
      RELOCO_ASSERT(cell_ != nullptr, "mut_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above) and this guard holds the exclusive borrow of it; the borrow "
                    "passes to the result (this guard is consumed), which keeps the projection only while it holds it") {
        P projected = std::forward<F>(f)(cell_->value_);
        const ref_cell *cell = cell_;
        cell_ = nullptr;
        if constexpr (std::is_lvalue_reference_v<P>) {
          return cell_ref_mut<P>(&cell->borrow_state_, &projected);
        } else {
          return cell_ref_mut<P>(&cell->borrow_state_, std::move(projected));
        }
      }
    }

    /**
     * @brief `map` whose projection may fail (Rust's `RefMut::filter_map`, keeping the error): `f` receives `T &` and
     * returns an `expected` of the part. On success the result keeps the exclusive borrow; on failure the borrow ends
     * here and the error is returned. Consumes this guard.
     */
    template <typename F, typename R = std::invoke_result_t<F, T &>>
    [[nodiscard]] expected<cell_ref_mut<typename R::value_type>, typename R::error_type>
    try_map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, T &>) {
      using P = typename R::value_type;
      RELOCO_ASSERT(cell_ != nullptr, "mut_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above) and this guard holds the exclusive borrow of it; on success "
                    "the borrow passes to the result (this guard is consumed), on failure it ends here") {
        R projected = std::forward<F>(f)(cell_->value_);
        const ref_cell *cell = cell_;
        cell_ = nullptr;
        if (!projected) {
          ++cell->borrow_state_;
          return unexpected<typename R::error_type>(std::move(projected).error());
        }
        if constexpr (std::is_lvalue_reference_v<P>) {
          return cell_ref_mut<P>(&cell->borrow_state_, &*projected);
        } else {
          return cell_ref_mut<P>(&cell->borrow_state_, std::move(*projected));
        }
      }
    }

    /**
     * @brief Splits this borrow into two disjoint parts of the value (Rust's `RefMut::map_split`): `f` receives `T &`
     * and returns a `std::pair` of references into it or views of it, which must not overlap; each part keeps the
     * exclusive borrow until both are destroyed. Consumes this guard.
     */
    template <typename F, typename R = std::invoke_result_t<F, T &>>
    [[nodiscard]] std::pair<cell_ref_mut<typename R::first_type>, cell_ref_mut<typename R::second_type>>
    map_split(F &&f) && noexcept(std::is_nothrow_invocable_v<F, T &>) {
      RELOCO_ASSERT(cell_ != nullptr, "mut_guard used after being moved from");
      RELOCO_UNSAFE("cell_ is not null (asserted above) and this guard holds the exclusive borrow of it; the borrow "
                    "passes to both parts, which count it twice (-2), and f gives them disjoint parts") {
        R parts = std::forward<F>(f)(cell_->value_);
        const ref_cell *cell = cell_;
        cell_ = nullptr;
        --cell->borrow_state_;
        return {part<typename R::first_type, true>(&cell->borrow_state_,
                                                   std::forward<typename R::first_type>(parts.first)),
                part<typename R::second_type, true>(&cell->borrow_state_,
                                                    std::forward<typename R::second_type>(parts.second))};
      }
    }

  private:
    friend class ref_cell;
    explicit mut_guard(const ref_cell *cell RELOCO_LIFETIMEBOUND) noexcept : cell_(cell) {}
    const ref_cell *cell_;
  };

  constexpr ref_cell() noexcept(std::is_nothrow_default_constructible_v<T>) : storage(std::in_place) {}
  constexpr explicit ref_cell(T value) noexcept(std::is_nothrow_move_constructible_v<T>)
      : storage(std::in_place, std::move(value)) {}
  /** @brief Builds the value in place, from @p args: for a value that cannot be moved, or has no default. */
  template <typename... Args>
  constexpr explicit ref_cell(std::in_place_t, Args &&...args) noexcept(
      std::is_nothrow_constructible_v<T, Args &&...>)
      : storage(std::in_place, std::forward<Args>(args)...) {}

  /**
   * @brief Attempts to acquire a shared borrow. Fails with `error::busy`
   * if the value is currently exclusively borrowed.
   */
  [[nodiscard]] result<ref_guard> try_borrow() const & noexcept RELOCO_LIFETIMEBOUND {
    if (borrow_state_ < 0)
      return reloco::unexpected(error::busy);
    ++borrow_state_;
    return ref_guard(this);
  }

  /**
   * @brief Attempts to acquire an exclusive borrow. Fails with
   * `error::busy` if the value is currently borrowed at all (shared or
   * exclusive). `const`, like Rust's `RefCell::try_borrow_mut(&self)`: the cell refuses an overlapping borrow at run
   * time, so asking for one is not a change to the cell.
   */
  [[nodiscard]] result<mut_guard> try_borrow_mut() const & noexcept RELOCO_LIFETIMEBOUND {
    if (borrow_state_ != 0)
      return reloco::unexpected(error::busy);
    borrow_state_ = -1;
    return mut_guard(this);
  }

  /**
   * @brief Acquires a shared borrow, `RELOCO_ASSERT`-trapping instead of
   * returning `error::busy` on conflict; matches Rust's panicking
   * `RefCell::borrow()`.
   */
  [[nodiscard]] ref_guard borrow() const & noexcept RELOCO_LIFETIMEBOUND {
    auto borrowed = try_borrow();
    RELOCO_ASSERT(borrowed.has_value(), "ref_cell: already mutably borrowed");
    return std::move(borrowed).value();
  }

  /**
   * @brief Acquires an exclusive borrow, `RELOCO_ASSERT`-trapping instead
   * of returning `error::busy` on conflict; matches Rust's panicking
   * `RefCell::borrow_mut()`.
   */
  [[nodiscard]] mut_guard borrow_mut() const & noexcept RELOCO_LIFETIMEBOUND {
    auto borrowed = try_borrow_mut();
    RELOCO_ASSERT(borrowed.has_value(), "ref_cell: already borrowed");
    return std::move(borrowed).value();
  }

  /**
   * @brief Direct, uncounted mutable access -- sound exactly when the
   * caller already holds an exclusive `ref_cell&` (matching Rust's
   * `RefCell::get_mut()`, which borrows `&mut self` at compile time
   * instead of tracking a runtime count).
   */
  [[nodiscard]] T &get_mut() & noexcept RELOCO_LIFETIMEBOUND { return value_; }

  /** @brief Replaces the value, returning the previous one (Rust's `RefCell::replace`); traps if it is borrowed. */
  [[nodiscard]] T replace(T value) const & noexcept(std::is_nothrow_move_constructible_v<T> &&
                                                    std::is_nothrow_move_assignable_v<T>) {
    const mut_guard guard = borrow_mut();
    return std::exchange(*guard, std::move(value));
  }

  /**
   * @brief Replaces the value with `f(value)`, returning the previous one (Rust's `RefCell::replace_with`): `f` gets
   * the value exclusively borrowed. Traps if it is borrowed.
   */
  template <typename F>
  [[nodiscard]] T replace_with(F &&f) const & noexcept(std::is_nothrow_invocable_v<F, T &> &&
                                                       std::is_nothrow_move_constructible_v<T> &&
                                                       std::is_nothrow_move_assignable_v<T>) {
    const mut_guard guard = borrow_mut();
    T next = std::forward<F>(f)(*guard);
    return std::exchange(*guard, std::move(next));
  }

  /**
   * @brief Swaps the values of two cells (Rust's `RefCell::swap`); traps if either is borrowed. Swapping a cell with
   * itself does nothing.
   */
  void swap(const ref_cell &other) const & noexcept(std::is_nothrow_swappable_v<T>) {
    if (this == &other) {
      return;
    }
    const mut_guard mine = borrow_mut();
    const mut_guard theirs = other.borrow_mut();
    using std::swap;
    swap(*mine, *theirs);
  }

  /** @brief Takes the value, leaving a default one (Rust's `RefCell::take`, `T: Default`); traps if borrowed. */
  [[nodiscard]] T take() const & noexcept(std::is_nothrow_default_constructible_v<T> &&
                                          std::is_nothrow_move_constructible_v<T> &&
                                          std::is_nothrow_move_assignable_v<T>) {
    return replace(T());
  }

  /** @brief Takes the value out of the cell, which must be unborrowed (Rust's `RefCell::into_inner`). */
  [[nodiscard]] T into_inner() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    RELOCO_ASSERT(borrow_state_ == 0, "ref_cell: into_inner while borrowed");
    return std::move(value_);
  }

  /**
   * @brief The value, with no borrow counted, unless it is mutably borrowed now (Rust's unsafe
   * `RefCell::try_borrow_unguarded`). Unsafe: nothing stops a later `borrow_mut` while the reference is used.
   */
  RELOCO_UNSAFE("callers take no mutable borrow of the cell while the reference is used")
  [[nodiscard]] result<const T &> try_borrow_unguarded() const & noexcept RELOCO_LIFETIMEBOUND {
    if (borrow_state_ < 0)
      return reloco::unexpected(error::busy);
    return value_;
  }

  /**
   * @brief The value's address, with no borrow counted (Rust's `RefCell::as_ptr()`). Taking it is safe; reading
   * or writing through it is not, as the borrow count does not see it: only for a protocol of the caller's own,
   * such as readers another lock or gate admits while no exclusive borrow writes what they read.
   */
  [[nodiscard]] T *as_ptr() const noexcept { return std::addressof(value_); }

private:
  // One part of a split borrow (map_split): a reference into the value or a view of it, with the cell's count.
  template <typename P, bool Exclusive, typename V>
  [[nodiscard]] static detail::cell_borrow<P, Exclusive> part(std::ptrdiff_t *state RELOCO_LIFETIMEBOUND,
                                                              V &&value RELOCO_LIFETIMEBOUND) noexcept {
    if constexpr (std::is_lvalue_reference_v<P>) {
      return detail::cell_borrow<P, Exclusive>(state, std::addressof(value));
    } else {
      return detail::cell_borrow<P, Exclusive>(state, std::forward<V>(value));
    }
  }
};

/**
 * @brief `cell<T>` is `Send` exactly when `T` is (moving the whole cell to
 * another thread is fine exactly when moving a bare `T` would be), but
 * never `Sync`: `set()`/`replace()` mutate through a `const cell<T>&` with
 * no synchronization at all, matching Rust's `Cell<T>` (never `Sync`,
 * regardless of `T`).
 */
template <typename T>
struct RELOCO_UNSAFE("it owns its T and nothing else; moved to another thread, only that thread reaches the T")
    is_send<cell<T>> : is_send<T> {};

/** @brief See the file-level documentation above: `cell<T>`'s unsynchronized
 * interior mutability makes it never `Sync`, regardless of `T`. */
template <typename T> struct is_sync<cell<T>> : std::false_type {};

/** @brief Same rationale as `is_send<cell<T>>`: `ref_cell<T>`'s runtime
 * borrow flag is a plain, unsynchronized `std::ptrdiff_t`. */
template <typename T>
struct RELOCO_UNSAFE("it owns its T and a plain borrow flag; moved to another thread, only that thread reaches either")
    is_send<ref_cell<T>> : is_send<T> {};

/** @brief Same rationale as `is_sync<cell<T>>`: `ref_cell<T>`'s borrow
 * flag has no synchronization, so it is never `Sync`, regardless of `T`. */
template <typename T> struct is_sync<ref_cell<T>> : std::false_type {};

} // namespace reloco
