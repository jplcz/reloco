// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file static_ref.hpp
 * @brief `static_ref<T>`: a reference to an object with static storage duration, as Rust's `&'static T`, and
 * `static_ptr<T>`, the same or nothing, as `Option<&'static T>`.
 *
 * It is made only from a template argument (`static_ref<const table>::of<s_table>()`), which the language requires
 * to name an object with static storage duration: the object outlives every reference to it, so reading through one
 * needs no unsafe code. Typical use: the table of entries of a type-erased handle.
 *
 * @code
 * struct ops { int (*answer)() noexcept; };
 * inline constexpr ops s_ops{[]() noexcept { return 42; }};
 * constexpr auto table = reloco::static_ref<const ops>::of<s_ops>();
 * int x = table->answer();
 * @endcode
 */

#include "detail/assert.hpp"
#include "lifetime.hpp"

#include <memory>

namespace reloco {

template <typename T> class static_ref {
public:
  /** @brief The reference to @p Object, which the language requires to have static storage duration. */
  template <T &Object> [[nodiscard]] static constexpr static_ref of() noexcept {
    return static_ref(std::addressof(Object));
  }

  [[nodiscard]] constexpr T &get() const noexcept {
    RELOCO_UNSAFE("made only from a template argument, which names an object with static storage duration") {
      return *object_;
    }
  }
  [[nodiscard]] constexpr T &operator*() const noexcept { return get(); }
  [[nodiscard]] constexpr T *operator->() const noexcept { return object_; }

  [[nodiscard]] friend constexpr bool operator==(static_ref a, static_ref b) noexcept {
    return a.object_ == b.object_;
  }
  [[nodiscard]] friend constexpr bool operator!=(static_ref a, static_ref b) noexcept { return !(a == b); }

private:
  constexpr explicit static_ref(T *RELOCO_STATIC_STR object) noexcept : object_(object) {}

  template <typename> friend class static_ptr;

  T *RELOCO_STATIC_STR object_;
};

/**
 * @brief A reference to an object with static storage duration, or nothing, as Rust's `Option<&'static T>`: the
 * table of a type-erased handle that may be empty. Reading through an empty one is a checked failure
 * (RELOCO_ASSERT), as `Option::unwrap`.
 */
template <typename T> class static_ptr {
public:
  constexpr static_ptr() noexcept = default;
  constexpr static_ptr(static_ref<T> ref) noexcept : object_(ref.object_) {} // NOLINT(google-explicit-constructor)

  /** @brief A pointer to @p Object, which the language requires to have static storage duration. */
  template <T &Object> [[nodiscard]] static constexpr static_ptr of() noexcept {
    return static_ptr(static_ref<T>::template of<Object>());
  }

  [[nodiscard]] constexpr explicit operator bool() const noexcept { return object_ != nullptr; }

  [[nodiscard]] constexpr T &get() const noexcept {
    RELOCO_ASSERT(object_ != nullptr, "static_ptr is empty");
    RELOCO_UNSAFE("not null (checked above), and made only from a static_ref, which names an object with static "
                  "storage duration") {
      return *object_;
    }
  }
  [[nodiscard]] constexpr T &operator*() const noexcept { return get(); }
  [[nodiscard]] constexpr T *operator->() const noexcept {
    RELOCO_ASSERT(object_ != nullptr, "static_ptr is empty");
    return object_;
  }

  [[nodiscard]] friend constexpr bool operator==(static_ptr a, static_ptr b) noexcept {
    return a.object_ == b.object_;
  }
  [[nodiscard]] friend constexpr bool operator!=(static_ptr a, static_ptr b) noexcept { return !(a == b); }

private:
  T *RELOCO_STATIC_STR object_ = nullptr;
};

} // namespace reloco
