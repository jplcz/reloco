// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file construction_helpers.hpp
 * @brief `reloco::construction_helpers`, a compile-time dispatcher that
 * picks the most efficient way to construct or clone a type, based on
 * which of the `try_create`/`try_allocate`/`try_construct`/`try_clone`/
 * `try_clone_at` functions it implements (see `concepts.hpp` and
 * `docs/fallible-construction.md`).
 *
 * Ported from `reloco_legacy/include/reloco/construction_helpers.hpp`. Only
 * one thing differs from the legacy shape: legacy took a
 * `fallible_allocator &`; these take a `reloco::allocator_ref` (see
 * `allocator.hpp`) by value instead. Every function still returns a single,
 * fixed `reloco::result<T>` (or `result<void>`), exactly like legacy --
 * `concepts.hpp`'s `has_try_*_v` traits only recognize a `try_*` operation
 * that itself returns `reloco::result<...>`, so every tier already agrees
 * on the same error type and no per-instantiation deduction is needed.
 *
 * `try_construct` and `try_clone_at` placement-new directly into
 * caller-owned, uninitialized storage and manually destroy partially
 * constructed shells on failure -- raw memory management with no
 * bounds-tracked alternative, exactly like `allocator_ref`'s own operations
 * (see `docs/extending.md`). Like `allocator_ref`, both are marked
 * `RELOCO_UNSAFE` and must be called from inside a `RELOCO_UNSAFE("reason")`
 * block.
 * `try_allocate` and `try_clone` only ever return a newly constructed value
 * (never write through a caller-supplied pointer) and are not gated.
 */

#include "concepts.hpp"
#include "error.hpp"

#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/** Something that no constructor asks for, unless it takes everything. */
struct unlike_any_argument {};

/**
 * Whether @p T has a constructor that takes an allocator behind @p Args, as `explicit T(int, allocator_ref =
 * default_allocator())`. One that takes everything (`any`, a wrapper) would keep the allocator as its value.
 */
template <typename T, typename... Args>
inline constexpr bool takes_allocator_v =
    std::conjunction_v<std::is_class<T>, std::negation<std::is_aggregate<T>>,
                       std::is_constructible<T, Args..., allocator_ref>,
                       std::negation<std::is_constructible<T, Args..., unlike_any_argument>>>;

} // namespace detail

struct RELOCO_EXPORT construction_helpers {
  /**
   * @brief High-level in-place constructor dispatcher for caller-owned
   * memory.
   *
   * Resolves the most efficient construction strategy at compile time:
   *
   * 1. **In-place fallible** (`has_try_construct_v<T, Args...>`):
   *    placement-news a `noexcept`-default-constructed shell and calls
   *    `storage->try_construct(args...)`. Zero-copy; the most efficient
   *    path.
   * 2. **Factory fallible, explicit allocator**
   *    (`has_try_allocate_v<T, Args...>`): calls `T::try_allocate(alloc,
   *    args...)` and move-constructs the result into `storage`.
   * 3. **Factory fallible, default allocator**
   *    (`has_try_create_v<T, Args...>`): calls `T::try_create(args...)` and
   *    move-constructs the result into `storage`.
   * 4. **Standard nothrow**: falls back to plain placement-new with the
   *    given arguments; `T` must be `std::is_nothrow_constructible_v<T,
   *    Args...>`. If a constructor takes an `allocator_ref` behind them, it
   *    gets @p alloc.
   *
   * @note If any fallible tier fails, `storage` is left destroyed (the
   * shell's destructor has already run) rather than partially initialized.
   *
   * @param alloc The allocator to use for tiers 2 and 4.
   * @param storage Uninitialized memory of size >= `sizeof(T)`.
   * @param args Arguments forwarded to whichever tier is selected.
   */
  template <typename T, typename... Args>
  RELOCO_UNSAFE("callers pass uninitialized storage of at least sizeof(T) bytes, aligned for T")
  static std::enable_if_t<has_try_construct_v<T, Args...> || has_try_allocate_v<T, Args...> ||
                              has_try_create_v<T, Args...> || std::is_constructible_v<T, Args...>,
                          result<void>> try_construct(allocator_ref alloc, T *storage, Args &&...args) noexcept;

  /**
   * @brief High-level factory that produces a value of type `T` fallibly.
   *
   * Resolves the best creation strategy at compile time, prioritizing
   * explicit allocation, then default creation, then two-phase stack
   * construction, and finally standard nothrow construction.
   *
   * @param alloc The allocator to provide for tiers that support
   * `has_try_allocate_v`.
   */
  template <typename T, typename... Args>
  static std::enable_if_t<has_try_allocate_v<T, Args...> || has_try_create_v<T, Args...> ||
                              has_try_construct_v<T, Args...> || std::is_constructible_v<T, Args...>,
                          result<T>>
  try_allocate(allocator_ref alloc, Args &&...args) noexcept;

  /**
   * @brief Performs a fallible deep-copy, resolving the best strategy.
   *
   * 1. **`try_clone(alloc)`** (`has_try_clone_allocator_aware_v<T>`):
   *    custom deep-copy with an explicit allocator.
   * 2. **`try_clone()`** (`has_try_clone_self_contained_v<T>`): custom,
   *    self-contained deep-copy.
   * 3. **`try_allocate(alloc, source)`**
   *    (`has_try_allocate_v<T, const T &>`): treats cloning as a new
   *    allocation from `source`.
   * 4. **`try_create(source)`** (`has_try_create_v<T, const T &>`): treats
   *    cloning as a new default-allocator creation from `source`.
   * 5. **Nothrow copy**: standard copy-construction; `T` must be
   *    `std::is_nothrow_copy_constructible_v<T>`.
   */
  template <typename T,
            typename = std::enable_if_t<has_try_clone_allocator_aware_v<T> || has_try_clone_self_contained_v<T> ||
                                        has_try_allocate_v<T, const T &> || has_try_create_v<T, const T &> ||
                                        std::is_copy_constructible_v<T>>>
  static result<T> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND, const T &source) noexcept;

  /**
   * @brief Performs a fallible deep-copy directly into uninitialized
   * storage.
   *
   * 1. **`T::try_clone_at(alloc, storage, source)`**
   *    (`has_try_clone_at_v<T>`): direct construction from `source` into
   *    `storage`.
   * 2. Otherwise, falls back to `try_clone` and move-constructs the result
   *    into `storage`.
   */
  template <typename T,
            typename = std::enable_if_t<(has_try_clone_allocator_aware_v<T> || has_try_clone_self_contained_v<T> ||
                                         has_try_allocate_v<T, const T &> || has_try_create_v<T, const T &> ||
                                         std::is_copy_constructible_v<T>) &&
                                        std::is_nothrow_move_constructible_v<T>>>
  RELOCO_UNSAFE("callers pass uninitialized storage of at least sizeof(T) bytes, aligned for T")
  static result<void> try_clone_at(allocator_ref alloc, T *storage, const T &source) noexcept;
};

template <typename T, typename... Args>
std::enable_if_t<has_try_construct_v<T, Args...> || has_try_allocate_v<T, Args...> || has_try_create_v<T, Args...> ||
                     std::is_constructible_v<T, Args...>,
                 result<void>>
construction_helpers::try_construct(allocator_ref alloc, T *storage, Args &&...args) noexcept { RELOCO_UNSAFE("callers pass uninitialized storage of at least sizeof(T) bytes, aligned for T") {
  // Same-type argument means move/copy; never route it through factory traits.
  if constexpr (sizeof...(Args) == 1 && (std::is_same_v<std::remove_cv_t<std::remove_reference_t<Args>>, T> && ...) &&
                std::is_constructible_v<T, Args...> && !has_try_construct_v<T, Args...>) {
    new (storage) T(std::forward<Args>(args)...);
    return {};
  } else if constexpr (has_try_construct_v<T, Args...>) {
    static_assert(std::is_nothrow_default_constructible_v<T>,
                  "Two-phase construction requires a noexcept default constructor for the shell.");
    new (storage) T();
    auto res = storage->try_construct(std::forward<Args>(args)...);
    if (!res)
      storage->~T();
    return res;
  } // namespace reloco
  else if constexpr (has_try_allocate_v<T, Args...>) {
    auto res = T::try_allocate(alloc, std::forward<Args>(args)...);
    if (!res)
      return reloco::unexpected(res.error());
    static_assert(std::is_nothrow_move_constructible_v<T>, "reloco requires noexcept move-construction.");
    new (storage) T(std::move(*res));
    return {};
  } else if constexpr (has_try_create_v<T, Args...>) {
    auto res = T::try_create(std::forward<Args>(args)...);
    if (!res)
      return reloco::unexpected(res.error());
    static_assert(std::is_nothrow_move_constructible_v<T>, "reloco requires noexcept move-construction.");
    new (storage) T(std::move(*res));
    return {};
  } else if constexpr (sizeof...(Args) == 0 && std::is_member_object_pointer_v<T>) {
    new (storage) T(nullptr); // MSVC makes T() all zero bytes, which is not its null
    return {};
  } else {
#if RELOCO_HAS_EXCEPTIONS
    // Boundary adapter: converts std/user exceptions into reloco::error.
    try {
      if constexpr (detail::takes_allocator_v<T, Args...>) {
        new (storage) T(std::forward<Args>(args)..., alloc);
      } else {
        new (storage) T(std::forward<Args>(args)...);
      }
      return {};
    } catch (std::bad_alloc &) { // std-interop-ok: translate libstdc++'s thrown bad_alloc at the one exception boundary
                                 // into result<>
      return reloco::unexpected(error::allocation_failed);
    } catch (...) { // std-interop-ok: swallow any other constructor exception at the exception boundary into result<>
      return reloco::unexpected(error::unsupported_operation);
    }
#else
    if constexpr (detail::takes_allocator_v<T, Args...>) {
      new (storage) T(std::forward<Args>(args)..., alloc);
    } else {
      new (storage) T(std::forward<Args>(args)...);
    }
    return {};
#endif
  }
}
}

// Detect if construction_helpers::try_construct can be safely called for T and Args...
template <typename T, typename, typename... Args> struct is_try_constructible : std::false_type {};

template <typename T, typename... Args>
struct is_try_constructible<T,
                            std::void_t<decltype(construction_helpers::try_construct(
                                std::declval<allocator_ref>(), std::declval<T *>(), std::declval<Args>()...))>,
                            Args...> : std::true_type {};

template <typename T, typename... Args>
inline constexpr bool is_try_constructible_v = is_try_constructible<T, void, Args...>::value;

template <typename T, typename... Args>
std::enable_if_t<has_try_allocate_v<T, Args...> || has_try_create_v<T, Args...> || has_try_construct_v<T, Args...> ||
                     std::is_constructible_v<T, Args...>,
                 result<T>>
construction_helpers::try_allocate(allocator_ref alloc, Args &&...args) noexcept {
  if constexpr (sizeof...(Args) == 1 && (std::is_same_v<std::remove_cv_t<std::remove_reference_t<Args>>, T> && ...) &&
                std::is_constructible_v<T, Args...> && !has_try_construct_v<T, Args...>) {
    return result<T>(T(std::forward<Args>(args)...));
  } else if constexpr (has_try_allocate_v<T, Args...>) {
    return T::try_allocate(alloc, std::forward<Args>(args)...);
  } else if constexpr (has_try_create_v<T, Args...>) {
    return T::try_create(std::forward<Args>(args)...);
  } else if constexpr (has_try_construct_v<T, Args...>) {
    static_assert(std::is_nothrow_default_constructible_v<T>,
                  "Two-phase construction requires a noexcept default constructor for the shell.");
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "reloco requires noexcept move-construction to return values safely.");
    T shell;
    auto res = shell.try_construct(std::forward<Args>(args)...);
    if (!res)
      return reloco::unexpected(res.error());
    return result<T>(std::move(shell));
  } else {
#if RELOCO_HAS_EXCEPTIONS
    // Boundary adapter: converts std/user exceptions into reloco::error.
    try {
      if constexpr (detail::takes_allocator_v<T, Args...>) {
        return result<T>(T(std::forward<Args>(args)..., alloc));
      } else {
        return result<T>(T(std::forward<Args>(args)...));
      }
    } catch (std::bad_alloc &) { // std-interop-ok: translate libstdc++'s thrown bad_alloc at the one exception boundary
                                 // into result<>
      return reloco::unexpected(error::allocation_failed);
    } catch (...) { // std-interop-ok: swallow any other constructor exception at the exception boundary into result<>
      return reloco::unexpected(error::unsupported_operation);
    }
#else
    if constexpr (detail::takes_allocator_v<T, Args...>) {
      return result<T>(T(std::forward<Args>(args)..., alloc));
    } else {
      return result<T>(T(std::forward<Args>(args)...));
    }
#endif
  }
}

// Detect if construction_helpers::try_allocate can be safely called for T and Args...
template <typename T, typename, typename... Args> struct is_try_allocatable : std::false_type {};

template <typename T, typename... Args>
struct is_try_allocatable<T,
                          std::void_t<decltype(construction_helpers::try_allocate<T>(std::declval<allocator_ref>(),
                                                                                     std::declval<Args>()...))>,
                          Args...> : std::true_type {};

template <typename T, typename... Args>
inline constexpr bool is_try_allocatable_v = is_try_allocatable<T, void, Args...>::value;

template <typename T, typename>
result<T> construction_helpers::try_clone(allocator_ref alloc, const T &source) noexcept {
  if constexpr (has_try_clone_allocator_aware_v<T>) {
    return source.try_clone(alloc);
  } else if constexpr (has_try_clone_self_contained_v<T>) {
    return source.try_clone();
  } else if constexpr (has_try_allocate_v<T, const T &>) {
    return T::try_allocate(alloc, source);
  } else if constexpr (has_try_create_v<T, const T &>) {
    return T::try_create(source);
  } else {
    static_assert(std::is_copy_constructible_v<T>,
                  "reloco::try_clone requires T to be copy constructible or implement a custom clone protocol.");
#if RELOCO_HAS_EXCEPTIONS
    // Boundary adapter: converts std/user exceptions into reloco::error.
    try {
      return result<T>(T(source));
    } catch (std::bad_alloc &) { // std-interop-ok: translate libstdc++'s thrown bad_alloc at the one exception boundary
                                 // into result<>
      return reloco::unexpected(error::allocation_failed);
    } catch (...) { // std-interop-ok: swallow any other constructor exception at the exception boundary into result<>
      return reloco::unexpected(error::unsupported_operation);
    }
#else
    return result<T>(T(source));
#endif
  }
}

// Detect if construction_helpers::try_clone can be safely called for type T
template <typename T, typename = std::void_t<>> struct is_try_cloneable : std::false_type {};

template <typename T>
struct is_try_cloneable<
    T, std::void_t<decltype(construction_helpers::try_clone(std::declval<allocator_ref>(), std::declval<const T &>()))>>
    : std::true_type {};

template <typename T> inline constexpr bool is_try_cloneable_v = is_try_cloneable<T>::value;

template <typename T, typename>
result<void> construction_helpers::try_clone_at(allocator_ref alloc, T *storage, const T &source) noexcept { RELOCO_UNSAFE("callers pass uninitialized storage of at least sizeof(T) bytes, aligned for T") {
  if constexpr (has_try_clone_at_v<T>) {
    return T::try_clone_at(alloc, storage, source);
  } else {
    static_assert(is_try_cloneable_v<T>, "reloco requires cloneability for clone fallbacks.");
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "reloco requires noexcept move-construction for clone fallbacks.");
    auto res = try_clone<T>(alloc, source);
    if (!res)
      return reloco::unexpected(res.error());
#if RELOCO_HAS_EXCEPTIONS
    // Boundary adapter: converts std/user exceptions into reloco::error.
    try {
      new (storage) T(std::move(*res));
      return {};
    } catch (std::bad_alloc &) { // std-interop-ok: translate libstdc++'s thrown bad_alloc at the one exception boundary
                                 // into result<>
      return reloco::unexpected(error::allocation_failed);
    } catch (...) { // std-interop-ok: swallow any other constructor exception at the exception boundary into result<>
      return reloco::unexpected(error::unsupported_operation);
    }
#else
    new (storage) T(std::move(*res));
    return {};
#endif
  }
}
}

// Detect if construction_helpers::try_clone_at can be safely called for type T
template <typename T, typename = std::void_t<>> struct is_try_clone_atable : std::false_type {};

template <typename T>
struct is_try_clone_atable<T, std::void_t<decltype(construction_helpers::try_clone_at(
                                  std::declval<allocator_ref>(), std::declval<T *>(), std::declval<const T &>()))>>
    : std::true_type {};

template <typename T> inline constexpr bool is_try_clone_atable_v = is_try_clone_atable<T>::value;

namespace detail {

/** An empty @p T that takes its memory from @p alloc if it can be told one, such as the container that a caller names
 * for a result. */
template <typename T> [[nodiscard]] T empty_with(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (takes_allocator_v<T>) {
    return T(alloc);
  } else {
    (void)alloc;
    return T();
  }
}

template <typename T, typename From, typename = void> struct has_try_allocate_from : std::false_type {};
template <typename T, typename From>
struct has_try_allocate_from<
    T, From, std::void_t<decltype(T::try_allocate_from(std::declval<allocator_ref>(), std::declval<const From &>()))>>
    : std::true_type {};

/** `T::try_allocate_from(alloc, from)`, or `T::try_create_from(from)` for a container without an allocator. */
template <typename T, typename From>
[[nodiscard]] result<T> copy_with(allocator_ref alloc RELOCO_LIFETIMEBOUND, const From &from) noexcept {
  if constexpr (has_try_allocate_from<T, From>::value) {
    return T::try_allocate_from(alloc, from);
  } else {
    (void)alloc;
    return T::try_create_from(from);
  }
}

} // namespace detail

} // namespace reloco
