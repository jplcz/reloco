// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file value_ptr.hpp
 * @brief Nullable non-owning pointer wrapper with lifetime annotations. */

#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "optional_ref.hpp"
#include <cstddef>
#include <type_traits>

namespace reloco {

/**
 * @brief Nullable, non-owning pointer to a caller-owned value.
 *
 * `value_ptr` documents retained pointer relationships without taking
 * ownership. The pointed object must outlive the wrapper and every pointer or
 * reference obtained from it.
 */
template <typename T> class RELOCO_POINTER value_ptr {
public:
  constexpr value_ptr() noexcept = default;
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr value_ptr(std::nullptr_t) noexcept {}

  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr value_ptr(U *ptr RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept : ptr_(ptr) {}

  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr value_ptr(value_ptr<U> other RELOCO_LIFETIMEBOUND) noexcept : ptr_(other.ptr_) {}

  [[nodiscard]] constexpr T *get() const noexcept { return ptr_; }

  // value_ptr is built from any raw pointer, so nothing proves the pointee is alive: reading through it is unsafe,
  // as dereferencing a raw pointer is (Rust's *const T). Prefer a reference, span, unique_ptr or rc.
  template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
  RELOCO_UNSAFE("callers ensure the pointee is still alive")
  [[nodiscard]] constexpr U &operator*() const noexcept { RELOCO_UNSAFE("callers ensure the pointee is still alive") {
    RELOCO_ASSERT(ptr_ != nullptr, "value_ptr: dereferencing a null pointer");
    return *ptr_;
  }
}

  RELOCO_UNSAFE("callers ensure the pointee is still alive")
  [[nodiscard]] constexpr T *operator->() const noexcept {
    RELOCO_ASSERT(ptr_ != nullptr, "value_ptr: dereferencing a null pointer");
    return ptr_;
  }

  /**
   * @brief Dereferences without the always-on null check.
   *
   * Explicitly-unsafe tier: only a `RELOCO_DEBUG_ASSERT`, so it is compiled
   * out under `NDEBUG` (unless `RELOCO_DEBUG` is also defined). Use only
   * once the caller has already established non-null via `operator bool()`
   * or `get()` and dereferences repeatedly on a hot path where the checked
   * `operator*`/`operator->` overhead is unacceptable.
   *
   * Marked `RELOCO_UNSAFE`: reloco-tidy requires every call site to sit in a
   * `RELOCO_UNSAFE("why it is sound")` block, making the opt-out to the unsafe
   * tier explicit, greppable and justified at each use.
   */
  template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
  [[nodiscard]] RELOCO_UNSAFE(
      "callers ensure it is not null and the pointee is still alive") constexpr U &unsafe_deref() const noexcept { RELOCO_UNSAFE("callers ensure it is not null and the pointee is still alive") {
    RELOCO_DEBUG_ASSERT(ptr_ != nullptr, "value_ptr: dereferencing a null pointer");
    return *ptr_;
  }
}

  [[nodiscard]] constexpr explicit operator bool() const noexcept { return ptr_ != nullptr; }

  /**
   * @brief The pointee as a shared reference, or nothing when null (Rust's unsafe `<*const T>::as_ref`). Unsafe: the
   * caller states why the pointee outlives every use of the reference; a safe accessor wrapping this is where that
   * invariant lives.
   */
  template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
  RELOCO_UNSAFE("callers ensure the pointee outlives the reference")
  [[nodiscard]] constexpr optional<const U &> as_ref() const noexcept {
    if (ptr_ == nullptr) {
      return nullopt;
    }
    RELOCO_UNSAFE("not null, checked above; the pointee's lifetime is the caller's promise") { return *ptr_; }
  }

  /** @brief The pointee as a mutable reference, or nothing when null (Rust's unsafe `<*mut T>::as_mut`). */
  template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
  RELOCO_UNSAFE("callers ensure the pointee outlives the reference and nothing else accesses it meanwhile")
  [[nodiscard]] constexpr optional<U &> as_mut() const noexcept {
    if (ptr_ == nullptr) {
      return nullopt;
    }
    RELOCO_UNSAFE("not null, checked above; the pointee's lifetime is the caller's promise") { return *ptr_; }
  }

private:
  template <typename> friend class value_ptr;

  T *ptr_{nullptr};
};

template <typename T> value_ptr(T *) -> value_ptr<T>;

} // namespace reloco
