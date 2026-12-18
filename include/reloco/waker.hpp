// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file waker.hpp
 * @brief `waker` and `context`, matching Rust's `std::task::Waker` and
 * `std::task::Context`.
 *
 * A future that cannot finish yet returns "pending". Something has to tell
 * the scheduler when to poll it again -- a timer firing, an interrupt, or
 * another thread producing data. The `waker` is that callback: the
 * scheduler hands one to the future through a `context`, and the future
 * (or whatever it is waiting on) calls `wake()` when progress is possible.
 *
 * A waker is a plain function pointer plus a data pointer. It never
 * allocates and is trivially copyable, so it is safe to store in an
 * interrupt-handler table. The data pointed to must outlive every copy of
 * the waker; reloco does not reference-count it (Rust's `Arc`-based wakers
 * need an allocator, which a kernel often does not have).
 *
 * `wake()` is `noexcept`. It may be called from interrupt context if the
 * supplied callback is itself interrupt-safe.
 */

#include "lifetime.hpp"
#include "value_ref.hpp"

namespace reloco {

class RELOCO_POINTER waker {
public:
  using wake_fn = void (*)(void *data) noexcept;

  /** @brief A waker whose `wake()` does nothing. */
  constexpr waker() noexcept = default;

  /** @brief Wraps `fn(data)`. `fn` must not be null. */
  // The data pointer is type-erased by design, like function_ref
  constexpr waker(wake_fn fn, void *data RELOCO_LIFETIMEBOUND) noexcept : fn_(fn), data_(data) {}

  /** @brief Requests that the owner of this waker polls its future again. */
  void wake() const noexcept {
    if (fn_ != nullptr)
      fn_(data_);
  }

  /** @brief Same as `wake()`; kept for parity with Rust, where it avoids
   * consuming the waker. Copies are free here, so the two are identical. */
  void wake_by_ref() const noexcept { wake(); }

  /** @brief A copy of this waker (Rust's `Waker::clone`). */
  [[nodiscard]] constexpr waker clone() const noexcept { return *this; }

  /** @brief `true` if both wakers call the same function with the same data
   * (Rust's `Waker::will_wake`). */
  [[nodiscard]] constexpr bool will_wake(const waker &other) const noexcept {
    return fn_ == other.fn_ && data_ == other.data_;
  }

  /** @brief `true` for a waker that does nothing when woken. */
  [[nodiscard]] constexpr bool is_noop() const noexcept { return fn_ == nullptr; }

private:
  wake_fn fn_ = nullptr;
  void *data_ = nullptr;
};

/** @brief What a scheduler passes to `future::poll`: access to the waker
 * for the task being polled. */
class RELOCO_POINTER context {
public:
  explicit constexpr context(const waker &w RELOCO_LIFETIMEBOUND) noexcept : waker_(w) {}

  [[nodiscard]] constexpr const waker &get_waker() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("waker_ was taken from the constructor's waker, which is lifetimebound to this context") {
      return *waker_;
    }
  }
  [[nodiscard]] constexpr const waker &get_waker() const && = delete;

private:
  value_ref<const waker> waker_;
};

} // namespace reloco
