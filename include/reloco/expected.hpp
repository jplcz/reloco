// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "detail/pointer_like.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"
#include <functional>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename E> class unexpected {
  E m_error;

public:
  constexpr explicit unexpected(E e) noexcept : m_error(std::move(e)) {}
  constexpr E &value() & noexcept RELOCO_LIFETIMEBOUND { return m_error; }
  constexpr const E &value() const & noexcept RELOCO_LIFETIMEBOUND { return m_error; }
  constexpr E &&value() && noexcept RELOCO_LIFETIMEBOUND { return std::move(m_error); }
};

template <typename E> unexpected(E) -> unexpected<E>;

struct RELOCO_EXPORT expected_tag_t {};

namespace detail {

/**
 * @brief Whether a `T` value may be made from a `U` by `expected<T, E>(U &&)` (or `co_return`ed into a `task<T>`):
 * not when `U` is the expected itself (that is a copy or a move), nor, for a `bool` `T`, any expected at all, which
 * `explicit operator bool` would turn into its `has_value()`, as `std::expected` rules out too. Without this, some
 * compilers (gcc 11 and 12) copied a `const result<bool>` returned from a loop or an `if` initializer through the
 * converting constructor: false became true, and an error false.
 */
template <typename T, typename U, typename Self>
inline constexpr bool converts_to_value_v =
    !std::is_same_v<std::remove_cv_t<std::remove_reference_t<U>>, Self> &&
    (!std::is_same_v<std::remove_cv_t<T>, bool> ||
     !std::is_base_of_v<expected_tag_t, std::remove_cv_t<std::remove_reference_t<U>>>) &&
    std::is_constructible_v<T, U &&>;

} // namespace detail

// reloco types are trivially relocatable: copy/move are the implicit, bitwise ones.
// NOLINTNEXTLINE(reloco-rule-of-five)
template <typename T, typename E> class [[nodiscard]] expected : expected_tag_t {
  static_assert(std::is_nothrow_move_constructible_v<T>, "T must be nothrow move constructible");
  static_assert(std::is_nothrow_move_constructible_v<E>, "E must be nothrow move constructible");

  // discriminated by has_value_; storage for the active alternative only, never type-punned.
  // NOLINTNEXTLINE(reloco-banned-low-level)
  union {
    T m_value;
    E m_error;
  };
  bool m_has_value;

public:
  using value_type = T;
  using error_type = E;

  template <typename U = T, std::enable_if_t<std::is_nothrow_default_constructible_v<U>, int> = 0>
  constexpr expected() noexcept : m_has_value(true) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      new (&m_value) T();
    }
  }

  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(T &&val) noexcept : m_value(std::move(val)), m_has_value(true) {}

  template <typename U, std::enable_if_t<detail::converts_to_value_v<T, U, expected>, int> = 0>
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(U &&val) noexcept : m_has_value(true) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      new (&m_value) T(std::forward<U>(val));
    }
  }

  template <
      typename U, typename G,
      std::enable_if_t<std::is_nothrow_constructible_v<T, U &&> && std::is_nothrow_constructible_v<E, G &&>, int> = 0>
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(expected<U, G> &&other) noexcept : m_has_value(other.has_value()) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      if (m_has_value) {
        new (&m_value) T(std::move(other.value()));
      } else {
        new (&m_error) E(std::move(other.error()));
      }
    }
  }

  template <typename G, std::enable_if_t<std::is_constructible_v<E, G &&>, int> = 0>
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(reloco::unexpected<G> &&err) noexcept : m_has_value(false) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      new (&m_error) E(std::move(err.value()));
    }
  }

  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(reloco::unexpected<E> &&err) noexcept : m_error(std::move(err.value())), m_has_value(false) {}
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(const reloco::unexpected<E> &err) noexcept : m_error(err.value()), m_has_value(false) {}

  RELOCO_CONSTEXPR20 ~expected() noexcept {
    RELOCO_UNSAFE("m_has_value says which member is live: that one is destroyed, once") {
      if (m_has_value)
        m_value.~T();
      else
        m_error.~E();
    }
  }

  constexpr bool has_value() const noexcept { return m_has_value; }
  constexpr explicit operator bool() const noexcept { return m_has_value; }

  /** @brief Rust `Result::is_ok()` alias for `has_value()`. */
  constexpr bool is_ok() const noexcept { return m_has_value; }

  /** @brief Rust `Result::is_err()` alias for `!has_value()`. */
  constexpr bool is_err() const noexcept { return !m_has_value; }

  constexpr T &value() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(m_has_value, "Result does not contain a value");
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return m_value; }
  }

  constexpr T &&value() && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(m_has_value, "Result does not contain a value");
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return std::move(m_value); }
  }

  constexpr const T &value() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(m_has_value, "Result does not contain a value");
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return m_value; }
  }

  constexpr const T &&value() const && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(m_has_value, "Result does not contain a value");
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return std::move(m_value); }
  }

  constexpr E &error() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }

  constexpr const E &error() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }

  constexpr E &&error() && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }

  constexpr const E &&error() const && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }

  /** @brief Rust `Result::unwrap()` alias for `value()`. */
  constexpr T &unwrap() & noexcept RELOCO_LIFETIMEBOUND { return value(); }
  /** @brief Rust `Result::unwrap()` alias for `value()`. */
  constexpr T &&unwrap() && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).value(); }
  /** @brief Rust `Result::unwrap()` alias for `value()`. */
  constexpr const T &unwrap() const & noexcept RELOCO_LIFETIMEBOUND { return value(); }
  /** @brief Rust `Result::unwrap()` alias for `value()`. */
  constexpr const T &&unwrap() const && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).value(); }

  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr E &unwrap_err() & noexcept RELOCO_LIFETIMEBOUND { return error(); }
  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr E &&unwrap_err() && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).error(); }
  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr const E &unwrap_err() const & noexcept RELOCO_LIFETIMEBOUND { return error(); }
  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr const E &&unwrap_err() const && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).error(); }

  /**
   * @brief Rust `Result::expect(msg)` equivalent: like `value()`, but
   * @p msg is used as the `RELOCO_ASSERT` failure message instead of a
   * generic one, for a more actionable trap site.
   */
  constexpr T &expect(const char *RELOCO_STATIC_STR msg) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(m_has_value, msg);
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return m_value; }
  }
  /** @copydoc expect(const char *) & */
  constexpr T &&expect(const char *RELOCO_STATIC_STR msg) && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(m_has_value, msg);
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return std::move(m_value); }
  }
  /** @copydoc expect(const char *) & */
  constexpr const T &expect(const char *RELOCO_STATIC_STR msg) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(m_has_value, msg);
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return m_value; }
  }
  /** @copydoc expect(const char *) & */
  constexpr const T &&expect(const char *RELOCO_STATIC_STR msg) const && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(m_has_value, msg);
    RELOCO_UNSAFE("m_has_value is asserted above: m_value is live") { return std::move(m_value); }
  }

  /**
   * @brief Rust `Result::expect_err(msg)` equivalent: like `error()`, but
   * @p msg is used as the `RELOCO_ASSERT` failure message instead of a
   * generic one.
   */
  constexpr E &expect_err(const char *RELOCO_STATIC_STR msg) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }
  /** @copydoc expect_err(const char *) & */
  constexpr E &&expect_err(const char *RELOCO_STATIC_STR msg) && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }
  /** @copydoc expect_err(const char *) & */
  constexpr const E &expect_err(const char *RELOCO_STATIC_STR msg) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }
  /** @copydoc expect_err(const char *) & */
  constexpr const E &&expect_err(const char *RELOCO_STATIC_STR msg) const && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }

  template <typename F> auto transform(F &&f) const noexcept {
    using NewValue = decltype(f(value()));
    if (m_has_value)
      return expected<NewValue, E>(f(value()));
    RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") {
      return expected<NewValue, E>(reloco::unexpected(m_error));
    }
  }

  template <typename F> auto and_then(F &&f) const noexcept {
    if (m_has_value)
      return f(value());
    RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") {
      return decltype(f(value()))(reloco::unexpected(m_error));
    }
  }

  /**
   * @brief Rust `Result::map` alias: identical to `transform`, applying
   * @p f to the contained value and leaving the error untouched.
   */
  template <typename F> auto map(F &&f) const noexcept { return transform(std::forward<F>(f)); }

  /**
   * @brief Rust `Result::map_err` equivalent: applies @p f to the
   * contained error, leaving a present value untouched.
   */
  template <typename F> auto map_err(F &&f) const noexcept {
    using NewError = decltype(f(error()));
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (m_has_value)
        return expected<T, NewError>(m_value);
    }
    return expected<T, NewError>(reloco::unexpected(f(error())));
  }

  /**
   * @brief Rust `anyhow::Context::context`: adds a note (a string literal) to the error, upgrading to a
   * `chained_result`; see `error_context.hpp` (include it to use this). Consumes the result.
   */
  template <typename Self = expected>
  auto context(const char *RELOCO_STATIC_STR note) && noexcept -> decltype(with_context(std::declval<Self>(), note)) {
    return with_context(std::move(*this), note);
  }

  /**
   * @brief Rust `Result::and` equivalent (renamed, since `and` is a reserved alternative token in C++): returns
   * @p other if this holds a value, otherwise this error. Eager; use `and_then` to compute @p other lazily.
   */
  template <typename U> [[nodiscard]] expected<U, E> and_(expected<U, E> other) const noexcept {
    if (m_has_value) {
      return other;
    }
    RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") {
      return expected<U, E>(reloco::unexpected(m_error));
    }
  }

  /**
   * @brief Rust `Result::as_deref`: for an `expected` of a pointer-like type, a read-only reference to the pointee,
   * keeping the error otherwise. A null pointer in a success value is a precondition violation (`RELOCO_ASSERT`).
   * Borrows from `*this`, so it is lvalue-only.
   */
  template <typename Q = T, std::enable_if_t<detail::owns_pointee_v<Q>, int> = 0>
  [[nodiscard]] expected<std::reference_wrapper<const typename detail::pointer_like<Q>::target>, E>
  as_deref() const & noexcept RELOCO_LIFETIMEBOUND {
    using result_t = expected<std::reference_wrapper<const typename detail::pointer_like<Q>::target>, E>;
    if (!m_has_value) {
      RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") {
        return result_t(reloco::unexpected(m_error));
      }
    }
    auto *p = detail::pointer_like<Q>::raw(value());
    RELOCO_ASSERT(p != nullptr, "as_deref on a null pointer");
    RELOCO_UNSAFE("p is the non-null target, asserted above, of the owning pointer this expected holds (owns_pointee): "
                  "it lives while this expected, which the result borrows, holds it") {
      return result_t(std::cref(*p));
    }
  }
  template <typename Q = T, std::enable_if_t<detail::owns_pointee_v<Q>, int> = 0> void as_deref() const && = delete;

  /** @brief Rust `Result::as_deref_mut`: like `as_deref`, with a writable reference to the pointee. */
  template <typename Q = T,
            std::enable_if_t<detail::owns_pointee_v<Q> && !std::is_const_v<typename detail::pointer_like<Q>::target>,
                             int> = 0>
  [[nodiscard]] expected<std::reference_wrapper<typename detail::pointer_like<Q>::target>, E>
  as_deref_mut() & noexcept RELOCO_LIFETIMEBOUND {
    using result_t = expected<std::reference_wrapper<typename detail::pointer_like<Q>::target>, E>;
    if (!m_has_value) {
      RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") {
        return result_t(reloco::unexpected(m_error));
      }
    }
    auto *p = detail::pointer_like<Q>::raw(value());
    RELOCO_ASSERT(p != nullptr, "as_deref_mut on a null pointer");
    RELOCO_UNSAFE("p is the non-null target, asserted above, of the owning pointer this expected holds (owns_pointee): "
                  "it lives while this expected, which the result borrows, holds it") {
      return result_t(std::ref(*p));
    }
  }

  /**
   * @brief Rust `Result::or` equivalent (renamed like `and_`): returns this if it holds a value, otherwise
   * @p other. Eager; use `or_else` for a lazy fallback.
   */
  template <typename G> [[nodiscard]] expected<T, G> or_(expected<T, G> other) const noexcept {
    if (m_has_value) {
      RELOCO_UNSAFE("each member is read only where m_has_value says it is live") { return expected<T, G>(m_value); }
    }
    return other;
  }

  /**
   * @brief Rust `Result::or_else` equivalent: if this holds a value,
   * returns it unchanged (wrapped in @p f's `expected` return type);
   * otherwise invokes @p f with the error and returns its result.
   */
  template <typename F> auto or_else(F &&f) const noexcept {
    using Ret = decltype(f(error()));
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (m_has_value)
        return Ret(m_value);
    }
    return f(error());
  }

  /**
   * @brief Rust `Result::unwrap_or_else` equivalent: returns the value if
   * present, otherwise invokes @p f with the error and returns its result.
   */
  template <typename F> [[nodiscard]] T unwrap_or_else(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (m_has_value)
        return m_value;
    }
    return f(error());
  }

  /**
   * @brief Rust `Result::map_or` equivalent: applies @p f to the
   * contained value and returns the result, or returns @p default_value
   * unchanged if this holds an error instead.
   */
  template <typename U, typename F> U map_or(U default_value, F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (m_has_value)
        return f(m_value);
    }
    return default_value;
  }

  /**
   * @brief Rust `Result::map_or_else` equivalent: applies @p f to the
   * contained value if present, otherwise applies @p default_fn to the
   * contained error; both branches must return the same type.
   */
  template <typename D, typename F> auto map_or_else(D &&default_fn, F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (m_has_value)
        return f(m_value);
      return default_fn(m_error);
    }
  }

  /**
   * @brief Rust `Result::is_ok_and` equivalent: `true` if this holds a
   * value and @p f returns `true` for it; `false` otherwise (@p f is not
   * invoked on an error).
   */
  template <typename F> bool is_ok_and(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") { return m_has_value && f(m_value); }
  }

  /**
   * @brief Rust `Result::is_err_and` equivalent: `true` if this holds an
   * error and @p f returns `true` for it; `false` otherwise (@p f is not
   * invoked on a value).
   */
  template <typename F> bool is_err_and(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") { return !m_has_value && f(m_error); }
  }

  /**
   * @brief Rust `Result::inspect` equivalent: invokes @p f with a
   * `const T &` if this holds a value, purely for a side effect (e.g.
   * logging), without consuming or modifying `*this`. Unlike Rust's
   * `inspect` (which consumes and returns `self` for chaining), this
   * returns `void` -- `expected<T, E>` has no copy constructor (see
   * `expect`/`unwrap` above), so there is nothing cheap to hand back.
   */
  template <typename F> void inspect(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (m_has_value)
        f(m_value);
    }
  }

  /**
   * @brief Rust `Result::inspect_err` equivalent: invokes @p f with a
   * `const E &` if this holds an error, purely for a side effect, without
   * consuming or modifying `*this`. See `inspect` above for why this
   * returns `void` instead of chaining.
   */
  template <typename F> void inspect_err(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (!m_has_value)
        f(m_error);
    }
  }

  constexpr T value_or(T &&fallback) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      return m_has_value ? m_value : std::move(fallback);
    }
  }

  /** @brief Rust `Result::unwrap_or` alias for `value_or`. */
  constexpr T unwrap_or(T fallback) const noexcept { return value_or(std::move(fallback)); }

  /**
   * @brief Rust `Result::unwrap_or_default` equivalent: returns the value
   * if present, otherwise a default-constructed `T`.
   */
  template <typename U = T, std::enable_if_t<std::is_nothrow_default_constructible_v<U>, int> = 0>
  [[nodiscard]] constexpr T unwrap_or_default() const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") { return m_has_value ? m_value : T(); }
  }

  constexpr T *operator->() & noexcept RELOCO_LIFETIMEBOUND { return &value(); }
  constexpr const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND { return &value(); }

  constexpr T &operator*() & noexcept RELOCO_LIFETIMEBOUND { return value(); }
  constexpr const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND { return value(); }

  /**
   * @brief Value access with no check, for hot loops whose caller already tested `has_value()` outside the loop.
   * @pre `has_value()`; violating it is undefined behavior. Rvalues are deleted so no reference outlives the object.
   */
  RELOCO_UNSAFE("callers ensure a value is present (has_value())")
  [[nodiscard]] constexpr T &unchecked_value() & noexcept RELOCO_LIFETIMEBOUND { return m_value; }
  RELOCO_UNSAFE("callers ensure a value is present (has_value())")
  [[nodiscard]] constexpr const T &unchecked_value() const & noexcept RELOCO_LIFETIMEBOUND { return m_value; }
  T &unchecked_value() && = delete;
  const T &unchecked_value() const && = delete;

  /** @brief Error access with no check. @pre `!has_value()`. */
  RELOCO_UNSAFE("callers ensure an error is present (!has_value())")
  [[nodiscard]] constexpr E &unchecked_error() & noexcept RELOCO_LIFETIMEBOUND { return m_error; }
  RELOCO_UNSAFE("callers ensure an error is present (!has_value())")
  [[nodiscard]] constexpr const E &unchecked_error() const & noexcept RELOCO_LIFETIMEBOUND { return m_error; }
  E &unchecked_error() && = delete;
  const E &unchecked_error() const && = delete;

  RELOCO_BLOCK_RVALUE_ACCESS(T);

  constexpr bool operator==(const expected &other) const noexcept {
    if (m_has_value != other.m_has_value)
      return false;
    RELOCO_UNSAFE("both hold the same member, checked above, and m_has_value says which one is live") {
      if (m_has_value)
        return m_value == other.m_value;
      return m_error == other.m_error;
    }
  }

  constexpr bool operator!=(const expected &other) const noexcept { return !(*this == other); }
};

// reloco types are trivially relocatable: copy/move are the implicit, bitwise ones.
// NOLINTNEXTLINE(reloco-rule-of-five)
template <typename E> class [[nodiscard]] expected<void, E> {
  static_assert(std::is_nothrow_move_constructible_v<E>, "E must be nothrow move constructible");

  // discriminated by has_value_; storage for the active alternative only, never type-punned.
  // NOLINTNEXTLINE(reloco-banned-low-level)
  union {
    E m_error;
  };
  bool m_has_value;

public:
  using value_type = void;
  using error_type = E;

  constexpr expected() noexcept : m_has_value(true) {}
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(reloco::unexpected<E> &&err) noexcept : m_error(std::move(err.value())), m_has_value(false) {}

  template <typename G, std::enable_if_t<!std::is_same_v<G, E> && std::is_constructible_v<E, G &&>, int> = 0>
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  // NOLINTNEXTLINE(reloco-explicit-conversion)
  constexpr expected(reloco::unexpected<G> &&err) noexcept : m_error(E(std::move(err.value()))), m_has_value(false) {}

  RELOCO_CONSTEXPR20 ~expected() noexcept {
    RELOCO_UNSAFE("m_error is destroyed only where m_has_value says it is live") {
      if (!m_has_value)
        m_error.~E();
    }
  }

  constexpr bool has_value() const noexcept { return m_has_value; }
  constexpr explicit operator bool() const noexcept { return m_has_value; }

  /** @brief Rust `Result::is_ok()` alias for `has_value()`. */
  constexpr bool is_ok() const noexcept { return m_has_value; }

  /** @brief Rust `Result::is_err()` alias for `!has_value()`. */
  constexpr bool is_err() const noexcept { return !m_has_value; }

  void value() const noexcept { RELOCO_ASSERT(m_has_value, "Result contains an error"); }

  /** @brief Rust `Result::unwrap()` alias for `value()`. */
  void unwrap() const noexcept { value(); }

  constexpr E &error() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }

  constexpr const E &error() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }

  constexpr E &&error() && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }

  constexpr const E &&error() const && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!m_has_value, "Result does not contain an error");
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }

  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr E &unwrap_err() & noexcept RELOCO_LIFETIMEBOUND { return error(); }
  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr E &&unwrap_err() && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).error(); }
  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr const E &unwrap_err() const & noexcept RELOCO_LIFETIMEBOUND { return error(); }
  /** @brief Rust `Result::unwrap_err()` alias for `error()`. */
  constexpr const E &&unwrap_err() const && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).error(); }

  /**
   * @brief Rust `Result::expect(msg)` equivalent: like `value()`, but
   * @p msg is used as the `RELOCO_ASSERT` failure message instead of a
   * generic one.
   */
  void expect(const char *RELOCO_STATIC_STR msg) const noexcept { RELOCO_ASSERT_MSG(m_has_value, msg); }

  /**
   * @brief Rust `Result::expect_err(msg)` equivalent: like `error()`, but
   * @p msg is used as the `RELOCO_ASSERT` failure message instead of a
   * generic one.
   */
  constexpr E &expect_err(const char *RELOCO_STATIC_STR msg) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }
  /** @copydoc expect_err(const char *) & */
  constexpr E &&expect_err(const char *RELOCO_STATIC_STR msg) && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }
  /** @copydoc expect_err(const char *) & */
  constexpr const E &expect_err(const char *RELOCO_STATIC_STR msg) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return m_error; }
  }
  /** @copydoc expect_err(const char *) & */
  constexpr const E &&expect_err(const char *RELOCO_STATIC_STR msg) const && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(!m_has_value, msg);
    RELOCO_UNSAFE("!m_has_value is asserted above: m_error is live") { return std::move(m_error); }
  }

  /**
   * @brief Rust `Result::and_then` equivalent: if this holds a value,
   * invokes @p f (which takes no arguments) and returns its `expected`
   * result; otherwise propagates the current error unchanged.
   */
  template <typename F> auto and_then(F &&f) const noexcept {
    if (m_has_value)
      return f();
    RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") {
      return decltype(f())(reloco::unexpected(m_error));
    }
  }

  /**
   * @brief Rust `Result::map_err` equivalent: applies @p f to the
   * contained error, leaving success untouched.
   */
  template <typename F> auto map_err(F &&f) const noexcept {
    using NewError = decltype(f(error()));
    if (m_has_value)
      return expected<void, NewError>();
    return expected<void, NewError>(reloco::unexpected(f(error())));
  }

  /**
   * @brief Rust `anyhow::Context::context`: adds a note (a string literal) to the error, upgrading to a
   * `chained_result`; see `error_context.hpp` (include it to use this). Consumes the result.
   */
  template <typename Self = expected>
  auto context(const char *RELOCO_STATIC_STR note) && noexcept -> decltype(with_context(std::declval<Self>(), note)) {
    return with_context(std::move(*this), note);
  }

  /**
   * @brief Rust `Result::or_else` equivalent: if this holds a value,
   * returns success (wrapped in @p f's `expected` return type); otherwise
   * invokes @p f with the error and returns its result.
   */
  template <typename F> auto or_else(F &&f) const noexcept {
    using Ret = decltype(f(error()));
    if (m_has_value)
      return Ret();
    return f(error());
  }

  /**
   * @brief Rust `Result::map_or` equivalent: invokes @p f (which takes no
   * arguments) and returns its result if this holds a value, otherwise
   * returns @p default_value unchanged.
   */
  template <typename U, typename F> U map_or(U default_value, F &&f) const noexcept {
    if (m_has_value)
      return f();
    return default_value;
  }

  /**
   * @brief Rust `Result::map_or_else` equivalent: invokes @p f if this
   * holds a value, otherwise invokes @p default_fn with the error; both
   * branches must return the same type.
   */
  template <typename D, typename F> auto map_or_else(D &&default_fn, F &&f) const noexcept {
    if (m_has_value)
      return f();
    RELOCO_UNSAFE("m_has_value is false here, checked above: m_error is live") { return default_fn(m_error); }
  }

  /**
   * @brief Rust `Result::is_ok_and` equivalent: `true` if this holds a
   * value and @p f (which takes no arguments) returns `true`; `false`
   * otherwise.
   */
  template <typename F> bool is_ok_and(F &&f) const noexcept { return m_has_value && f(); }

  /**
   * @brief Rust `Result::is_err_and` equivalent: `true` if this holds an
   * error and @p f returns `true` for it; `false` otherwise.
   */
  template <typename F> bool is_err_and(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") { return !m_has_value && f(m_error); }
  }

  /**
   * @brief Rust `Result::inspect` equivalent: invokes @p f (which takes
   * no arguments) if this holds a value, purely for a side effect,
   * without consuming or modifying `*this`.
   */
  template <typename F> void inspect(F &&f) const noexcept {
    if (m_has_value)
      f();
  }

  /**
   * @brief Rust `Result::inspect_err` equivalent: invokes @p f with a
   * `const E &` if this holds an error, purely for a side effect, without
   * consuming or modifying `*this`.
   */
  template <typename F> void inspect_err(F &&f) const noexcept {
    RELOCO_UNSAFE("each member is read only where m_has_value says it is live") {
      if (!m_has_value)
        f(m_error);
    }
  }

  constexpr bool operator==(const expected &other) const noexcept {
    if (m_has_value != other.m_has_value)
      return false;
    if (m_has_value)
      return true;
    RELOCO_UNSAFE("both hold errors, checked above: m_error and other.m_error are live") {
      return m_error == other.m_error;
    }
  }

  constexpr bool operator!=(const expected &other) const noexcept { return !(*this == other); }
};

/**
 * @brief Rust `Result::flatten` equivalent: collapses `expected<expected<T, E>, E>` into `expected<T, E>`. Free
 * function for the same reason as `optional`'s `flatten`.
 */
template <typename T, typename E> [[nodiscard]] auto flatten(const expected<expected<T, E>, E> &res) noexcept {
  if (res.has_value()) {
    return res.value();
  }
  return expected<T, E>(reloco::unexpected(res.error()));
}

template <typename E> expected(reloco::unexpected<E>) -> expected<void, E>;

} // namespace reloco
