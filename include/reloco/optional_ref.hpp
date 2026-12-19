// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file optional_ref.hpp
 * @brief `optional_ref<T>`: a reference to a `T`, or nothing, as Rust's `Option<&'a T>` (`optional_ref<const T>`)
 * and `Option<&'a mut T>` (`optional_ref<T>`).
 *
 * It is made only from a reference (or empty), so it borrows what it refers to, as a reference does, and reading
 * through it needs no unsafe code: dereferencing an empty one is a checked error (`RELOCO_ASSERT`, never disabled),
 * like Rust's `Option::unwrap`. It is trivially copyable and usable in constant expressions, like `Option<&T>`,
 * which is `Copy`. Prefer it to `optional<std::reference_wrapper<T>>`.
 *
 * @code
 * reloco::optional_ref<const config> find(const registry &r RELOCO_LIFETIMEBOUND, string_view name) noexcept;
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
#include "lifetime.hpp"

#include <memory>
#include <type_traits>

namespace reloco {

template <typename T> class optional;

template <typename T> class RELOCO_POINTER optional_ref {
  static_assert(!std::is_reference_v<T>, "optional_ref<T> refers to a T: name the type, not a reference to it");

public:
  using value_type = T;

  constexpr optional_ref() noexcept = default;
  // Converts from nullopt implicitly, as optional does.
  constexpr optional_ref(nullopt_t) noexcept {}

  // Converts from a reference implicitly, as Rust's Some(&x) coerces to Option<&T> at a call.
  constexpr optional_ref(T &value RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : ptr_(std::addressof(value)) {}
  /** @brief No reference to a temporary: it would dangle at the end of the full expression. */
  optional_ref(const std::remove_const_t<T> &&) = delete;

  /** @brief From a reference to a `U` convertible to a `T` reference (`T` to `const T`, derived to base). */
  template <typename U, std::enable_if_t<!std::is_same_v<U, T> && std::is_convertible_v<U *, T *>, int> = 0>
  // Widening, as `&mut T` coerces to `&T` in Rust.
  constexpr optional_ref(optional_ref<U> other RELOCO_LIFETIMEBOUND) noexcept : ptr_(other.ptr_) {}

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

  /** @brief Takes the reference out, leaving this empty (Rust's `Option::take`). */
  constexpr optional_ref take() noexcept {
    const optional_ref taken = *this;
    ptr_ = nullptr;
    return taken;
  }

  constexpr void reset() noexcept { ptr_ = nullptr; }

  [[nodiscard]] friend constexpr bool operator==(optional_ref r, nullopt_t) noexcept { return !r.has_value(); }
  [[nodiscard]] friend constexpr bool operator==(nullopt_t, optional_ref r) noexcept { return !r.has_value(); }
  [[nodiscard]] friend constexpr bool operator!=(optional_ref r, nullopt_t) noexcept { return r.has_value(); }
  [[nodiscard]] friend constexpr bool operator!=(nullopt_t, optional_ref r) noexcept { return r.has_value(); }

private:
  template <typename> friend class optional_ref;

  T *ptr_ = nullptr;
};

} // namespace reloco
