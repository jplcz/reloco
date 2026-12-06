// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file poll.hpp
 * @brief `poll<T>` and the `is_future` trait, matching Rust's
 * `std::task::Poll<T>` and `std::future::Future`.
 *
 * A *future* is a value that makes progress when asked: the scheduler
 * calls `poll(context&)`; the future either finishes (`poll<T>::ready`)
 * or says it must wait (`poll<T>::pending`) after arranging for the
 * context's `waker` to be called later. This lets a kernel or scheduler
 * drive many tasks from one loop without threads and without blocking.
 *
 * C++17 has no concepts, so "is a future" is the trait `is_future_v<F>`:
 * `F` has a member `poll(context&)` returning a `poll<T>`.
 *
 * Not included: an executor, timers and `Pin`. A coroutine frame never
 * moves, and hand-written futures should simply not be moved once polled.
 */

#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "waker.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class poll {
public:
  using value_type = T;

  /** @brief A finished result. */
  [[nodiscard]] static poll ready(T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
    poll p;
    p.value_.emplace(std::move(value));
    return p;
  }

  /** @brief "Not done yet; wait for the waker." */
  [[nodiscard]] static poll pending() noexcept { return poll(); }

  [[nodiscard]] bool is_ready() const noexcept { return value_.has_value(); }
  [[nodiscard]] bool is_pending() const noexcept { return !value_.has_value(); }

  /** @brief The result; checked: only valid when `is_ready()`. */
  RELOCO_CHECKED [[nodiscard]] T &value() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(value_.has_value(), "poll::value: the poll is pending");
    return *value_;
  }

  /** @brief Moves the result out, or an empty optional when pending. */
  [[nodiscard]] optional<T> into_ready() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    return std::move(value_);
  }

  /** @brief Transforms a ready value with `f`; a pending poll stays pending. */
  template <typename F> [[nodiscard]] auto map(F &&f) && noexcept(std::is_nothrow_invocable_v<F, T>) {
    using U = std::decay_t<std::invoke_result_t<F, T>>;
    if (value_.has_value())
      return poll<U>::ready(std::forward<F>(f)(std::move(*value_)));
    return poll<U>::pending();
  }

private:
  poll() noexcept = default;
  optional<T> value_;
};

namespace detail {

template <typename F, typename = void> struct poll_result_of {};

template <typename F>
struct poll_result_of<F, std::void_t<decltype(std::declval<F &>().poll(std::declval<context &>()))>> {
  using type = decltype(std::declval<F &>().poll(std::declval<context &>()));
};

template <typename P> struct is_poll : std::false_type {};
template <typename T> struct is_poll<poll<T>> : std::true_type {};

template <typename F, typename = void> struct is_future_impl : std::false_type {};
template <typename F>
struct is_future_impl<F, std::void_t<typename poll_result_of<F>::type>>
    : is_poll<std::decay_t<typename poll_result_of<F>::type>> {};

} // namespace detail

/** @brief `true` if `F` has `poll(context&)` returning a `poll<T>`. */
template <typename F> inline constexpr bool is_future_v = detail::is_future_impl<F>::value;

/** @brief The `T` of the `poll<T>` a future returns. */
template <typename F>
using future_output_t = typename std::decay_t<typename detail::poll_result_of<F>::type>::value_type;

} // namespace reloco
