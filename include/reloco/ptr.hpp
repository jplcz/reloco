// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file ptr.hpp
 * @brief Rust's `core::ptr`: making raw pointers in safe code, and the unsafe operations on them.
 *
 * As in Rust, making a raw pointer is safe and using it is not. The constructors here (`from_mut`, `from_ref`,
 * `cast`, `cast_mut`, `null_mut`, `dangling`, `with_exposed_provenance`) are safe. A pointer made by `from_mut`/`from_ref`
 * keeps no borrow that conflicts with later uses of what it points to; reloco-tidy only checks that the pointee
 * outlives it. So code that links an object to itself (a handler registered in a member, a self pointer stored in
 * a node) needs no unsafe block to take the pointer. The operations (`as_mut`, `read`, `write`, `copy`, ...) are
 * `RELOCO_UNSAFE` functions: each call is unsafe code that says why the pointer is valid.
 *
 * @code
 * watch_base *const self = reloco::ptr::from_mut(static_cast<watch_base &>(w)); // holds no borrow of w
 * watch_data &d = w.platform_data();
 * d.watch = self;
 *
 * RELOCO_UNSAFE("slot holds a live value, destroyed right after") { value = reloco::ptr::read(slot); }
 * @endcode
 */

#include "lifetime.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#if RELOCO_TIDY_ANNOTATIONS
#define RELOCO_DETAIL_RAW_ADDRESS [[clang::annotate("reloco_raw_address")]]
#else
#define RELOCO_DETAIL_RAW_ADDRESS
#endif

namespace reloco::ptr {

// ---- Making raw pointers: safe ----

/** @brief The address of @p x as a raw pointer (Rust's `ptr::from_mut`, `&raw mut x`). */
template <typename T> RELOCO_DETAIL_RAW_ADDRESS [[nodiscard]] constexpr T *from_mut(T &x) noexcept {
  return std::addressof(x);
}
template <typename T> T *from_mut(const T &&) = delete;

/** @brief The address of @p x as a raw pointer to const (Rust's `ptr::from_ref`, `&raw const x`). */
template <typename T> RELOCO_DETAIL_RAW_ADDRESS [[nodiscard]] constexpr const T *from_ref(const T &x) noexcept {
  return std::addressof(x);
}
template <typename T> const T *from_ref(const T &&) = delete;

/** @brief A null pointer to `T` (Rust's `ptr::null_mut`). */
template <typename T> [[nodiscard]] constexpr T *null_mut() noexcept { return nullptr; }

/** @brief A null pointer to const `T` (Rust's `ptr::null`). */
template <typename T> [[nodiscard]] constexpr const T *null() noexcept { return nullptr; }

/**
 * @brief A non-null, aligned pointer to `T` that points to no object (Rust's `ptr::dangling_mut`, `NonNull::dangling`):
 * the data of an empty buffer, valid for zero-sized accesses only.
 */
template <typename T> [[nodiscard]] inline T *dangling() noexcept {
  return reinterpret_cast<T *>(static_cast<std::uintptr_t>(alignof(T)));
}

/**
 * @brief @p p as a pointer to `U` (Rust's `<*mut T>::cast`): the same address, nothing read. Using the result is
 * unsafe code that must know a `U` lives there. It never casts away const (Rust's `cast_mut` is a separate step).
 */
template <typename U, typename T> [[nodiscard]] inline U *cast(T *p RELOCO_LIFETIMEBOUND) noexcept {
  static_assert(std::is_const_v<U> || !std::is_const_v<T>, "ptr::cast does not cast away const");
  using void_ptr = std::conditional_t<std::is_const_v<T>, const void *, void *>;
  RELOCO_UNSAFE("only a pointer is made: reading or writing through it is the caller's unsafe code") {
    return static_cast<U *>(static_cast<void_ptr>(p));
  }
}

/**
 * @brief @p p as a pointer to non-const `T` (Rust's `<*const T>::cast_mut`): the same address, nothing written.
 * Writing through the result is unsafe code that must know the object is not const and not shared.
 */
template <typename T> [[nodiscard]] constexpr T *cast_mut(const T *p) noexcept {
  RELOCO_UNSAFE("only a pointer is made: writing through it is the caller's unsafe code") { return const_cast<T *>(p); }
}

/** @brief The address of @p p as an integer (Rust's `<*const T>::expose_provenance`). */
template <typename T> [[nodiscard]] inline std::uintptr_t expose_provenance(const T *p) noexcept {
  return reinterpret_cast<std::uintptr_t>(p);
}

/**
 * @brief A pointer to `T` at integer address @p addr (Rust's `ptr::with_exposed_provenance_mut`): for addresses
 * from outside the program's objects (a mapping, a kernel table) or from `expose_provenance`.
 */
template <typename T> [[nodiscard]] inline T *with_exposed_provenance(std::uintptr_t addr) noexcept {
  return reinterpret_cast<T *>(addr);
}

/**
 * @brief @p p moved by @p count bytes (Rust's `<*mut T>::wrapping_byte_add`): only an address is computed, so it may
 * leave the object @p p points into, which built-in pointer arithmetic may not. Using the result is unsafe code
 * that must know what lives there.
 */
template <typename T> [[nodiscard]] inline T *wrapping_byte_add(T *p RELOCO_LIFETIMEBOUND, std::size_t count) noexcept {
  RELOCO_UNSAFE("only an address is made, through an integer: nothing is read or written") {
    return reinterpret_cast<T *>(reinterpret_cast<std::uintptr_t>(p) + count);
  }
}

/** @brief Whether @p a and @p b point to the same address (Rust's `ptr::eq`, `ptr::addr_eq`). */
template <typename T, typename U> [[nodiscard]] constexpr bool eq(const T *a, const U *b) noexcept {
  return static_cast<const void *>(a) == static_cast<const void *>(b);
}

/** @brief Whether @p a and @p b are the same object, not equal values (Rust's `ptr::eq(&a, &b)`). */
template <typename T, typename U> [[nodiscard]] constexpr bool same_object(const T &a, const U &b) noexcept {
  return eq(std::addressof(a), std::addressof(b));
}

// ---- Using raw pointers: unsafe ----

/** @brief The object @p p points to (Rust's `&mut *p`, `<*mut T>::as_mut`). */
template <typename T>
RELOCO_UNSAFE("p is not null, points to a live T, and nothing else uses that T while the reference is used")
[[nodiscard]] constexpr T &as_mut(T *p) noexcept {
  RELOCO_UNSAFE("p is not null, points to a live T, and nothing else uses that T while the reference is used") {
    return *p;
  }
}

/** @brief The object @p p points to, shared (Rust's `&*p`, `<*const T>::as_ref`). */
template <typename T>
RELOCO_UNSAFE("p is not null, points to a live T, and nothing writes that T while the reference is used")
[[nodiscard]] constexpr const T &as_ref(const T *p) noexcept {
  RELOCO_UNSAFE("p is not null, points to a live T, and nothing writes that T while the reference is used") {
    return *p;
  }
}

/**
 * @brief Moves the value out of `*p` (Rust's `ptr::read`). `*p` is left moved-from: the caller destroys it or
 * writes a new value over it, and uses it no more.
 */
template <typename T>
RELOCO_UNSAFE("p points to a live T that nothing else uses, and the caller destroys or overwrites it next")
[[nodiscard]] constexpr T read(T *p) noexcept(std::is_nothrow_move_constructible_v<T>) {
  RELOCO_UNSAFE("p points to a live T that nothing else uses, and the caller destroys or overwrites it next") {
    return T(std::move(*p));
  }
}

/** @brief Constructs @p value in the storage at @p p, destroying nothing there (Rust's `ptr::write`). */
template <typename T>
RELOCO_UNSAFE("p is aligned storage for a T that holds no live object, or one that needs no destruction")
inline void write(T *p, T value) noexcept(std::is_nothrow_move_constructible_v<T>) {
  RELOCO_UNSAFE("p is aligned storage for a T that holds no live object, or one that needs no destruction") {
    ::new (static_cast<void *>(p)) T(std::move(value));
  }
}

/** @brief Replaces `*p` with @p value and returns the old value (Rust's `ptr::replace`). */
template <typename T>
RELOCO_UNSAFE("p points to a live T that nothing else uses during the call")
[[nodiscard]] constexpr T
    replace(T *p, T value) noexcept(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>) {
  RELOCO_UNSAFE("p points to a live T that nothing else uses during the call") {
    T old(std::move(*p));
    *p = std::move(value);
    return old;
  }
}

/** @brief Swaps `*a` and `*b` (Rust's `ptr::swap`); they may be the same object. */
template <typename T>
RELOCO_UNSAFE("a and b point to live Ts that nothing else uses during the call")
constexpr void swap(T *a, T *b) noexcept(std::is_nothrow_swappable_v<T>) {
  RELOCO_UNSAFE("a and b point to live Ts that nothing else uses during the call") {
    if (a != b) {
      using std::swap;
      swap(*a, *b);
    }
  }
}

/** @brief Runs the destructor of `*p` (Rust's `ptr::drop_in_place`); the storage stays the caller's. */
template <typename T>
RELOCO_UNSAFE("p points to a live T that nothing uses afterwards")
inline void drop_in_place(T *p) noexcept {
  std::destroy_at(p);
}

/**
 * @brief Copies @p count values from @p src to @p dst, which do not overlap (Rust's `ptr::copy_nonoverlapping`).
 * Bitwise, as in Rust: for trivially copyable types.
 */
template <typename T>
RELOCO_UNSAFE("src holds count readable values, dst has room for count values, and the two do not overlap")
inline void copy_nonoverlapping(const T *src, T *dst, std::size_t count) noexcept {
  RELOCO_UNSAFE("src holds count readable values, dst has room for count values, and the two do not overlap") {
    static_assert(std::is_trivially_copyable_v<T>,
                  "ptr::copy_nonoverlapping copies bits: T must be trivially copyable");
    if (count != 0)
      std::memcpy(dst, src, count * sizeof(T));
  }
}

/** @brief Copies @p count values from @p src to @p dst, which may overlap (Rust's `ptr::copy`). */
template <typename T>
RELOCO_UNSAFE("src holds count readable values and dst has room for count values")
inline void copy(const T *src, T *dst, std::size_t count) noexcept {
  RELOCO_UNSAFE("src holds count readable values and dst has room for count values") {
    static_assert(std::is_trivially_copyable_v<T>, "ptr::copy copies bits: T must be trivially copyable");
    if (count != 0)
      std::memmove(dst, src, count * sizeof(T));
  }
}

/** @brief Sets every byte of @p count values at @p dst to @p byte (Rust's `ptr::write_bytes`). */
template <typename T>
RELOCO_UNSAFE("dst has room for count values, and these bytes form a valid T")
inline void write_bytes(T *dst, unsigned char byte, std::size_t count) noexcept {
  RELOCO_UNSAFE("dst has room for count values, and these bytes form a valid T") {
    static_assert(std::is_trivially_copyable_v<T>, "ptr::write_bytes sets bits: T must be trivially copyable");
    if (count != 0)
      std::memset(dst, byte, count * sizeof(T));
  }
}

} // namespace reloco::ptr
