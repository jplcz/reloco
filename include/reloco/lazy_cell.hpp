// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lazy_cell.hpp
 * @brief `lazy_cell<T, F>`, matching Rust's `std::cell::LazyCell<T, F>`: a
 * value computed on first access from a closure captured at construction.
 *
 * The single-threaded sibling of `lazy_lock<T, F>`, built on `once_cell<T>`.
 * Never `Sync`. Dereferencing from inside its own initializer is a checked
 * assertion failure.
 */

#include "detail/compat.hpp"
#include "lifetime.hpp"
#include "once_cell.hpp"
#include "send_sync.hpp"

#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T, typename F> class RELOCO_OWNER lazy_cell : private detail::requires_explicit_send_sync {
  static_assert(std::is_invocable_r_v<T, F &>, "lazy_cell<T, F>: F must be invocable as T()");

public:
  constexpr explicit lazy_cell(F f) noexcept(std::is_nothrow_move_constructible_v<F>) : f_(std::move(f)) {}

  lazy_cell(const lazy_cell &) = delete;
  lazy_cell &operator=(const lazy_cell &) = delete;
  lazy_cell(lazy_cell &&) = delete;
  lazy_cell &operator=(lazy_cell &&) = delete;

  [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND { return get(); }

  [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND { return std::addressof(get()); }

  /** @brief The value, initializing it on first use. Rust's `LazyCell::force(&this)`. */
  [[nodiscard]] const T &get() const & noexcept RELOCO_LIFETIMEBOUND {
    return cell_.get_or_init([this]() noexcept(std::is_nothrow_invocable_v<F &>) -> T {
      RELOCO_UNSAFE("the initializer runs at most once, inside get_or_init, as f_'s mark requires") { return f_(); }
    });
  }

  [[nodiscard]] const T &get() const && = delete;

  /** @brief The value if it was already initialized, else `error::not_initialized`; never runs the initializer. */
  [[nodiscard]] result<const T &> try_get_if_initialized() const & noexcept
      RELOCO_LIFETIMEBOUND {
    return cell_.try_get();
  }

  [[nodiscard]] result<const T &> try_get_if_initialized() const && = delete;

  /**
   * @brief The value, mutable, initializing it on first use (Rust's `LazyCell::force_mut`): taking the cell exclusively
   * excludes every other user.
   */
  [[nodiscard]] T &get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    static_cast<void>(get());
    return cell_.try_get_mut().value();
  }

  /**
   * @brief The value, mutable, if it was already initialized, else `error::not_initialized`; never runs the
   * initializer (Rust's `LazyCell::get_mut`).
   */
  [[nodiscard]] result<T &> try_get_mut_if_initialized() & noexcept RELOCO_LIFETIMEBOUND {
    return cell_.try_get_mut();
  }

private:
  RELOCO_UNSAFE(
      "lazy_cell is not Sync; f_ runs once, inside cell_'s get_or_init, before any reference to the value exists")
  mutable F f_;
  once_cell<T> cell_;
};

template <typename F> lazy_cell(F) -> lazy_cell<std::invoke_result_t<F &>, F>;

template <typename T, typename F>
struct RELOCO_UNSAFE("it owns its T and its F; moved to another thread, only that thread reaches them")
    is_send<lazy_cell<T, F>> : std::bool_constant<is_send_v<T> && is_send_v<F>> {};

template <typename T, typename F> struct is_sync<lazy_cell<T, F>> : std::false_type {};

} // namespace reloco
