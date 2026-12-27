// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file optional_ref.hpp
 * @brief `optional<T &>` (also named `optional_ref<T>`): a reference to a `T`, or nothing, as Rust's
 * `Option<&'a T>` (`optional<const T &>`) and `Option<&'a mut T>` (`optional<T &>`).
 *
 * It is made only from a reference (or empty), so it borrows what it refers to, as a reference does, and reading
 * through it needs no unsafe code: dereferencing an empty one is a checked error (`RELOCO_ASSERT`, never disabled),
 * like Rust's `Option::unwrap`. It is trivially copyable and usable in constant expressions, like `Option<&T>`,
 * which is `Copy`. Assigning to one rebinds it (it never assigns through), as assigning an `Option<&T>` does.
 *
 * @code
 * reloco::optional<const config &> find(const registry &r RELOCO_LIFETIMEBOUND, string_view name) noexcept;
 *
 * if (auto c = find(r, "net")) {
 *   use(c->port);
 * }
 * @endcode
 *
 * Unlike `value_ptr<T>`, which is made from any raw pointer and so is unsafe to dereference, nothing but a reference
 * goes in: there is no constructor from a pointer.
 */

#include "detail/assert.hpp"
#include "detail/nullopt.hpp"
#include "detail/optional_fwd.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"

#include <memory>
#include <type_traits>

namespace reloco {

template <typename T> class RELOCO_POINTER optional<T &, void> {
public:
  using value_type = T;

  constexpr optional() noexcept = default;
  // Converts from nullopt implicitly, as optional does.
  constexpr optional(nullopt_t) noexcept {}

  // Converts from a reference implicitly, as Rust's Some(&x) coerces to Option<&T> at a call.
  constexpr optional(T &value RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : ptr_(std::addressof(value)) {}
  /** @brief No reference to a temporary: it would dangle at the end of the full expression. */
  optional(const std::remove_const_t<T> &&) = delete;

  /** @brief From a reference to a `U` convertible to a `T` reference (`T` to `const T`, derived to base). */
  template <typename U, std::enable_if_t<!std::is_same_v<U, T> && std::is_convertible_v<U *, T *>, int> = 0>
  // Widening, as `&mut T` coerces to `&T` in Rust.
  constexpr optional(optional<U &> other RELOCO_LIFETIMEBOUND) noexcept : ptr_(other.ptr_) {}

  [[nodiscard]] constexpr bool has_value() const noexcept { return ptr_ != nullptr; }
  [[nodiscard]] constexpr explicit operator bool() const noexcept { return ptr_ != nullptr; }

  /** @brief The referenced `T`; asserts (always on) when empty, as Rust's `Option::unwrap` panics. */
  [[nodiscard]] constexpr T &value() const noexcept {
    RELOCO_ASSERT(ptr_ != nullptr, "optional_ref: value() on an empty reference");
    RELOCO_UNSAFE("ptr_ is not null (asserted above) and was made from a reference, which this object borrows") {
      return *ptr_;
    }
  }
  [[nodiscard]] constexpr T &operator*() const noexcept { return value(); }
  [[nodiscard]] constexpr T *operator->() const noexcept { return std::addressof(value()); }

  /** @brief The referenced `T`, or @p fallback when empty (Rust's `Option::unwrap_or`). */
  [[nodiscard]] constexpr T &value_or(T &fallback RELOCO_LIFETIMEBOUND) const noexcept {
    return ptr_ != nullptr ? value() : fallback;
  }
  T &value_or(const std::remove_const_t<T> &&) const = delete;

  /** @brief The address, or null; using it is up to the caller, as with Rust's `Option::map(ptr::from_ref)`. */
  [[nodiscard]] constexpr T *as_ptr() const noexcept { return ptr_; }

  /** @brief A copy of the referenced value, or nothing (Rust's `Option::cloned`). Include `optional.hpp`. */
  template <typename U = std::remove_const_t<T>> [[nodiscard]] optional<U> cloned() const {
    if (ptr_ == nullptr) {
      return optional<U>(nullopt);
    }
    return optional<U>(value());
  }

  /** @brief A copy of the referenced value, or nothing (Rust's `Option::copied`); the same as `cloned`. */
  template <typename U = std::remove_const_t<T>> [[nodiscard]] optional<U> copied() const { return cloned<U>(); }

  /** @brief Takes the reference out, leaving this empty (Rust's `Option::take`). */
  constexpr optional take() noexcept {
    const optional taken = *this;
    ptr_ = nullptr;
    return taken;
  }

  constexpr void reset() noexcept { ptr_ = nullptr; }

  [[nodiscard]] friend constexpr bool operator==(optional r, nullopt_t) noexcept { return !r.has_value(); }
  [[nodiscard]] friend constexpr bool operator==(nullopt_t, optional r) noexcept { return !r.has_value(); }
  [[nodiscard]] friend constexpr bool operator!=(optional r, nullopt_t) noexcept { return r.has_value(); }
  [[nodiscard]] friend constexpr bool operator!=(nullopt_t, optional r) noexcept { return r.has_value(); }

private:
  template <typename, typename> friend class optional;

  T *ptr_ = nullptr;
};

/** @brief Another name for `optional<T &>`: a reference to a `T`, or nothing. */
template <typename T> using optional_ref = optional<T &>;

/**
 * @brief A reference shares what it refers to, as Rust's `Option<&T>`: Send and Sync when `T` is Sync. One to a
 * non-const `T` asks the same, which is stricter than Rust's `Option<&mut T>` (Send when `T` is Send).
 */
template <typename T>
struct RELOCO_UNSAFE("a borrow of a T, or nothing: moving it shares the T, which its Sync allows")
    is_send<optional<T &>> : is_sync<std::remove_const_t<T>> {};
template <typename T>
struct RELOCO_UNSAFE("a borrow of a T, or nothing: sharing it shares the T, which its Sync allows")
    is_sync<optional<T &>> : is_sync<std::remove_const_t<T>> {};

} // namespace reloco
