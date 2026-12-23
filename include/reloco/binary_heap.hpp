// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file binary_heap.hpp
 * @brief Allocator-backed priority queue, matching Rust's
 * `std::collections::BinaryHeap<T>`.
 *
 * `binary_heap<T, Compare>` is a thin wrapper around `vector<T>` (see
 * `vector.hpp`) maintaining the standard binary max-heap invariant via
 * `<algorithm>`'s `push_heap`/`pop_heap`/`make_heap`/`sort_heap`, exactly
 * like `std::priority_queue<T, std::vector<T>, Compare>` but with reloco's
 * fallible/tri-tier access conventions layered on top. With the default
 * `Compare = std::less<T>`, `try_pop()`/`peek()` always return the
 * greatest element first (a max-heap), matching both `std::priority_queue`
 * and Rust's `BinaryHeap` defaults; pass `std::greater<T>` for a min-heap.
 *
 * Every fallible entry point returns `reloco::result<T>` (see `error.hpp`).
 */

#include "error.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

namespace reloco {

/**
 * @brief Allocator-backed binary max-heap (min-heap with `Compare =
 * std::greater<T>`).
 *
 * Iteration (`begin()`/`end()`) walks the elements in unspecified heap
 * order, not sorted order -- matching Rust's `BinaryHeap::iter()` -- and is
 * `const`-only since mutating an element in place could silently break the
 * heap invariant. Use `try_pop()` repeatedly, or `into_sorted_vec()`, to
 * obtain elements in priority order.
 */
template <typename T, typename Compare = std::less<T>> class RELOCO_OWNER binary_heap {
public:
  using value_type = T;
  using size_type = typename vector<T>::size_type;
  using const_iterator = typename vector<T>::const_iterator;

  constexpr binary_heap() noexcept = default;

  [[nodiscard]] static result<binary_heap> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                        size_type initial_cap = 0) noexcept {
    auto vec_res = vector<T>::try_allocate(alloc, initial_cap);
    if (!vec_res)
      return reloco::unexpected(vec_res.error());
    return binary_heap(std::move(*vec_res));
  }

  [[nodiscard]] static result<binary_heap> try_create(size_type initial_cap = 0) noexcept {
    return try_allocate(default_allocator(), initial_cap);
  }

  /**
   * @brief Performs a deep copy of the heap using a specific allocator.
   */
  [[nodiscard]] result<binary_heap> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    auto vec_res = data_.try_clone(alloc);
    if (!vec_res)
      return reloco::unexpected(vec_res.error());
    return binary_heap(std::move(*vec_res));
  }

  [[nodiscard]] result<binary_heap> try_clone() const noexcept { return try_clone(data_.get_allocator()); }

  [[nodiscard]] constexpr size_type size() const noexcept { return data_.size(); }

  [[nodiscard]] constexpr bool empty() const noexcept { return data_.empty(); }

  [[nodiscard]] result<void> try_reserve(size_type new_cap) & noexcept { return data_.try_reserve(new_cap); }

  /**
   * @brief Rust `BinaryHeap::push` equivalent: inserts @p value and
   * restores the heap invariant.
   */
  [[nodiscard]] result<void> try_push(T value) & noexcept {
    auto res = data_.try_push_back(std::move(value));
    if (!res)
      return reloco::unexpected(res.error());
    std::push_heap(data_.begin(), data_.end(), comp_);
    return {};
  }

  /**
   * @brief Rust `BinaryHeap::pop` equivalent: removes and returns the
   * greatest element (by `Compare`), restoring the heap invariant. Fails
   * with `error::container_empty` if the heap is empty.
   */
  [[nodiscard]] result<T> try_pop() & noexcept {
    if (data_.empty())
      return reloco::unexpected(error::container_empty);
    std::pop_heap(data_.begin(), data_.end(), comp_);
    T value(std::move(data_.back()));
    // The heap is non-empty (checked above), so this can never fail.
    (void)data_.try_pop_back();
    return value;
  }

  /**
   * @brief Rust `BinaryHeap::peek` equivalent: checked-tier access to the
   * greatest element without removing it. `RELOCO_ASSERT`s on an empty
   * heap; see `try_peek()` for a fallible alternative.
   */
  [[nodiscard]] const T &peek() const & noexcept RELOCO_LIFETIMEBOUND { return data_.front(); }

  [[nodiscard]] const T &peek() const && = delete;

  [[nodiscard]] result<const T &> try_peek() const & noexcept RELOCO_LIFETIMEBOUND {
    return data_.try_front();
  }

  void clear() noexcept { data_.clear(); }

  /**
   * @brief Exclusive access to the greatest element (Rust's `BinaryHeap::peek_mut`). When the guard ends, the
   * element moves down to its place, so it may be changed freely; `std::move(guard).pop()` removes it instead.
   */
  class RELOCO_POINTER peek_guard {
  public:
    peek_guard(peek_guard &&other) noexcept : heap_(other.heap_), armed_(std::exchange(other.armed_, false)) {}
    peek_guard(const peek_guard &) = delete;
    peek_guard &operator=(const peek_guard &) = delete;
    peek_guard &operator=(peek_guard &&) = delete;
    ~peek_guard() noexcept {
      if (armed_)
        heap_.sift_down_top();
    }

    // Deref and DerefMut, as Rust's PeekMut: shared access reads, exclusive access writes.
    [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(armed_, "peek_guard used after being moved from");
      return heap_.data_[0];
    }
    [[nodiscard]] T &operator*() & noexcept RELOCO_LIFETIMEBOUND {
      RELOCO_ASSERT(armed_, "peek_guard used after being moved from");
      return heap_.data_[0];
    }
    const T &operator*() const && = delete;
    [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND { return std::addressof(**this); }
    [[nodiscard]] T *operator->() & noexcept RELOCO_LIFETIMEBOUND { return std::addressof(**this); }

    /** @brief Removes the element this guard lends (Rust's `PeekMut::pop`). */
    [[nodiscard]] T pop() && noexcept {
      RELOCO_ASSERT(armed_, "peek_guard used after being moved from");
      armed_ = false;
      return heap_.take_top();
    }

  private:
    friend class binary_heap;
    explicit peek_guard(binary_heap &heap RELOCO_LIFETIMEBOUND) noexcept : heap_(heap) {}

    binary_heap &heap_;
    bool armed_ = true;
  };

  /** @brief `peek_guard` over the greatest element, or `error::container_empty`. */
  [[nodiscard]] result<peek_guard> try_peek_mut() & noexcept RELOCO_LIFETIMEBOUND {
    if (data_.empty())
      return reloco::unexpected(error::container_empty);
    return peek_guard(*this);
  }
  result<peek_guard> try_peek_mut() && = delete;

  /** @brief Rust `BinaryHeap::from(Vec<T>)`: takes the vector's elements and orders them as a heap, in O(n). */
  [[nodiscard]] static binary_heap from_vec(vector<T> &&v) noexcept { return binary_heap(std::move(v)); }

  /** @brief Rust `BinaryHeap::into_vec`: the elements, in heap order (not sorted). */
  [[nodiscard]] vector<T> into_vec() && noexcept { return std::move(data_); }

  /** @brief Rust `BinaryHeap::as_slice`: the elements, in heap order (not sorted). */
  [[nodiscard]] span<const T> as_slice() const & noexcept RELOCO_LIFETIMEBOUND {
    return span<const T>(data_.data(), data_.size());
  }
  span<const T> as_slice() const && = delete;

  /** @brief Rust `BinaryHeap::retain`: keeps the elements `pred(const T &)` accepts, then reorders them, in O(n). */
  template <typename Pred> void retain(Pred &&pred) & noexcept {
    data_.retain(std::forward<Pred>(pred));
    std::make_heap(data_.begin(), data_.end(), comp_);
  }

  /**
   * @brief Rust `BinaryHeap::append`: moves every element of @p other into this heap, leaving it empty
   * (`h.try_append(std::move(other))`). On failure neither changes.
   */
  [[nodiscard]] result<void> try_append(binary_heap &&other) & noexcept {
    if (auto moved = data_.try_append(std::move(other.data_)); !moved)
      return moved;
    std::make_heap(data_.begin(), data_.end(), comp_);
    return {};
  }

  /**
   * @brief Rust `BinaryHeap::drain` (eager): every element, in heap order, leaving this heap empty with its
   * allocator. Fails only if an empty vector for that allocator cannot be made.
   */
  [[nodiscard]] result<vector<T>> try_drain() & noexcept {
    auto fresh = vector<T>::try_allocate(data_.get_allocator(), 0);
    if (!fresh)
      return reloco::unexpected(fresh.error());
    return std::exchange(data_, std::move(*fresh));
  }

  /** @brief Releases capacity above `size()` (Rust's `BinaryHeap::shrink_to_fit`). */
  [[nodiscard]] result<void> try_shrink_to_fit() & noexcept { return data_.shrink_to_fit(); }

  /**
   * @brief Rust `BinaryHeap::into_sorted_vec` equivalent: consumes the heap
   * and returns its elements as a `vector<T>` in ascending order (by
   * `Compare`).
   */
  [[nodiscard]] vector<T> into_sorted_vec() && noexcept {
    std::sort_heap(data_.begin(), data_.end(), comp_);
    return std::move(data_);
  }

  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND { return data_.begin(); }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND { return data_.end(); }
  [[nodiscard]] const_iterator cbegin() const & noexcept RELOCO_LIFETIMEBOUND { return data_.cbegin(); }
  [[nodiscard]] const_iterator cend() const & noexcept RELOCO_LIFETIMEBOUND { return data_.cend(); }

private:
  // Moves the root down to its place after it changed (the rest is a heap).
  void sift_down_top() & noexcept {
    const size_type n = data_.size();
    size_type i = 0;
    for (;;) {
      const size_type left = 2 * i + 1;
      if (left >= n)
        return;
      size_type child = left;
      if (left + 1 < n && comp_(data_[left], data_[left + 1]))
        child = left + 1;
      if (!comp_(data_[i], data_[child]))
        return;
      data_.swap_at(i, child);
      i = child;
    }
  }

  // Removes the root, which may have changed, and restores the heap.
  [[nodiscard]] T take_top() & noexcept {
    data_.swap_at(0, data_.size() - 1);
    T value(std::move(data_[data_.size() - 1]));
    (void)data_.try_pop_back();
    sift_down_top();
    return value;
  }

  explicit binary_heap(vector<T> &&v) noexcept : data_(std::move(v)) {
    std::make_heap(data_.begin(), data_.end(), comp_);
  }

  vector<T> data_;
  Compare comp_{};
};

/**
 * @brief `binary_heap<T, Compare>` only holds a `vector<T>` plus a
 * (typically empty) `Compare`, so it propagates `vector<T>`'s own
 * relocatability.
 */
template <typename T, typename Compare>
struct RELOCO_UNSAFE("it is a vector and a comparator: it relocates when the vector does")
    is_trivially_relocatable<binary_heap<T, Compare>> : is_trivially_relocatable<vector<T>> {};

} // namespace reloco
