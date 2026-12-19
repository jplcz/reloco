// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file optional.hpp
 * @brief Zero-allocation, conditionally-present value wrapper mirroring
 * the strict safety and tri-tier access patterns of reloco containers.
 *
 * `reloco::optional<T>` replaces `std::optional<T>` by eliminating
 * undefined behavior on empty access. Instead, it follows the `reloco` way:
 *
 * 1. **Checked (Default):** `value()`, `operator*`, and `operator->` use
 *    `RELOCO_ASSERT` to trap safely if empty.
 * 2. **Fallible:** `try_value()` returns `result<T &>`, and
 *    `ok_or(error)` bridges the optional directly into a `result<T>` pipeline.
 * 3. **Unsafe:** `unsafe_value()` and `unsafe_ptr()` are explicitly marked
 *    `RELOCO_UNSAFE` and only checked via `RELOCO_DEBUG_ASSERT`.
 *
 * **Move semantics follow Rust, not `std::optional<T>`:** moving out of a
 * `reloco::optional<T>` (move-construction or move-assignment) empties the
 * source (`has_value()` becomes `false`), as a Rust move or `Option::take()`
 * does, rather than leaving it engaged with an unspecified moved-from `T`
 * inside; a later access traps on `RELOCO_ASSERT` like any empty optional.
 * The exception is a trivially copyable `T` (`int`, a pointer): as Rust's
 * `Option<T: Copy>` is `Copy`, the optional is trivially copyable, usable in
 * constant expressions, and a move is a copy that leaves the source as it was.
 * For an optional reference, use `optional_ref<T>` (`Option<&T>`), not
 * `optional<T &>`. See docs/hardened-containers.md.
 *
 * It manages memory inline without dynamic allocation and natively integrates
 * with `is_trivially_relocatable<T>` to ensure zero-overhead swaps and moves
 * where the underlying type permits.
 *
 * When AddressSanitizer/Valgrind support is active (see
 * reloco/detail/sanitizer.hpp), the inline `T` storage is poisoned
 * whenever the optional is empty (from construction, and again after
 * every `reset()`/`destroy()`) and unpoisoned right before it is
 * (re)constructed, so reading/writing through `unsafe_ptr()`/
 * `unsafe_value()` while empty is caught even in a release build with
 * `RELOCO_DEBUG_ASSERT` compiled out.
 */

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "detail/pointer_like.hpp"
#include "detail/sanitizer.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"

#include "detail/nullopt.hpp"
#include "detail/optional_fwd.hpp"
#include "optional_ref.hpp"

#include <functional>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/**
 * @brief Whether `optional<T>` is itself trivially copyable: `T` is trivially copyable, copy-assignable and
 * destructible. Then the optional is `Copy`, as Rust's `Option<T: Copy>` is: a move is the same trivial copy, and the
 * source keeps its value.
 */
template <typename T>
inline constexpr bool optional_is_trivial_v = std::is_trivially_copyable_v<T> && std::is_trivially_destructible_v<T> &&
                                              std::is_trivially_copy_assignable_v<T>;

/**
 * @brief Storage and special-member logic of `optional<T>`. Kept in a base so
 * `optional` can default its copy/move operations and have them deleted
 * (via the gates below) when `T` is not copyable/movable.
 */
template <typename T, bool Trivial = optional_is_trivial_v<T>> class optional_storage {
public:
  RELOCO_SANITIZER_CONSTEXPR optional_storage() noexcept : has_value_(false) {
    RELOCO_UNSAFE("value_ holds no live T (has_value_ is false): only its address is taken, to mark the storage "
                  "unreadable under ASan") {
      detail::poison_memory_region(std::addressof(value_), sizeof(T));
    }
  }
  // Nullopt converts to an empty optional implicitly, as in std.
  RELOCO_SANITIZER_CONSTEXPR optional_storage(nullopt_t) noexcept : has_value_(false) {
    RELOCO_UNSAFE("value_ holds no live T (has_value_ is false): only its address is taken, to mark the storage "
                  "unreadable under ASan") {
      detail::poison_memory_region(std::addressof(value_), sizeof(T));
    }
  }

  optional_storage(const optional_storage &other) noexcept(std::is_nothrow_copy_constructible_v<T>)
      : has_value_(false) {
    if (other.has_value_) {
      RELOCO_UNSAFE("other.has_value_ is checked above: other.value_ is live, and this storage is still empty") {
        construct(other.value_);
      }
    }
  }

  /**
   * @brief Rust `Option<T>` move semantics, not `std::optional<T>`'s:
   * moving out of @p other always empties it (`other.has_value()` becomes
   * `false`), exactly like a plain Rust move does at compile time or
   * `Option::take()` does at runtime -- never leaves behind an engaged
   * optional wrapping an unspecified moved-from `T`, which is easy to
   * mistake for "moving doesn't touch the source". A trivially copyable `T`
   * uses the specialization below instead: as Rust's `Option<T: Copy>`, a
   * move copies.
   */
  optional_storage(optional_storage &&other) noexcept(std::is_nothrow_move_constructible_v<T>) : has_value_(false) {
    if (other.has_value_) {
      RELOCO_UNSAFE("other.has_value_ is checked above: other.value_ is live, and this storage is still empty") {
        construct(std::move(other.value_));
      }
      other.destroy();
    }
  }

  template <typename... Args>
  constexpr explicit optional_storage(std::in_place_t,
                                      Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>)

      : has_value_(false) {
    construct(std::forward<Args>(args)...);
  }

  RELOCO_CONSTEXPR20 ~optional_storage() { destroy(); }

  optional_storage &operator=(const optional_storage &other) noexcept(std::is_nothrow_copy_assignable_v<T> &&
                                                                      std::is_nothrow_copy_constructible_v<T>) {
    if (this != &other) {
      if (other.has_value_) {
        RELOCO_UNSAFE("other.has_value_ is checked above: other.value_ is live; has_value_ says whether value_ is live "
                      "to assign or empty to construct") {
          if (has_value_)
            value_ = other.value_;
          else
            construct(other.value_);
        }
      } else {
        destroy();
      }
    }
    return *this;
  }

  /** @copydoc optional_storage(optional_storage &&) -- same Rust-`Option`-style semantics:
   * @p other always ends up empty, whether or not it held a value. */
  optional_storage &operator=(optional_storage &&other) noexcept(std::is_nothrow_move_assignable_v<T> &&
                                                                 std::is_nothrow_move_constructible_v<T>) {
    if (this != &other) {
      if (other.has_value_) {
        RELOCO_UNSAFE("other.has_value_ is checked above: other.value_ is live; has_value_ says whether value_ is live "
                      "to assign or empty to construct") {
          if (has_value_)
            value_ = std::move(other.value_);
          else
            construct(std::move(other.value_));
        }
        other.destroy();
      } else {
        destroy();
      }
    }
    return *this;
  }

protected:
  RELOCO_CONSTEXPR20 void destroy() noexcept {
    if (has_value_) {
      if constexpr (!std::is_trivially_destructible_v<T>) {
        RELOCO_UNSAFE("has_value_ is checked above: value_ is live, destroyed once here before has_value_ is cleared") {
          value_.~T();
        }
      }
      has_value_ = false;
      RELOCO_UNSAFE("has_value_ is now false: the storage holds no live T; only its address is taken, to poison it") {
        detail::poison_memory_region(std::addressof(value_), sizeof(T));
      }
    }
  }

  template <typename... Args> void construct(Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      detail::unpoison_memory_region(std::addressof(value_), sizeof(T));
      new (std::addressof(value_)) T(std::forward<Args>(args)...);
      has_value_ = true;
    }
  }

  // discriminated by the engaged flag; storage for the active alternative only, never type-punned.
  union {
    char dummy_;
    T value_;
  };
  bool has_value_;
};

/**
 * @brief Storage of `optional<T>` for a trivially copyable `T`: copying, moving and destroying are trivial, so the
 * optional is trivially copyable and usable in constant expressions. As Rust's `Option<T: Copy>`, a move is a copy:
 * the source keeps its value. An empty one is not poisoned for ASan: a trivial copy reads every byte.
 */
template <typename T> class optional_storage<T, true> {
public:
  constexpr optional_storage() noexcept : dummy_(), has_value_(false) {}
  // Nullopt converts to an empty optional implicitly, as in std.
  constexpr optional_storage(nullopt_t) noexcept : dummy_(), has_value_(false) {}

  template <typename... Args>
  constexpr explicit optional_storage(std::in_place_t,
                                      Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>)
      : value_(std::forward<Args>(args)...), has_value_(true) {}

protected:
  constexpr void destroy() noexcept { has_value_ = false; }

  template <typename... Args> void construct(Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      new (std::addressof(value_)) T(std::forward<Args>(args)...);
      has_value_ = true;
    }
  }

  // discriminated by the engaged flag; storage for the active alternative only, never type-punned.
  union {
    char dummy_;
    T value_;
  };
  bool has_value_;
};

// Empty bases that conditionally delete a special member of the deriving class.
template <bool Enabled> struct optional_copy_ctor_gate {};
template <> struct optional_copy_ctor_gate<false> {
  optional_copy_ctor_gate() = default;
  ~optional_copy_ctor_gate() = default;
  optional_copy_ctor_gate(const optional_copy_ctor_gate &) = delete;
  optional_copy_ctor_gate(optional_copy_ctor_gate &&) = default;
  optional_copy_ctor_gate &operator=(const optional_copy_ctor_gate &) = default;
  optional_copy_ctor_gate &operator=(optional_copy_ctor_gate &&) = default;
};
template <bool Enabled> struct optional_move_ctor_gate {};
template <> struct optional_move_ctor_gate<false> {
  optional_move_ctor_gate() = default;
  ~optional_move_ctor_gate() = default;
  optional_move_ctor_gate(const optional_move_ctor_gate &) = default;
  optional_move_ctor_gate(optional_move_ctor_gate &&) = delete;
  optional_move_ctor_gate &operator=(const optional_move_ctor_gate &) = default;
  optional_move_ctor_gate &operator=(optional_move_ctor_gate &&) = default;
};
template <bool Enabled> struct optional_copy_assign_gate {};
template <> struct optional_copy_assign_gate<false> {
  optional_copy_assign_gate() = default;
  ~optional_copy_assign_gate() = default;
  optional_copy_assign_gate(const optional_copy_assign_gate &) = default;
  optional_copy_assign_gate(optional_copy_assign_gate &&) = default;
  optional_copy_assign_gate &operator=(const optional_copy_assign_gate &) = delete;
  optional_copy_assign_gate &operator=(optional_copy_assign_gate &&) = default;
};
template <bool Enabled> struct optional_move_assign_gate {};
template <> struct optional_move_assign_gate<false> {
  optional_move_assign_gate() = default;
  ~optional_move_assign_gate() = default;
  optional_move_assign_gate(const optional_move_assign_gate &) = default;
  optional_move_assign_gate(optional_move_assign_gate &&) = default;
  optional_move_assign_gate &operator=(const optional_move_assign_gate &) = default;
  optional_move_assign_gate &operator=(optional_move_assign_gate &&) = delete;
};

} // namespace detail

template <typename T>
class RELOCO_OWNER optional<T, detail::optional_owning_t<T>>
    : private detail::optional_storage<T>,
      private detail::optional_copy_ctor_gate<std::is_copy_constructible_v<T>>,
      private detail::optional_move_ctor_gate<std::is_move_constructible_v<T>>,
      private detail::optional_copy_assign_gate<std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>>,
      private detail::optional_move_assign_gate<std::is_move_constructible_v<T> && std::is_move_assignable_v<T>> {
  using storage = detail::optional_storage<T>;

public:
  using value_type = T;

  // constexpr whenever the storage's constructor is: always for a trivially copyable T (Rust's Option<T: Copy>), not
  // when a sanitizer poisons the empty storage of another T.
  constexpr optional() noexcept : storage() {}
  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  constexpr optional(nullopt_t) noexcept : storage() {}

  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  constexpr optional(const T &value) noexcept(std::is_nothrow_copy_constructible_v<T>)
      : storage(std::in_place, value) {}

  // mirrors std::expected/std::optional: implicit construction from a value or error is the API.
  constexpr optional(T &&value) noexcept(std::is_nothrow_move_constructible_v<T>)
      : storage(std::in_place, std::move(value)) {}

  /** @brief Copies the engaged value, if any; deleted when `T` is not copy constructible. */
  optional(const optional &) = default;

  /**
   * @brief Rust `Option<T>` move semantics, not `std::optional<T>`'s:
   * moving out of the source empties it (`has_value()` becomes
   * `false`), exactly like a plain Rust move does at compile time or
   * `Option::take()` does at runtime. For a trivially copyable `T` the
   * optional is trivially copyable and a move copies, as Rust's
   * `Option<T: Copy>` is `Copy`. Deleted when `T` is not move
   * constructible.
   */
  optional(optional &&) = default;

  template <typename... Args>
  constexpr explicit optional(std::in_place_t, Args &&...args) noexcept(std::is_nothrow_constructible_v<T, Args...>)
      : storage(std::in_place, std::forward<Args>(args)...) {}

  ~optional() = default;

  optional &operator=(nullopt_t) & noexcept {
    reset();
    return *this;
  }

  optional &operator=(const optional &) = default;

  /** @brief Same Rust-`Option`-style semantics as the move constructor: the source always ends up empty. */
  optional &operator=(optional &&) = default;

  template <typename U = T>
  std::enable_if_t<std::is_constructible_v<T, U &&> && std::is_assignable_v<T &, U &&>, optional &>
  operator=(U &&value) noexcept(std::is_nothrow_assignable_v<T &, U &&> && std::is_nothrow_constructible_v<T, U &&>) {
    if (has_value_) {
      value_ = std::forward<U>(value);
    } else {
      construct(std::forward<U>(value));
    }
    return *this;
  }

  [[nodiscard]] constexpr bool has_value() const noexcept { return has_value_; }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return has_value_; }

  /** @brief Rust `Option::is_some()` alias for `has_value()`. */
  [[nodiscard]] constexpr bool is_some() const noexcept { return has_value_; }

  /** @brief Rust `Option::is_none()` alias for `!has_value()`. */
  [[nodiscard]] constexpr bool is_none() const noexcept { return !has_value_; }

  /**
   * @brief Rust `Option::is_some_and` equivalent: `true` if a value is
   * present and @p f returns `true` for it; `false` otherwise (@p f is
   * not invoked when empty).
   */
  template <typename F> [[nodiscard]] bool is_some_and(F &&f) const noexcept {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") { return has_value_ && f(value_); }
  }

  /**
   * @brief Rust `Option::is_none_or` equivalent: `true` if empty, otherwise whether @p f returns `true` for the
   * value. The mirror of `is_some_and`: use it for "absent, or acceptable" checks.
   */
  template <typename F> [[nodiscard]] bool is_none_or(F &&f) const noexcept { return !has_value_ || f(value_); }

  /**
   * @brief Rust `Option::inspect` equivalent: invokes @p f with the value (if present) without changing `*this`;
   * for logging or debugging inside a pipeline. Returns nothing, like `expected::inspect`.
   */
  template <typename F> void inspect(F &&f) const noexcept {
    if (has_value_) {
      f(value_);
    }
  }

  [[nodiscard]] constexpr T &value() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(has_value_, "optional has no value");
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return value_; }
  }

  [[nodiscard]] constexpr const T &value() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(has_value_, "optional has no value");
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return value_; }
  }

  [[nodiscard]] constexpr T &&value() && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(has_value_, "optional has no value");
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return std::move(value_); }
  }

  /** @brief Rust `Option::unwrap()` alias for `value()`. */
  [[nodiscard]] constexpr T &unwrap() & noexcept RELOCO_LIFETIMEBOUND { return value(); }
  /** @brief Rust `Option::unwrap()` alias for `value()`. */
  [[nodiscard]] constexpr const T &unwrap() const & noexcept RELOCO_LIFETIMEBOUND { return value(); }
  /** @brief Rust `Option::unwrap()` alias for `value()`. */
  [[nodiscard]] constexpr T &&unwrap() && noexcept RELOCO_LIFETIMEBOUND { return std::move(*this).value(); }

  /**
   * @brief Rust `Option::expect(msg)` equivalent: like `value()`, but
   * @p msg is used as the `RELOCO_ASSERT_MSG` failure message instead of a
   * generic one, for a more actionable trap site.
   */
  [[nodiscard]] constexpr T &expect(const char *RELOCO_STATIC_STR msg) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(has_value_, msg);
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return value_; }
  }
  /** @copydoc expect(const char *) & */
  [[nodiscard]] constexpr const T &expect(const char *RELOCO_STATIC_STR msg) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(has_value_, msg);
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return value_; }
  }
  /** @copydoc expect(const char *) & */
  [[nodiscard]] constexpr T &&expect(const char *RELOCO_STATIC_STR msg) && noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT_MSG(has_value_, msg);
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return std::move(value_); }
  }

  [[nodiscard]] constexpr T &operator*() & noexcept RELOCO_LIFETIMEBOUND { return value(); }
  [[nodiscard]] constexpr const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND { return value(); }

  [[nodiscard]] constexpr T *operator->() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(has_value_, "optional has no value");
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return std::addressof(value_); }
  }

  [[nodiscard]] constexpr const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(has_value_, "optional has no value");
    RELOCO_UNSAFE("has_value_ is asserted above: value_ is live") { return std::addressof(value_); }
  }

  [[nodiscard]] result<T &> try_value() & noexcept RELOCO_LIFETIMEBOUND {
    if (!has_value_)
      return reloco::unexpected(error::not_found);
    RELOCO_UNSAFE("has_value_ is checked above: value_ is live") { return value_; }
  }

  [[nodiscard]] result<const T &> try_value() const & noexcept RELOCO_LIFETIMEBOUND {
    if (!has_value_)
      return reloco::unexpected(error::not_found);
    RELOCO_UNSAFE("has_value_ is checked above: value_ is live") { return value_; }
  }

  /**
   * @brief Bridges the optional directly into a `reloco::result` pipeline.
   * Allows specifying the exact error to return if the optional is empty.
   */
  [[nodiscard]] result<T> ok_or(error e) const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      if (has_value_)
        return value_;
    }
    return reloco::unexpected(e);
  }

  [[nodiscard]] result<T> ok_or(error e) && noexcept(std::is_nothrow_move_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      if (has_value_)
        return std::move(value_);
    }
    return reloco::unexpected(e);
  }

  template <typename U>
  [[nodiscard]] T value_or(U &&default_value) const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      return has_value_ ? value_ : static_cast<T>(std::forward<U>(default_value));
    }
  }

  template <typename U>
  [[nodiscard]] T value_or(U &&default_value) && noexcept(std::is_nothrow_move_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      return has_value_ ? std::move(value_) : static_cast<T>(std::forward<U>(default_value));
    }
  }

  /** @brief Rust `Option::unwrap_or` alias for `value_or`. */
  template <typename U>
  [[nodiscard]] T unwrap_or(U &&default_value) const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    return value_or(std::forward<U>(default_value));
  }
  /** @copydoc unwrap_or(U &&) const & */
  template <typename U>
  [[nodiscard]] T unwrap_or(U &&default_value) && noexcept(std::is_nothrow_move_constructible_v<T>) {
    return std::move(*this).value_or(std::forward<U>(default_value));
  }

  /**
   * @brief Rust `Option::unwrap_or_default` equivalent: returns the
   * contained value, or a default-constructed `T` if empty.
   */
  template <typename U = T, std::enable_if_t<std::is_nothrow_default_constructible_v<U>, int> = 0>
  [[nodiscard]] T unwrap_or_default() const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") { return has_value_ ? value_ : T(); }
  }
  /** @copydoc unwrap_or_default() const & */
  template <typename U = T, std::enable_if_t<std::is_nothrow_default_constructible_v<U>, int> = 0>
  [[nodiscard]] T unwrap_or_default() && noexcept(std::is_nothrow_move_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      return has_value_ ? std::move(value_) : T();
    }
  }

  /**
   * @brief Rust `Option::unwrap_or_else` equivalent: returns the
   * contained value, or invokes @p f (no arguments) and returns its
   * result if empty.
   */
  template <typename F>
  [[nodiscard]] T unwrap_or_else(F &&f) const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") { return has_value_ ? value_ : f(); }
  }
  /** @copydoc unwrap_or_else(F &&) const & */
  template <typename F> [[nodiscard]] T unwrap_or_else(F &&f) && noexcept(std::is_nothrow_move_constructible_v<T>) {
    return has_value_ ? std::move(value_) : f();
  }

  /**
   * @brief Rust `Option::map` equivalent: if a value is present, applies
   * @p f to it and returns the result wrapped in a new `optional`;
   * otherwise returns an empty `optional` of the mapped type.
   */
  template <typename F> [[nodiscard]] auto map(F &&f) const & noexcept {
    using U = decltype(f(std::declval<const T &>()));
    if (has_value_)
      return optional<U>(f(value_));
    return optional<U>(nullopt);
  }

  template <typename F> [[nodiscard]] auto map(F &&f) && noexcept {
    using U = decltype(f(std::declval<T &&>()));
    if (has_value_)
      return optional<U>(f(std::move(value_)));
    return optional<U>(nullopt);
  }

  /**
   * @brief Rust `Option::and_then` equivalent: if a value is present,
   * invokes @p f with it and returns its `optional` result directly
   * (allowing flattening); otherwise returns an empty `optional`.
   */
  template <typename F> [[nodiscard]] auto and_then(F &&f) const & noexcept {
    using Ret = decltype(f(std::declval<const T &>()));
    if (has_value_)
      return f(value_);
    return Ret(nullopt);
  }

  template <typename F> [[nodiscard]] auto and_then(F &&f) && noexcept {
    using Ret = decltype(f(std::declval<T &&>()));
    if (has_value_)
      return f(std::move(value_));
    return Ret(nullopt);
  }

  /**
   * @brief Rust `Option::or_else` equivalent: returns `*this` if a value
   * is present, otherwise invokes @p f (which takes no arguments) and
   * returns its `optional<T>` result.
   */
  template <typename F> [[nodiscard]] optional or_else(F &&f) const & noexcept {
    if (has_value_)
      return *this;
    return f();
  }

  template <typename F> [[nodiscard]] optional or_else(F &&f) && noexcept {
    if (has_value_)
      return std::move(*this);
    return f();
  }

  /**
   * @brief Rust `Option::filter` equivalent: keeps the current value only
   * if it is present and @p pred(value) is `true`; otherwise returns an
   * empty `optional<T>`.
   */
  template <typename Pred> [[nodiscard]] optional filter(Pred &&pred) const & noexcept {
    if (has_value_ && pred(std::as_const(value_)))
      return *this;
    return nullopt;
  }

  /**
   * @brief Rust `Option::map_or` equivalent: if a value is present,
   * applies @p f to it and returns the result; otherwise returns
   * @p default_value.
   */
  template <typename U, typename F> [[nodiscard]] U map_or(U default_value, F &&f) const & noexcept {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      if (has_value_)
        return f(value_);
    }
    return default_value;
  }
  /** @copydoc map_or(U, F &&) const & */
  template <typename U, typename F> [[nodiscard]] U map_or(U default_value, F &&f) && noexcept {
    if (has_value_)
      return f(std::move(value_));
    return default_value;
  }

  /**
   * @brief Rust `Option::map_or_else` equivalent: if a value is present,
   * applies @p f to it and returns the result; otherwise invokes
   * @p default_fn (no arguments) and returns its result.
   */
  template <typename D, typename F> [[nodiscard]] auto map_or_else(D &&default_fn, F &&f) const & noexcept {
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      if (has_value_)
        return f(value_);
    }
    return default_fn();
  }
  /** @copydoc map_or_else(D &&, F &&) const & */
  template <typename D, typename F> [[nodiscard]] auto map_or_else(D &&default_fn, F &&f) && noexcept {
    if (has_value_)
      return f(std::move(value_));
    return default_fn();
  }

  /**
   * @brief Rust `Option::zip` equivalent: if both `*this` and @p other
   * hold a value, returns an `optional<std::pair<T, U>>` containing both;
   * otherwise returns an empty `optional`.
   */
  template <typename U>
  [[nodiscard]] auto zip(const optional<U> &other) const & noexcept(std::is_nothrow_copy_constructible_v<T> &&
                                                                    std::is_nothrow_copy_constructible_v<U>) {
    using Zipped = optional<std::pair<T, U>>;
    RELOCO_UNSAFE("value_ is read only where has_value_ says it is live") {
      if (has_value_ && other.has_value())
        return Zipped(std::in_place, value_, other.value());
    }
    return Zipped(nullopt);
  }

  /**
   * @brief Rust `Option::xor` equivalent (renamed since `xor` is a
   * reserved alternative operator token in C++): returns the operand that
   * holds a value if exactly one of `*this`/@p other does; otherwise
   * returns an empty `optional<T>`.
   */
  [[nodiscard]] auto logical_xor(const optional &other) const noexcept(std::is_nothrow_copy_constructible_v<T>) {
    if (has_value_ && !other.has_value_)
      return optional(*this);
    if (!has_value_ && other.has_value_)
      return optional(other);
    return optional(nullopt);
  }

  /**
   * @brief Rust `Option::take` equivalent: moves the value out into a
   * freshly-returned `optional<T>`, leaving `*this` empty. Always
   * callable, regardless of typestate (an empty `optional` simply
   * returns another empty one), matching `reset()`.
   */
  [[nodiscard]] optional take() & noexcept(std::is_nothrow_move_constructible_v<T>) {
    if (!has_value_)
      return optional(nullopt);
    RELOCO_UNSAFE("has_value_ is checked above: value_ is live, moved out and then destroyed once") {
      optional result(std::move(value_));
      destroy();
      return result;
    }
  }

  /**
   * @brief Rust `Option::take_if` equivalent: if a value is present and @p pred (given a mutable reference) returns
   * `true`, moves the value out like `take()`; otherwise leaves `*this` untouched and returns an empty `optional`.
   */
  template <typename Pred>
  [[nodiscard]] optional take_if(Pred &&pred) & noexcept(std::is_nothrow_move_constructible_v<T>) {
    if (has_value_ && pred(value_)) {
      return take();
    }
    return optional(nullopt);
  }

  /**
   * @brief Rust `Option::and` equivalent (renamed, since `and` is a reserved alternative token in C++): returns
   * @p other if `*this` holds a value, otherwise an empty `optional<U>`. @p other is evaluated eagerly; use
   * `and_then` to compute it lazily.
   */
  template <typename U> [[nodiscard]] optional<U> and_(optional<U> other) const noexcept {
    if (has_value_) {
      return other;
    }
    return optional<U>(nullopt);
  }

  /**
   * @brief Rust `Option::as_deref`: for an `optional` of an owning pointer (`unique_ptr`, `rc`, `shared_ptr`,
   * ...; see `detail::owns_pointee`), a read-only reference to the pointee. Empty when the optional is empty or the
   * pointer is null. Borrows from `*this`, so it is lvalue-only.
   */
  template <typename Q = T, std::enable_if_t<detail::owns_pointee_v<Q>, int> = 0>
  [[nodiscard]] optional_ref<const typename detail::pointer_like<Q>::target>
  as_deref() const & noexcept RELOCO_LIFETIMEBOUND {
    using result_t = optional_ref<const typename detail::pointer_like<Q>::target>;
    if (has_value_) {
      if (auto *p = detail::pointer_like<Q>::raw(**this)) {
        RELOCO_UNSAFE("p is the non-null target of the owning pointer this optional holds (owns_pointee): it lives "
                      "while this optional, which the result borrows, holds it") {
          return result_t(*p);
        }
      }
    }
    return result_t(nullopt);
  }
  template <typename Q = T, std::enable_if_t<detail::owns_pointee_v<Q>, int> = 0> void as_deref() const && = delete;

  /** @brief Rust `Option::as_ref`: a reference to the held value, or nothing. Borrows from `*this`. */
  [[nodiscard]] optional_ref<const T> as_ref() const & noexcept RELOCO_LIFETIMEBOUND {
    if (!has_value_) {
      return nullopt;
    }
    return **this;
  }
  void as_ref() const && = delete;

  /** @brief Rust `Option::as_mut`: a writable reference to the held value, or nothing. Borrows from `*this`. */
  [[nodiscard]] optional_ref<T> as_mut() & noexcept RELOCO_LIFETIMEBOUND {
    if (!has_value_) {
      return nullopt;
    }
    return **this;
  }

  /** @brief Rust `Option::as_deref_mut`: like `as_deref`, with a writable reference to the pointee. */
  template <typename Q = T,
            std::enable_if_t<detail::owns_pointee_v<Q> && !std::is_const_v<typename detail::pointer_like<Q>::target>,
                             int> = 0>
  [[nodiscard]] optional_ref<typename detail::pointer_like<Q>::target>
  as_deref_mut() & noexcept RELOCO_LIFETIMEBOUND {
    using result_t = optional_ref<typename detail::pointer_like<Q>::target>;
    if (has_value_) {
      if (auto *p = detail::pointer_like<Q>::raw(**this)) {
        RELOCO_UNSAFE("p is the non-null target of the owning pointer this optional holds (owns_pointee): it lives "
                      "while this optional, which the result borrows, holds it") {
          return result_t(*p);
        }
      }
    }
    return result_t(nullopt);
  }

  /**
   * @brief Rust `Option::or` equivalent (renamed, since `or` is a reserved alternative token in C++): returns
   * `*this` if it holds a value, otherwise @p other. Eager; use `or_else` for a lazy fallback.
   */
  [[nodiscard]] optional or_(optional other) const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    if (has_value_) {
      return *this;
    }
    return other;
  }

  /** @brief Rust `Option::ok_or_else` equivalent: like `ok_or`, but the error comes from calling @p f lazily. */
  template <typename F>
  [[nodiscard]] result<T> ok_or_else(F &&f) const & noexcept(std::is_nothrow_copy_constructible_v<T>) {
    if (has_value_) {
      return value_;
    }
    return reloco::unexpected(f());
  }

  /**
   * @brief Rust `Option::replace` equivalent: moves @p value in, returning
   * whatever `*this` held beforehand (empty or not) as a fresh
   * `optional<T>`.
   */
  template <typename U = T>
  // the previous value is returned for convenience; discarding it is a legitimate use.
  optional replace(U &&value) & noexcept(std::is_nothrow_constructible_v<T, U &&> &&
                                         std::is_nothrow_move_constructible_v<T>) {
    // `o.replace(*o)` would build the new value from the old one after take() moved it out.
    RELOCO_DEBUG_ASSERT(!points_into_value(value), "optional::replace: the argument refers to the value it replaces");
    optional old = take();
    construct(std::forward<U>(value));
    return old;
  }

  /**
   * @brief Rust `Option::get_or_insert` equivalent: if empty, moves
   * @p value in; either way, returns a reference to the now-present
   * value.
   */
  T &get_or_insert(T value) & noexcept(std::is_nothrow_move_constructible_v<T>) RELOCO_LIFETIMEBOUND {
    if (!has_value_)
      construct(std::move(value));
    RELOCO_UNSAFE("has_value_ is true here: it was already, or construct has just made it so") { return value_; }
  }

  /**
   * @brief Rust `Option::get_or_insert_with` equivalent: if empty, invokes
   * @p factory (which takes no arguments) and moves its result in --
   * @p factory is never invoked when a value is already present; either
   * way, returns a reference to the now-present value.
   */
  template <typename F> T &get_or_insert_with(F &&factory) & noexcept RELOCO_LIFETIMEBOUND {
    if (!has_value_)
      construct(factory());
    RELOCO_UNSAFE("has_value_ is true here: it was already, or construct has just made it so") { return value_; }
  }

  /**
   * @brief Rust `Option::insert` equivalent: unconditionally (re)constructs
   * the contained value from @p value, discarding any previous one, and
   * returns a reference to it. Unlike `get_or_insert`, this always
   * overwrites; this is an alias of `emplace(value)`.
   */
  template <typename U = T>
  T &insert(U &&value) & noexcept(std::is_nothrow_constructible_v<T, U &&>) RELOCO_LIFETIMEBOUND {
    return emplace(std::forward<U>(value));
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure a value is present") T &unsafe_value() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(has_value_, "optional has no value");
    return value_;
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure a value is present") const T &unsafe_value() const & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(has_value_, "optional has no value");
    return value_;
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure a value is present") const T &unsafe_value() const && = delete;

  [[nodiscard]] RELOCO_UNSAFE("callers ensure a value is present") T *unsafe_ptr() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(has_value_, "optional has no value");
    return std::addressof(value_);
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure a value is present") const T *unsafe_ptr() const & noexcept
      RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(has_value_, "optional has no value");
    return std::addressof(value_);
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure a value is present") const T *unsafe_ptr() const && = delete;

  /**
   * @brief Replaces any value with one constructed in place from @p args.
   *
   * The old value is destroyed first, so no argument may refer to it. reloco-aliased-arguments flags
   * `o.emplace(*o)` and `o.insert(o->member)` at compile time, and debug builds assert when an argument lies inside
   * the value. An argument pointing into memory the value owns elsewhere (`o.emplace(o->items[0])`) is not caught.
   */
  template <typename... Args>
  T &emplace(Args &&...args) & noexcept(std::is_nothrow_constructible_v<T, Args...>) RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT((!points_into_value(args) && ...),
                        "optional::emplace: an argument refers to the value it replaces");
    destroy();
    construct(std::forward<Args>(args)...);
    RELOCO_UNSAFE("construct has just made value_ live") { return value_; }
  }

  RELOCO_REINITIALIZES void reset() noexcept { destroy(); }

  void swap(optional &other) noexcept(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>) {
    if (has_value_ == other.has_value_) {
      if (has_value_) {
        using std::swap;
        RELOCO_UNSAFE("both have values (has_value_ is equal and true): value_ and other.value_ are live") {
          swap(value_, other.value_);
        }
      }
    } else {
      if (has_value_) {
        RELOCO_UNSAFE("this has a value and other does not: value_ is live and other's storage is empty") {
          other.construct(std::move(value_));
        }
        destroy();
      } else {
        RELOCO_UNSAFE("other has a value and this does not: other.value_ is live and this storage is empty") {
          construct(std::move(other.value_));
        }
        other.destroy();
      }
    }
  }

private:
  /** @brief Whether the object @p arg lies inside the held value (false when empty, or for a function). */
  template <typename A> [[nodiscard, maybe_unused]] bool points_into_value(const A &arg) const noexcept {
    if constexpr (!std::is_object_v<A> || std::is_volatile_v<A>) {
      return false;
    } else {
      if (!has_value_)
        return false;
      const std::less<const void *> lt{};

      RELOCO_UNSAFE("value_ is live, checked above; only addresses are compared") {
        return !lt(std::addressof(arg), std::addressof(value_)) && lt(std::addressof(arg), std::addressof(value_) + 1);
      }
    }
  }

  using storage::construct;
  using storage::destroy;
  using storage::has_value_;
  using storage::value_;
};

/**
 * @brief Optional natively propagates the relocatability of its underlying type.
 */
template <typename T>
struct RELOCO_UNSAFE("it holds its elements inline and no pointer to itself: it relocates when every element type does")
    is_trivially_relocatable<optional<T>> : is_trivially_relocatable<T> {};

template <typename T> [[nodiscard]] constexpr bool operator==(const optional<T> &lhs, const optional<T> &rhs) noexcept {
  if (lhs.has_value() != rhs.has_value())
    return false;
  if (!lhs.has_value())
    return true;

  RELOCO_UNSAFE("both hold values, checked above") { return lhs.unsafe_value() == rhs.unsafe_value(); }
}

template <typename T> [[nodiscard]] constexpr bool operator!=(const optional<T> &lhs, const optional<T> &rhs) noexcept {
  return !(lhs == rhs);
}

template <typename T> [[nodiscard]] constexpr bool operator==(const optional<T> &opt, nullopt_t) noexcept {
  return !opt.has_value();
}

template <typename T> [[nodiscard]] constexpr bool operator==(nullopt_t, const optional<T> &opt) noexcept {
  return !opt.has_value();
}

template <typename T> [[nodiscard]] constexpr bool operator!=(const optional<T> &opt, nullopt_t) noexcept {
  return opt.has_value();
}

template <typename T> [[nodiscard]] constexpr bool operator!=(nullopt_t, const optional<T> &opt) noexcept {
  return opt.has_value();
}

template <typename T, typename U>
[[nodiscard]] constexpr bool operator==(const optional<T> &opt, const U &value) noexcept {

  RELOCO_UNSAFE("opt.has_value() is checked first") { return opt.has_value() ? opt.unsafe_value() == value : false; }
}

template <typename T, typename U>
[[nodiscard]] constexpr bool operator==(const U &value, const optional<T> &opt) noexcept {
  return opt == value;
}

template <typename T, typename U>
[[nodiscard]] constexpr bool operator!=(const optional<T> &opt, const U &value) noexcept {
  return !(opt == value);
}

template <typename T, typename U>
[[nodiscard]] constexpr bool operator!=(const U &value, const optional<T> &opt) noexcept {
  return !(opt == value);
}

/**
 * @brief Rust `Result::ok()` equivalent: converts a present value into
 * `optional<T>`, discarding the error on failure. Named `Ok` (capitalized)
 * to match Rust's `Result::Ok` variant casing rather than the lowercase
 * accessor method.
 */
template <typename T, typename E> [[nodiscard]] auto Ok(const expected<T, E> &e) noexcept {
  if (e.has_value())
    return optional<T>(e.value());
  return optional<T>(nullopt);
}

/**
 * @brief Rust `Result::err()` equivalent: converts a failure into
 * `optional<E>`, discarding the value on success. Named `Err`
 * (capitalized) to match Rust's `Result::Err` variant casing.
 */
template <typename T, typename E> [[nodiscard]] auto Err(const expected<T, E> &e) noexcept {
  if (!e.has_value())
    return optional<E>(e.error());
  return optional<E>(nullopt);
}

/**
 * @brief Rust `bool::then` equivalent: if @p condition is `true`, invokes
 * @p f (which takes no arguments) and returns its result wrapped in a new
 * `optional`; otherwise returns an empty `optional` of the same type,
 * without invoking @p f.
 */
template <typename F> [[nodiscard]] auto then(bool condition, F &&f) noexcept {
  using U = decltype(f());
  if (condition)
    return optional<U>(f());
  return optional<U>(nullopt);
}

/**
 * @brief Rust `bool::then_some` equivalent: if @p condition is `true`,
 * moves @p value into a new `optional<T>`; otherwise returns an empty
 * `optional<T>`, without evaluating @p value further. Unlike `then()`,
 * @p value is always constructed regardless of @p condition (it is an
 * ordinary function argument, not a lazily-invoked callable); prefer
 * `then()` when constructing the value has a cost worth skipping.
 */
template <typename T>
[[nodiscard]] optional<T> then_some(bool condition, T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
  if (condition)
    return optional<T>(std::move(value));
  return optional<T>(nullopt);
}

/**
 * @brief Rust `Option::flatten` equivalent: collapses a nested
 * `optional<optional<T>>` into an `optional<T>` (empty if either layer is
 * empty). Implemented as a free function since C++ cannot partially
 * specialize a member function on `T` itself being an `optional`.
 */
template <typename T> [[nodiscard]] auto flatten(const optional<optional<T>> &opt) noexcept {
  if (opt.has_value())
    return optional<T>(opt.value());
  return optional<T>(nullopt);
}

/** @copydoc flatten(const optional<optional<T>> &) */
template <typename T> [[nodiscard]] auto flatten(optional<optional<T>> &&opt) noexcept {
  if (opt.has_value())
    return optional<T>(std::move(opt).value());
  return optional<T>(nullopt);
}

/**
 * @brief Rust `Option::transpose` equivalent: turns `optional<expected<T, E>>` into `expected<optional<T>, E>`.
 * An empty optional becomes a successful empty optional; an error stays an error. Free function for the same
 * reason as `flatten`.
 */
template <typename T, typename E> [[nodiscard]] auto transpose(const optional<expected<T, E>> &opt) noexcept {
  using Out = expected<optional<T>, E>;
  if (!opt.has_value()) {
    return Out(optional<T>(nullopt));
  }
  if (opt.value().has_value()) {
    return Out(optional<T>(opt.value().value()));
  }
  return Out(reloco::unexpected(opt.value().error()));
}

/**
 * @brief Rust `Result::transpose` equivalent: turns `expected<optional<T>, E>` into
 * `optional<expected<T, E>>`. An error or a present value becomes a present optional; an empty one stays empty.
 */
template <typename T, typename E> [[nodiscard]] auto transpose(const expected<optional<T>, E> &res) noexcept {
  using Out = optional<expected<T, E>>;
  if (!res.has_value()) {
    return Out(expected<T, E>(reloco::unexpected(res.error())));
  }
  if (res.value().has_value()) {
    return Out(expected<T, E>(res.value().value()));
  }
  return Out(nullopt);
}

} // namespace reloco