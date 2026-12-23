// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file unique_ptr.hpp
 * @brief Move-only, allocator-backed smart pointer with fallible
 * construction.
 *
 * `unique_ptr<T>` owns a single heap allocation of `T`, obtained through a
 * `reloco::allocator_ref` (see `allocator.hpp`) rather than a virtual
 * allocator base: the handle is a cheap, two-word value stored directly by
 * the pointer, not a reference to an externally-owned object.
 *
 * Building the `T` inside that allocation is delegated entirely to
 * `construction_helpers::try_construct` (see `construction_helpers.hpp`),
 * which already resolves the full tiered fallible-construction protocol
 * (`try_construct`/`try_allocate`/`try_create`/plain nothrow construction)
 * for whatever `T` is instantiated with -- `unique_ptr` itself only owns
 * the box allocation around that.
 *
 * The handle is deliberately minimal (pointer + allocator, exact `T` only,
 * freed with `sizeof(T)`). To own a derived object through a base handle, or
 * to adopt an existing block, use `unique_polymorphic_ptr<Base>` (see
 * `unique_polymorphic_ptr.hpp`).
 *
 * Every fallible entry point returns `reloco::result<T>` (see `error.hpp`),
 * the one error type every fallible reloco operation returns. The box
 * allocation itself can only fail with a `reloco::error`; if `T`'s own
 * construction tier fails instead, its `reloco::error` is forwarded as-is
 * (see @ref unique_ptr::try_allocate).
 *
 * `unique_ptr` owns a heap allocation (`allocator_ref::allocate`/
 * `deallocate`, `construction_helpers::try_construct`'s placement-new): raw
 * memory management with no bounds-tracked alternative, exactly like
 * `allocator_ref`'s own operations (see `docs/extending.md`). Those
 * statements sit in narrow `RELOCO_UNSAFE("reason")` blocks, matching
 * `allocator.hpp`/`heap_allocator.hpp`/`array.hpp`; the public API itself is
 * not marked `RELOCO_UNSAFE` except for `unsafe_get()`, and otherwise offers
 * only checked, ownership-safe accessors.
 */

#include "construction_helpers.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

/**
 * @brief Move-only, allocator-backed smart pointer owning a single heap
 * allocation of `T`.
 *
 * Never copyable: use `T`'s own `try_clone`/`try_clone_at` protocol (see
 * `concepts.hpp`) explicitly if a deep copy is needed.
 */
template <typename T> class [[nodiscard]] RELOCO_OWNER unique_ptr {
public:
  /// @brief Marks an owner of its target, for `as_deref` (see `detail::owns_pointee`).
  using reloco_owns_pointee = void;
  RELOCO_BLOCK_RVALUE_ACCESS(T);

  /**
   * @brief Allocates and constructs a `T` using the given allocator,
   * choosing the most efficient construction strategy available for `T`
   * (see `construction_helpers::try_construct`).
   *
   * If the box allocation itself fails, returns that failure directly. If
   * `T`'s own construction tier fails instead, that failure -- already a
   * `reloco::error`, like every fallible reloco operation -- is forwarded
   * as-is.
   */
  template <typename... Args, typename = std::enable_if_t<is_try_constructible_v<T, Args...>>>
  [[nodiscard]] static result<unique_ptr> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                       Args &&...args) noexcept {
    RELOCO_UNSAFE(
        "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
      auto block = alloc.allocate(sizeof(T), alignof(T));
      if (!block)
        return reloco::unexpected(block.error());
      auto *storage = static_cast<T *>(block->ptr);
      auto ctor_res = construction_helpers::try_construct<T>(alloc, storage, std::forward<Args>(args)...);
      if (!ctor_res) {
        alloc.deallocate(block->ptr, block->size);
        return reloco::unexpected(ctor_res.error());
      }
      return unique_ptr(storage, alloc);
    }
  }

  /**
   * @brief Allocates and constructs a `T` using the process-wide default
   * allocator (see `default_allocator()`).
   */
  template <typename... Args, typename = std::enable_if_t<is_try_constructible_v<T, Args...>>>
  [[nodiscard]] static result<unique_ptr> try_create(Args &&...args) noexcept {
    return try_allocate(default_allocator(), std::forward<Args>(args)...);
  }

  constexpr unique_ptr() noexcept = default;
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr unique_ptr(std::nullptr_t) noexcept {}

  unique_ptr(const unique_ptr &) = delete;
  unique_ptr &operator=(const unique_ptr &) = delete;

  constexpr unique_ptr(unique_ptr &&other) noexcept : ptr_(other.ptr_), alloc_(other.alloc_) { other.ptr_ = nullptr; }

  unique_ptr &operator=(unique_ptr &&other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      alloc_ = other.alloc_;
      other.ptr_ = nullptr;
    }
    return *this;
  }

  ~unique_ptr() noexcept { reset(); }

  /** @brief The owned object; shared access to the pointer gives shared access to it (Rust's `&Box<T>`). */
  [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "unique_ptr: dereference of null unique_ptr");
    RELOCO_UNSAFE("ptr_ is not null, checked above; a non-null ptr_ is the object this unique_ptr owns") {
      return *ptr_;
    }
  }

  /** @brief The owned object, mutable through exclusive access to the pointer (Rust's `&mut Box<T>`). */
  [[nodiscard]] T &operator*() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "unique_ptr: dereference of null unique_ptr");
    RELOCO_UNSAFE("ptr_ is not null, checked above; a non-null ptr_ is the object this unique_ptr owns") {
      return *ptr_;
    }
  }

  [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "unique_ptr: access of null unique_ptr");
    return ptr_;
  }

  [[nodiscard]] T *operator->() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "unique_ptr: access of null unique_ptr");
    return ptr_;
  }

  /** @brief Checked access: fails with `error::empty_pointer` instead of asserting. */
  [[nodiscard]] result<const T &> try_get() const & noexcept RELOCO_LIFETIMEBOUND {
    if (!ptr_)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above: the object this unique_ptr owns") { return *ptr_; }
  }
  result<const T &> try_get() const && = delete;

  /** @brief Checked mutable access, through exclusive access to the pointer. */
  [[nodiscard]] result<T &> try_get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    if (!ptr_)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above: the object this unique_ptr owns") { return *ptr_; }
  }
  result<T &> try_get_mut() && = delete;

  /**
   * @brief Moves the object out and frees its block (Rust's `Box::into_inner`, `*boxed`). Fails with
   * `error::empty_pointer` for an empty pointer. `T` must not be polymorphic: moving through a base would slice it.
   */
  [[nodiscard]] result<T> into_inner() && noexcept {
    static_assert(!std::is_polymorphic_v<T>, "unique_ptr::into_inner would slice a polymorphic T");
    if (!ptr_)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above: the object this unique_ptr owns, ended by reset() after the move") {
      T value(std::move(*ptr_));
      reset();
      return value;
    }
  }

  [[nodiscard]] constexpr explicit operator bool() const noexcept { return ptr_ != nullptr; }

  /**
   * @brief Returns the raw pointer without transferring ownership.
   */
  [[nodiscard]] constexpr const T *get() const & noexcept RELOCO_LIFETIMEBOUND { return ptr_; }

  /** @brief The raw pointer, for writing through (Rust's `Box::as_mut_ptr`): exclusive access to the owner. */
  [[nodiscard]] constexpr T *get() & noexcept RELOCO_LIFETIMEBOUND { return ptr_; }

  /**
   * @brief Returns the raw pointer without the always-on null check that
   * `operator*`/`operator->` perform.
   *
   * Explicitly-unsafe tier: only a `RELOCO_DEBUG_ASSERT`, so it is compiled
   * out under `NDEBUG` (unless `RELOCO_DEBUG` is also defined). Use only
   * once non-null has already been established via `operator bool()`.
   *
   * Marked `RELOCO_UNSAFE`: reloco-tidy requires every call site to sit in a
   * `RELOCO_UNSAFE("why it is sound")` block, making the opt-out to the unsafe
   * tier explicit, greppable and justified at each use.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not null") T *unsafe_get() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(ptr_ != nullptr, "unique_ptr: access of null unique_ptr");
    return ptr_;
  }

  /**
   * @brief Destroys and deallocates the owned object, if any, and resets
   * this wrapper to the null state.
   */
  RELOCO_REINITIALIZES void reset() noexcept {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      if (ptr_) {
        ptr_->~T();
        alloc_.deallocate(ptr_, sizeof(T));
        ptr_ = nullptr;
      }
    }
  }

private:
  template <typename> friend class unique_polymorphic_ptr;

  RELOCO_UNSAFE("adopts ptr, as Box::from_raw: callers pass a T constructed in a block from alloc that nothing else "
                "owns")
  constexpr unique_ptr(T *ptr, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : ptr_(ptr), alloc_(alloc) {}

  T *ptr_{nullptr};
  allocator_ref alloc_{};
};

/**
 * @brief `unique_ptr<T>` only holds a `T *` and an `allocator_ref` (itself
 * two words with no self-reference); relocating those bytes to a new
 * address and abandoning the old one never invalidates the pointee, which
 * `unique_ptr` never points back to itself. True regardless of `T` (the
 * pointee is never relocated, only re-pointed-to).
 */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<unique_ptr<T>> : std::true_type {};

} // namespace reloco
