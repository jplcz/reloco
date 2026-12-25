// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file rc.hpp
 * @brief Single-threaded, allocator-backed reference-counted smart pointer,
 * matching Rust's `std::rc::Rc<T>`/`std::rc::Weak<T>`.
 *
 * `rc<T>` is structurally identical to `shared_ptr<T>` (see
 * `shared_ptr.hpp`) -- shared ownership, split object/control-block
 * lifetimes, the same two allocation strategies (separate vs. combined) --
 * except its refcounts are plain `std::size_t` increments/decrements
 * instead of `std::atomic<std::size_t>` operations. That makes `rc<T>`
 * strictly single-threaded (like Rust's `Rc<T>`, which is deliberately
 * `!Send`/`!Sync`) but noticeably cheaper to copy/drop than `shared_ptr<T>`
 * (Rust's `Arc<T>`) when the sharing never crosses a thread boundary.
 *
 * Reaching for `rc<T>` over `shared_ptr<T>` is purely a performance choice:
 * pick `rc<T>` whenever the shared object only ever lives on one thread,
 * and `shared_ptr<T>` the moment it might be handed to another thread.
 * Mixing the two for the same object is not possible (they are unrelated
 * types with independent control blocks).
 *
 * Every fallible entry point returns `reloco::result<T>` (see `error.hpp`).
 *
 * Like `shared_ptr.hpp`, this file keeps its raw operations in narrow
 * `RELOCO_UNSAFE("reason")` blocks: the
 * control blocks placement-new/placement-destroy directly into raw
 * allocator storage, which has no bounds-tracked alternative. The public
 * `rc`/`weak_rc` API itself never exposes a raw pointer or caller-supplied
 * storage and is not marked `RELOCO_UNSAFE`, except for
 * `unsafe_get()`.
 */

#include "construction_helpers.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"
#include "send_sync.hpp"

#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class rc;
template <typename T> class weak_rc;
template <typename T> class enable_rc_from_this;
template <typename T> class rc;

template <typename Tp, typename... Args>
[[nodiscard]] result<rc<Tp>> try_allocate_combined_rc(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                      Args &&...args) noexcept;
template <typename Tp, typename F>
[[nodiscard]] result<rc<Tp>> try_allocate_cyclic_rc(allocator_ref alloc RELOCO_LIFETIMEBOUND, F &&make) noexcept;

namespace detail {

/**
 * @brief Type-erased base for an `rc`/`weak_rc` control block.
 *
 * Splits release into two independent, non-atomic refcounts: `shared_count_`
 * gates the object's lifetime (`destroy_object`), `weak_count_` gates the
 * control block's own storage (`destroy_self`). The block always starts
 * with one implicit weak reference, released once `shared_count_` reaches
 * zero, so the control block never outlives the last owner of either kind.
 * Never touched from more than one thread -- unlike `sp_control_block`,
 * plain (non-atomic) arithmetic is sound here.
 */
struct RELOCO_EXPORT rc_control_block {
  std::size_t shared_count_{1};
  std::size_t weak_count_{1};
  // Weak references held by the object itself (`enable_rc_from_this::weak_this_`); not visible to users, so
  // `weak_count()`/uniqueness checks must not count them.
  std::size_t hidden_weak_{0};

  constexpr rc_control_block() noexcept = default;
  virtual ~rc_control_block() = default;

  rc_control_block(const rc_control_block &) = delete;
  rc_control_block &operator=(const rc_control_block &) = delete;

  virtual void destroy_object() noexcept = 0;
  virtual void destroy_self() noexcept = 0;
  [[nodiscard]] virtual allocator_ref allocator() const noexcept = 0;

  /// Number of user-visible `weak_rc`s (excludes the implicit block reference and the object's own observer).
  [[nodiscard]] std::size_t user_weak_count() const noexcept { return weak_count_ - 1 - hidden_weak_; }

  void release_shared() noexcept {
    RELOCO_BEGIN_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE;
    if (--shared_count_ == 0) {
      destroy_object();
      release_weak();
    }
    RELOCO_END_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE;
  }

  void release_weak() noexcept {
    // Same GCC false positive as release_shared(): the control block is
    // placement-constructed into allocator memory, and GCC 16 cannot see
    // that weak_count_ was initialized when this is inlined elsewhere.
    RELOCO_BEGIN_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE;
    if (--weak_count_ == 0)
      destroy_self();
    RELOCO_END_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE;
  }

  bool try_add_shared() noexcept {
    if (shared_count_ == 0)
      return false;
    ++shared_count_;
    return true;
  }
};

// Object and control block live in two separate allocator blocks: the
// object's storage is freed as soon as the last `rc` releases it,
// independently of any surviving `weak_rc`.
// Control blocks reference their object/allocator by design.
template <typename T> struct rc_control_block_separate final : rc_control_block {
  T *ptr_;
  allocator_ref alloc_;

  rc_control_block_separate(T *ptr, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : ptr_(ptr), alloc_(alloc) {}

  void destroy_object() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      ptr_->~T();
      alloc_.deallocate(ptr_, sizeof(T));
    }
  }

  [[nodiscard]] allocator_ref allocator() const noexcept override { return alloc_; }

  void destroy_self() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      allocator_ref alloc = alloc_;
      this->~rc_control_block_separate();
      alloc.deallocate(this, sizeof(*this));
    }
  }
};

// Object storage is embedded directly in the control block: a single
// allocation, but the whole block (object bytes included) stays alive until
// the last `weak_rc` also releases it.
// Control blocks reference their object/allocator by design.
template <typename T> struct rc_control_block_combined final : rc_control_block {
  // Raw aligned storage for in-place construction of T.
  RELOCO_UNSAFE("raw storage for the shared value, alive while the strong count is not zero")
  alignas(T) std::byte storage_[sizeof(T)];
  allocator_ref alloc_;

  // ReSharper disable once CppPossiblyUninitializedMember
  explicit rc_control_block_combined(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : alloc_(alloc) {} // NOLINT(*-pro-type-member-init)

  // Aliasing/in-place storage cast required by the control-block design.
  T *object() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("storage_ is sized and aligned for a T; callers use the pointer only while the strong count keeps "
                  "the T alive") {
      return reinterpret_cast<T *>(static_cast<void *>(storage_));
    }
  }

  void destroy_object() noexcept override {
    RELOCO_UNSAFE("release_shared calls this once, when the strong count reaches zero: the T the make function "
                  "constructed is still alive") {
      object()->~T();
    }
  }

  [[nodiscard]] allocator_ref allocator() const noexcept override { return alloc_; }

  void destroy_self() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      const allocator_ref alloc = alloc_;
      this->~rc_control_block_combined();
      alloc.deallocate(this, sizeof(*this));
    }
  }
};

struct RELOCO_EXPORT enable_rc_from_this_base {};

} // namespace detail

/**
 * @brief Single-threaded, reference-counted, allocator-backed smart
 * pointer. Matches Rust's `std::rc::Rc<T>`.
 *
 * Copyable (increments the shared refcount) and movable. Construct via
 * `try_allocate_rc`/`try_create_rc` (separate control block) or
 * `try_allocate_combined_rc`/`try_create_combined_rc` (single allocation,
 * recommended default) rather than directly.
 */
template <typename T> class RELOCO_OWNER RELOCO_SHARED_OWNER rc : private detail::requires_explicit_send_sync {
public:
  /// @brief Marks an owner of its target, for `as_deref` (see `detail::owns_pointee`).
  using reloco_owns_pointee = void;
  RELOCO_BLOCK_RVALUE_ACCESS(T);

  constexpr rc() noexcept = default;
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr rc(std::nullptr_t) noexcept {}

  rc(const rc &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE(
        "block_ is null or the live control block other holds a strong count in, and other outlives this call") {
      if (block_ != nullptr)
        ++block_->shared_count_;
    }
  }

  /** @brief Converting copy from a compatible `rc<U>`. */
  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  rc(const rc<U> &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE(
        "block_ is null or the live control block other holds a strong count in, and other outlives this call") {
      if (block_ != nullptr)
        ++block_->shared_count_;
    }
  }

  /** @brief Aliasing constructor: shares ownership with `other` but points
   * at `ptr` instead (used by the `*_pointer_cast` helpers below). */
  template <typename U>
  RELOCO_UNSAFE("callers pass null or a pointer into the object other owns")
  inline rc(const rc<U> &other, T *ptr) noexcept : ptr_(ptr), block_(other.block_) {
    RELOCO_UNSAFE("callers pass null or a pointer into the object other owns") {
      if (block_ != nullptr)
        ++block_->shared_count_;
    }
  }

  constexpr rc(rc &&other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    other.ptr_ = nullptr;
    other.block_ = nullptr;
  }

  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr rc(rc<U> &&other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    other.ptr_ = nullptr;
    other.block_ = nullptr;
  }

  ~rc() {
    RELOCO_UNSAFE("block_ is null or the control block this rc holds a strong count in, released here once") {
      if (block_ != nullptr)
        block_->release_shared();
    }
  }

  rc &operator=(const rc &other) noexcept {
    if (this != &other) {
      rc(other).swap(*this);
    }
    return *this;
  }

  rc &operator=(rc &&other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      block_ = other.block_;
      other.ptr_ = nullptr;
      other.block_ = nullptr;
    }
    return *this;
  }

  void swap(rc &other) noexcept {
    std::swap(ptr_, other.ptr_);
    std::swap(block_, other.block_);
  }

  /** @brief The shared object, read-only (Rust's `Rc` derefs to `&T`): change it through a cell, a lock or an
   * atomic inside it, or through `try_get_mut` while this is its only owner. */
  [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "rc: dereference of null rc");
    RELOCO_UNSAFE("ptr_ is not null, checked above; a non-null ptr_ points into the object block_ keeps alive while "
                  "this rc exists") {
      return *ptr_;
    }
  }

  [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "rc: access of null rc");
    return ptr_;
  }

  [[nodiscard]] constexpr explicit operator bool() const noexcept { return ptr_ != nullptr; }

  /**
   * @brief Returns the raw pointer without transferring ownership.
   */
  [[nodiscard]] constexpr const T *get() const & noexcept RELOCO_LIFETIMEBOUND { return ptr_; }

  /**
   * @brief Returns the raw pointer without the always-on null check that
   * `operator*`/`operator->` perform.
   *
   * Explicitly-unsafe tier: only a `RELOCO_DEBUG_ASSERT`, compiled out under
   * `NDEBUG` (unless `RELOCO_DEBUG` is also defined). Use only once
   * non-null has already been established via `operator bool()`.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not null") T *unsafe_get() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_DEBUG_ASSERT(ptr_ != nullptr, "rc: access of null rc");
    return ptr_;
  }

  /**
   * @brief Checked pointer access: fails with `error::empty_pointer` instead
   * of asserting.
   */
  [[nodiscard]] result<const T &> try_get() const & noexcept RELOCO_LIFETIMEBOUND {
    if (!ptr_)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above: the object this owner keeps alive") { return *ptr_; }
  }
  result<const T &> try_get() const && = delete;

  /** @brief Number of `rc`s (including this one) sharing ownership, or `0`
   * for an empty pointer. */
  [[nodiscard]] std::size_t use_count() const noexcept {
    // The control block is placement-constructed into allocator memory;
    // GCC 16 loses track of that initialization after inlining into callers
    // and wrongly reports shared_count_ as uninitialized.
    RELOCO_BEGIN_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE;
    RELOCO_UNSAFE("block_ is null or a control block this rc keeps alive") {
      return block_ != nullptr ? block_->shared_count_ : 0;
    }
    RELOCO_END_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE;
  }

  /** @brief Rust `Rc::strong_count`: same as `use_count()`. */
  [[nodiscard]] std::size_t strong_count() const noexcept { return use_count(); }

  /** @brief Rust `Rc::weak_count`: number of `weak_rc`s observing this object (`0` for an empty pointer). */
  [[nodiscard]] std::size_t weak_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this rc keeps alive") {
      return block_ != nullptr ? block_->user_weak_count() : 0;
    }
  }

  /** @brief `true` if this is the only `rc` and no `weak_rc` observes the object. */
  [[nodiscard]] bool is_unique() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this rc keeps alive") {
      return block_ != nullptr && block_->shared_count_ == 1 && block_->user_weak_count() == 0;
    }
  }

  /**
   * @brief Rust `Rc::get_mut`: mutable access, only while no other `rc` or `weak_rc` could observe the object.
   *
   * Fails with `error::empty_pointer` for an empty pointer and `error::invalid_state` when the object is shared.
   */
  [[nodiscard]] result<T &> try_get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    if (!is_unique())
      return reloco::unexpected(error::invalid_state);
    RELOCO_UNSAFE("ptr_ is not null and no other rc or weak_rc can reach the object, checked above") { return *ptr_; }
  }
  result<T &> try_get_mut() && = delete;

  /**
   * @brief Rust `Rc::make_mut`: clone-on-write. Returns mutable access to an object nobody else can observe,
   * copying it into a fresh allocation first if the object is shared.
   *
   * - unique (no other `rc`, no `weak_rc`): returns the existing object, no allocation;
   * - other `rc`s exist: copy-constructs the object into a new block (this `rc` moves to it; the others keep the
   *   original);
   * - only `weak_rc`s exist: moves the object into a new block, so the weak observers expire instead of seeing a
   *   mutated object.
   *
   * Fails with `error::empty_pointer` for an empty pointer, or with the allocator's/constructor's error; on failure
   * this `rc` is unchanged. `T` must be copy-constructible and non-polymorphic (copying through a base `rc` would
   * slice the derived object).
   */
  [[nodiscard]] result<T &> try_make_mut() & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(std::is_copy_constructible_v<T>, "rc::try_make_mut requires a copy-constructible T");
    static_assert(!std::is_polymorphic_v<T>, "rc::try_make_mut would slice a polymorphic T");
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above, so block_ is the live control block of its object") {
      if (is_unique())
        return *ptr_;
      const allocator_ref alloc = block_->allocator();
      result<rc<T>> fresh = block_->shared_count_ == 1 ? try_allocate_combined_rc<T>(alloc, std::move(*ptr_))
                                                       : try_allocate_combined_rc<T>(alloc, std::as_const(*ptr_));
      if (!fresh)
        return reloco::unexpected(fresh.error());
      *this = std::move(fresh.value());
      return *ptr_;
    }
  }
  result<T &> try_make_mut() && = delete;

  /**
   * @brief Rust `Rc::try_unwrap`: moves the object out if this is the only `rc` (any `weak_rc`s expire).
   *
   * Fails with `error::empty_pointer`, or `error::invalid_state` if other `rc`s exist; this `rc` is unchanged on
   * failure and empty on success.
   */
  [[nodiscard]] result<T> try_unwrap() & noexcept {
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above, so block_ is the live control block of its object") {
      if (block_->shared_count_ != 1)
        return reloco::unexpected(error::invalid_state);
      T value(std::move(*ptr_));
      reset();
      return value;
    }
  }

  /**
   * @brief Rust `Rc::into_inner`: moves the object out if this is the only `rc`, else just drops this one. Always
   * consumes this `rc`; fails with `error::empty_pointer`, or `error::invalid_state` when other `rc`s remain.
   */
  [[nodiscard]] result<T> into_inner() && noexcept {
    result<T> taken = try_unwrap();
    if (!taken)
      reset();
    return taken;
  }

  /**
   * @brief Rust `Rc::unwrap_or_clone`: moves the object out if this is the only `rc`, otherwise copies it. Always
   * consumes this `rc`. Fails only with `error::empty_pointer`.
   */
  [[nodiscard]] result<T> unwrap_or_clone() && noexcept {
    static_assert(std::is_copy_constructible_v<T>, "rc::unwrap_or_clone requires a copy-constructible T");
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above, so block_ is the live control block of its object") {
      if (block_->shared_count_ == 1) {

        T value(std::move(*ptr_));
        reset();
        return value;
      }
      T value(std::as_const(*ptr_));
      reset();
      return value;
    }
  }

  /** @brief Releases ownership, destroying the object if this was the last
   * owner, and resets this pointer to the null state. */
  RELOCO_REINITIALIZES void reset() noexcept {
    if (block_ != nullptr) {
      RELOCO_UNSAFE(
          "block_ is not null, checked above: the control block this rc holds a strong count in, released here once") {
        block_->release_shared();
      }
      block_ = nullptr;
      ptr_ = nullptr;
    }
  }

  template <typename U> bool owner_before(const rc<U> &other) const noexcept { return block_ < other.block_; }

  template <typename U> bool owner_before(const weak_rc<U> &other) const noexcept { return block_ < other.block_; }

private:
  RELOCO_UNSAFE("adopts one strong count of block: callers took it, and ptr is the object block manages")
  constexpr rc(detail::rc_control_block *block RELOCO_LIFETIMEBOUND, T *ptr) noexcept : ptr_(ptr), block_(block) {}

  T *ptr_{nullptr};
  detail::rc_control_block *block_{nullptr};

  template <typename U> friend class rc;
  template <typename U> friend class weak_rc;
  template <typename U> friend class enable_rc_from_this;

  template <typename Tp, typename... Args>
  friend result<rc<Tp>> try_allocate_rc(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename... Args>
  friend result<rc<Tp>> try_allocate_combined_rc(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename F>
  friend result<rc<Tp>> try_allocate_cyclic_rc(allocator_ref alloc, F &&make) noexcept;
};

template <typename T> void swap(rc<T> &lhs, rc<T> &rhs) noexcept { lhs.swap(rhs); }

template <typename T> [[nodiscard]] bool operator==(const rc<T> &lhs, std::nullptr_t) noexcept {
  return lhs.get() == nullptr;
}

template <typename T> [[nodiscard]] bool operator==(std::nullptr_t, const rc<T> &rhs) noexcept {
  return rhs.get() == nullptr;
}

template <typename T> [[nodiscard]] bool operator!=(const rc<T> &lhs, std::nullptr_t) noexcept {
  return lhs.get() != nullptr;
}

template <typename T> [[nodiscard]] bool operator!=(std::nullptr_t, const rc<T> &rhs) noexcept {
  return rhs.get() != nullptr;
}

template <typename T, typename U> [[nodiscard]] bool operator==(const rc<T> &lhs, const rc<U> &rhs) noexcept {
  return lhs.get() == rhs.get();
}

template <typename T, typename U> [[nodiscard]] bool operator!=(const rc<T> &lhs, const rc<U> &rhs) noexcept {
  return lhs.get() != rhs.get();
}

template <typename T, typename U> [[nodiscard]] bool operator<(const rc<T> &lhs, const rc<U> &rhs) noexcept {
  return lhs.get() < rhs.get();
}

/**
 * @brief Non-owning observer of an object managed by `rc`. Matches Rust's
 * `std::rc::Weak<T>`.
 *
 * Does not keep the object alive; call `lock()` to obtain an `rc` (or
 * `error::pointer_expired` if the object is already gone).
 */
template <typename T> class RELOCO_OWNER RELOCO_SHARED_OWNER weak_rc : private detail::requires_explicit_send_sync {
public:
  constexpr weak_rc() noexcept = default;

  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  weak_rc(const rc<T> &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE(
        "block_ is null or the live control block other holds a strong count in, and other outlives this call") {
      if (block_ != nullptr)
        ++block_->weak_count_;
    }
  }

  weak_rc(const weak_rc &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE("block_ is null or the control block other holds a weak count in, and other outlives this call") {
      if (block_ != nullptr)
        ++block_->weak_count_;
    }
  }

  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  weak_rc(const weak_rc<U> &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE("block_ is null or the control block other holds a weak count in, and other outlives this call") {
      if (block_ != nullptr)
        ++block_->weak_count_;
    }
  }

  constexpr weak_rc(weak_rc &&other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    other.ptr_ = nullptr;
    other.block_ = nullptr;
  }

  ~weak_rc() {
    RELOCO_UNSAFE("block_ is null or the control block this weak_rc holds a weak count in, released here once") {
      if (block_ != nullptr)
        block_->release_weak();
    }
  }

  weak_rc &operator=(const weak_rc &other) noexcept {
    if (this != &other) {
      weak_rc(other).swap(*this);
    }
    return *this;
  }

  weak_rc &operator=(const rc<T> &other) & noexcept {
    weak_rc(other).swap(*this);
    return *this;
  }

  weak_rc &operator=(weak_rc &&other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      block_ = other.block_;
      other.ptr_ = nullptr;
      other.block_ = nullptr;
    }
    return *this;
  }

  void swap(weak_rc &other) noexcept {
    std::swap(ptr_, other.ptr_);
    std::swap(block_, other.block_);
  }

  /** @brief `true` once the last `rc` has released the object (or this
   * observer was never bound to one). */
  [[nodiscard]] bool expired() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this weak_rc's weak count keeps allocated") {
      return block_ == nullptr || block_->shared_count_ == 0;
    }
  }

  /** @brief Attempts to promote this observer to an `rc`, failing with
   * `error::pointer_expired` if the object is already gone. */
  [[nodiscard]] result<rc<T>> lock() const noexcept {
    if (block_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("block_ is not null, checked above: a control block this weak_rc's weak count keeps allocated") {
      if (!block_->try_add_shared())
        return reloco::unexpected(error::pointer_expired);
    }
    RELOCO_UNSAFE("the strong count was taken just above; ptr_ is the object block_ manages") {
      return rc<T>(block_, ptr_);
    }
  }

  /** @brief Rust `Weak::upgrade`: same as `lock()`. */
  [[nodiscard]] result<rc<T>> upgrade() const noexcept { return lock(); }

  [[nodiscard]] std::size_t use_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this weak_rc's weak count keeps allocated") {
      return block_ != nullptr ? block_->shared_count_ : 0;
    }
  }

  /** @brief Rust `Weak::strong_count`: same as `use_count()`. */
  [[nodiscard]] std::size_t strong_count() const noexcept { return use_count(); }

  /** @brief Rust `Weak::weak_count`: number of `weak_rc`s observing the object, or `0` once it has expired. */
  [[nodiscard]] std::size_t weak_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this weak_rc's weak count keeps allocated") {
      return block_ != nullptr && block_->shared_count_ != 0 ? block_->user_weak_count() : 0;
    }
  }

  /** @brief Rust `Weak::ptr_eq`: both observe the same object. */
  template <typename U> [[nodiscard]] bool ptr_eq(const weak_rc<U> &other) const noexcept {
    return block_ == other.block_ && ptr_ == other.ptr_;
  }

  RELOCO_REINITIALIZES void reset() noexcept {
    if (block_ != nullptr) {
      RELOCO_UNSAFE("block_ is not null, checked above: the control block this weak_rc holds a weak count in, released "
                    "here once") {
        block_->release_weak();
      }
      block_ = nullptr;
      ptr_ = nullptr;
    }
  }

  template <typename U> bool owner_before(const weak_rc<U> &other) const noexcept { return block_ < other.block_; }

  template <typename U> bool owner_before(const rc<U> &other) const noexcept { return block_ < other.block_; }

private:
  T *ptr_{nullptr};
  detail::rc_control_block *block_{nullptr};

  template <typename U> friend class weak_rc;
  template <typename U> friend class rc;
  template <typename U> friend class enable_rc_from_this;

  template <typename Tp, typename... Args>
  friend result<rc<Tp>> try_allocate_rc(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename... Args>
  friend result<rc<Tp>> try_allocate_combined_rc(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename F>
  friend result<rc<Tp>> try_allocate_cyclic_rc(allocator_ref alloc, F &&make) noexcept;
};

template <typename T> void swap(weak_rc<T> &lhs, weak_rc<T> &rhs) noexcept { lhs.swap(rhs); }

/**
 * @brief Lets a type obtain an `rc<T>` to itself from within one of its own
 * member functions, without storing an `rc` and creating a reference
 * cycle. Matches Rust's (external-crate) `Rc`-flavored `shared_from_this`
 * idiom, mirroring `enable_shared_from_this<T>`.
 *
 * `T` must publicly derive from `enable_rc_from_this<T>` and must only ever
 * be owned by `rc<T>` obtained through
 * `try_allocate_rc`/`try_create_rc`/`try_allocate_combined_rc`/
 * `try_create_combined_rc` -- those entry points populate the internal
 * `weak_rc` this relies on; calling `rc_from_this()` before that (e.g. from
 * the constructor) or on an object not owned by any `rc` fails with
 * `error::pointer_expired`/`error::empty_pointer` rather than invoking
 * undefined behavior.
 */
template <typename T> class enable_rc_from_this : detail::enable_rc_from_this_base {
public:
  [[nodiscard]] result<rc<T>> rc_from_this() const noexcept { return weak_this_.lock(); }

  [[nodiscard]] weak_rc<T> weak_from_this() const noexcept { return weak_this_; }

protected:
  constexpr enable_rc_from_this() noexcept = default;
  constexpr enable_rc_from_this(const enable_rc_from_this &) noexcept {}
  enable_rc_from_this &operator=(const enable_rc_from_this &) noexcept { return *this; }
  enable_rc_from_this(enable_rc_from_this &&) noexcept {}
  enable_rc_from_this &operator=(enable_rc_from_this &&) noexcept { return *this; }
  ~enable_rc_from_this() = default;

private:
  // set once by rc construction (enable_rc_from_this protocol) on a const-qualified object.
  RELOCO_UNSAFE("set once, by the rc that takes ownership of the object, before any other reference to it exists")
  mutable weak_rc<T> weak_this_;

  template <typename Tp, typename... Args>
  friend result<rc<Tp>> try_allocate_rc(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename... Args>
  friend result<rc<Tp>> try_allocate_combined_rc(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename F>
  friend result<rc<Tp>> try_allocate_cyclic_rc(allocator_ref alloc, F &&make) noexcept;
};

/**
 * @brief Allocates the object and the control block separately, using
 * `alloc` explicitly.
 *
 * Prefer @ref try_allocate_combined_rc unless you specifically need the
 * object's storage released as soon as the last `rc` (not `weak_rc`)
 * releases it.
 */
template <typename T, typename... Args>
[[nodiscard]] result<rc<T>> try_allocate_rc(allocator_ref alloc RELOCO_LIFETIMEBOUND, Args &&...args) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    auto object_block = alloc.allocate(sizeof(T), alignof(T));
    if (!object_block)
      return reloco::unexpected(object_block.error());
    auto *raw_ptr = static_cast<T *>(object_block->ptr);

    auto ctor_res = construction_helpers::try_construct<T>(alloc, raw_ptr, std::forward<Args>(args)...);
    if (!ctor_res) {
      alloc.deallocate(object_block->ptr, object_block->size);
      return reloco::unexpected(ctor_res.error());
    }

    using control_block_t = detail::rc_control_block_separate<T>;
    auto cb_block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!cb_block) {
      raw_ptr->~T();
      alloc.deallocate(object_block->ptr, object_block->size);
      return reloco::unexpected(cb_block.error());
    }
    auto *cb = new (cb_block->ptr) control_block_t(raw_ptr, alloc);

    if constexpr (std::is_base_of_v<detail::enable_rc_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      ++cb->weak_count_;
      cb->hidden_weak_ = 1;
    }

    return rc<T>(cb, raw_ptr);
  }
}

/**
 * @brief Allocates the object and its control block in a single allocation,
 * like `try_allocate_combined_shared`. Recommended default.
 */
template <typename T, typename... Args>
[[nodiscard]] result<rc<T>> try_allocate_combined_rc(allocator_ref alloc, Args &&...args) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    using control_block_t = detail::rc_control_block_combined<T>;

    auto block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!block)
      return reloco::unexpected(block.error());

    auto *cb = new (block->ptr) control_block_t(alloc);
    T *raw_ptr = cb->object();

    auto ctor_res = construction_helpers::try_construct<T>(alloc, raw_ptr, std::forward<Args>(args)...);
    if (!ctor_res) {
      allocator_ref alloc_copy = alloc;
      cb->~control_block_t();
      alloc_copy.deallocate(block->ptr, block->size);
      return reloco::unexpected(ctor_res.error());
    }

    if constexpr (std::is_base_of_v<detail::enable_rc_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      ++cb->weak_count_;
      cb->hidden_weak_ = 1;
    }

    return rc<T>(cb, raw_ptr);
  }
}

/**
 * @brief Rust `Rc::new_cyclic`: builds an object that needs a `weak_rc` to itself (e.g. a node that hands a
 * back-pointer to its children) in a single allocation.
 *
 * @p make is called as `make(const weak_rc<T> &self)` and must return the `T` to store (it is constructed in
 * place; no move). While `make` runs the object does not exist yet, so `self.lock()` fails with
 * `error::pointer_expired`; copy `self` into the object to keep the back-pointer.
 */
template <typename T, typename F>
[[nodiscard]] result<rc<T>> try_allocate_cyclic_rc(allocator_ref alloc, F &&make) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    using control_block_t = detail::rc_control_block_combined<T>;
    static_assert(std::is_same_v<std::invoke_result_t<F &, const weak_rc<T> &>, T>,
                  "try_allocate_cyclic_rc: the callable must return T by value");

    auto block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!block)
      return reloco::unexpected(block.error());

    auto *cb = new (block->ptr) control_block_t(alloc);
    T *raw_ptr = cb->object();
    // No owner exists until the object is built: upgrading the weak handle must fail meanwhile.
    cb->shared_count_ = 0;
    {
      weak_rc<T> self;
      self.ptr_ = raw_ptr;
      self.block_ = cb;
      ++cb->weak_count_;
      new (static_cast<void *>(raw_ptr)) T(make(std::as_const(self)));
    }
    cb->shared_count_ = 1;

    if constexpr (std::is_base_of_v<detail::enable_rc_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      ++cb->weak_count_;
      cb->hidden_weak_ = 1;
    }

    return rc<T>(cb, raw_ptr);
  }
}

/** @brief `try_allocate_cyclic_rc` using the process-wide default allocator. */
template <typename T, typename F> [[nodiscard]] result<rc<T>> try_create_cyclic_rc(F &&make) noexcept {
  return try_allocate_cyclic_rc<T>(default_allocator(), std::forward<F>(make));
}

/** @brief Rust `Rc::downgrade`: a `weak_rc` observing the same object. */
template <typename T> [[nodiscard]] weak_rc<T> downgrade(const rc<T> &r) noexcept { return weak_rc<T>(r); }

/** @brief Rust `Rc::ptr_eq`: both `rc`s point at the same object (the same as `operator==`, which compares pointers).
 */
template <typename T, typename U> [[nodiscard]] bool ptr_eq(const rc<T> &a, const rc<U> &b) noexcept {
  return a.get() == b.get();
}

/**
 * @brief `try_allocate_rc` using the process-wide default allocator (see
 * `default_allocator()`).
 */
template <typename T, typename... Args> [[nodiscard]] result<rc<T>> try_create_rc(Args &&...args) noexcept {
  return try_allocate_rc<T>(default_allocator(), std::forward<Args>(args)...);
}

/**
 * @brief `try_allocate_combined_rc` using the process-wide default
 * allocator (see `default_allocator()`). Recommended default entry point.
 */
template <typename T, typename... Args> [[nodiscard]] result<rc<T>> try_create_combined_rc(Args &&...args) noexcept {
  return try_allocate_combined_rc<T>(default_allocator(), std::forward<Args>(args)...);
}

template <typename T, typename U>
RELOCO_UNSAFE("callers ensure other is empty or owns an object that is a T (a downcast is not checked)")
rc<T> static_pointer_cast(const rc<U> &other) noexcept {
  RELOCO_UNSAFE("the pointer other holds, whose constness is the shared-deref rule, not the object's") {
    return rc<T>(other, static_cast<T *>(const_cast<U *>(other.get())));
  }
}

template <typename T, typename U> rc<T> dynamic_pointer_cast(const rc<U> &other) noexcept {
  // Explicit dynamic_pointer_cast, the caller asked for it.
  if (auto *ptr = dynamic_cast<const T *>(other.get()))
    RELOCO_UNSAFE("ptr is the T dynamic_cast found inside the object other owns") { return rc<T>(other, ptr); }
  return rc<T>();
}

template <typename T, typename U>
RELOCO_UNSAFE("callers ensure the object was not created const and no one reads it as const while it is changed")
rc<T> const_pointer_cast(const rc<U> &other) noexcept {
  RELOCO_UNSAFE("callers ensure the object was not created const and no one reads it as const while it is changed") {
    return rc<T>(other, const_cast<T *>(static_cast<const T *>(other.get())));
  }
}

template <typename T, typename U>
RELOCO_UNSAFE("callers ensure the object other owns may be accessed as a T")
rc<T> reinterpret_pointer_cast(const rc<U> &other) noexcept {
  // Aliasing/in-place storage cast required by the control-block design.
  return rc<T>(other, reinterpret_cast<T *>(other.get()));
}

/**
 * @brief `rc<T>` only holds a `T *` and a control-block pointer (itself
 * never self-referential): relocating those two words to a new address and
 * abandoning the old one never invalidates the pointee or the control
 * block. True regardless of `T`.
 */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<rc<T>> : std::true_type {};

/** @brief Same rationale as `is_trivially_relocatable<rc<T>>`: `weak_rc<T>`
 * only holds a `T *` and a control-block pointer. */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<weak_rc<T>> : std::true_type {};

/**
 * @brief `rc<T>`'s refcount is a plain, non-atomic `std::size_t`,
 * matching Rust's `Rc<T>` -- never `Send`, regardless of `T`: even
 * transferring a single handle to another thread is unsound while a
 * clone might still be dropped concurrently from the original thread.
 */
template <typename T> struct is_send<rc<T>> : std::false_type {};

/** @brief Same rationale as `is_send<rc<T>>`, and for the same reason
 * never `Sync` either: sharing `&rc<T>` across threads still exposes the
 * same non-atomic refcount to concurrent clone/drop. */
template <typename T> struct is_sync<rc<T>> : std::false_type {};

/** @brief `weak_rc<T>` shares `rc<T>`'s non-atomic control block, so it is
 * never `Send` either, matching Rust's `Weak<T>`. */
template <typename T> struct is_send<weak_rc<T>> : std::false_type {};

/** @brief Same rationale as `is_send<weak_rc<T>>`. */
template <typename T> struct is_sync<weak_rc<T>> : std::false_type {};

} // namespace reloco

namespace std {

template <typename T> struct hash<reloco::rc<T>> {
  std::size_t operator()(const reloco::rc<T> &p) const noexcept { return hash<const T *>{}(p.get()); }
};

} // namespace std
