// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file control_flow.hpp
 * @brief Rust `std::ops::ControlFlow` equivalent: a value that says "keep going" or "stop, here is the answer".
 *
 * Why it exists: a loop callback often needs to tell the loop to stop early *without* that being an error
 * (`result` would be misleading) and while carrying a value (`bool` cannot). `control_flow<B, C>` holds either
 * a *break* value of type `B` ("stop, the answer is this") or a *continue* value of type `C` ("keep going",
 * `C` defaults to an empty type because most loops carry nothing along).
 *
 * `iterator::try_for_each` (see `iterator.hpp`) consumes callbacks that return it.
 */

#include "optional.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

/** @brief The default continue value of `control_flow`: carries no information (Rust's `()`). */
struct control_flow_none {};

/**
 * @brief Either a break value (`B`) or a continue value (`C`); never both, never neither.
 */
template <typename B, typename C = control_flow_none> class control_flow {
public:
  using break_type = B;
  using continue_type = C;

  /** @brief Rust `ControlFlow::Break(b)`: stop and report @p b. */
  [[nodiscard]] static constexpr control_flow break_with(B b) noexcept {
    control_flow out;
    out.break_.emplace(std::move(b));
    return out;
  }

  /** @brief Rust `ControlFlow::Continue(c)`: keep going carrying @p c. */
  [[nodiscard]] static constexpr control_flow continue_with(C c = C{}) noexcept {
    control_flow out;
    out.continue_.emplace(std::move(c));
    return out;
  }

  [[nodiscard]] constexpr bool is_break() const noexcept { return break_.has_value(); }
  [[nodiscard]] constexpr bool is_continue() const noexcept { return continue_.has_value(); }

  /** @brief Rust `ControlFlow::break_value()`: the break value, or an empty optional when continuing. Copies. */
  [[nodiscard]] constexpr optional<B> break_value() const & noexcept { return break_; }
  /** @brief Moving form of `break_value()`; use for move-only break types. */
  [[nodiscard]] constexpr optional<B> break_value() && noexcept { return std::move(break_); }

  /** @brief Rust `ControlFlow::continue_value()`: the continue value, or an empty optional when breaking. */
  [[nodiscard]] constexpr optional<C> continue_value() const & noexcept { return continue_; }
  [[nodiscard]] constexpr optional<C> continue_value() && noexcept { return std::move(continue_); }

  /** @brief Rust `ControlFlow::map_break`: transforms the break value with @p f, leaving a continue untouched. */
  template <typename F> [[nodiscard]] constexpr auto map_break(F f) && noexcept {
    using NB = std::decay_t<decltype(f(std::declval<B>()))>;
    if (break_) {
      return control_flow<NB, C>::break_with(f(std::move(*break_)));
    }
    return control_flow<NB, C>::continue_with(std::move(*continue_));
  }

  /** @brief Rust `ControlFlow::map_continue`: transforms the continue value with @p f. */
  template <typename F> [[nodiscard]] constexpr auto map_continue(F f) && noexcept {
    using NC = std::decay_t<decltype(f(std::declval<C>()))>;
    if (continue_) {
      return control_flow<B, NC>::continue_with(f(std::move(*continue_)));
    }
    return control_flow<B, NC>::break_with(std::move(*break_));
  }

private:
  constexpr control_flow() noexcept = default;

  optional<B> break_;
  optional<C> continue_;
};

namespace detail {
template <typename T> struct is_control_flow : std::false_type {};
template <typename B, typename C> struct is_control_flow<control_flow<B, C>> : std::true_type {};
} // namespace detail

} // namespace reloco
