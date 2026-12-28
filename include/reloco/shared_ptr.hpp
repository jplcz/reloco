// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file shared_ptr.hpp
 * @brief Reference-counted, allocator-backed smart pointer with fallible
 * construction.
 *
 * `shared_ptr<T>` is reloco's shared-ownership counterpart to `unique_ptr<T>`
 * (see `unique_ptr.hpp`): multiple `shared_ptr<T>` instances may jointly own
 * the same `T`, which is destroyed once the last one releases it, and
 * `weak_ptr<T>` observers may outlive the object without extending its
 * lifetime.
 *
 * Ownership is split across two independently-refcounted lifetimes, exactly
 * like `std::shared_ptr`/`std::weak_ptr`: the *object* is destroyed once the
 * last `shared_ptr` releases it, while the *control block* (refcounts plus
 * enough bookkeeping to release the object's storage) survives until the
 * last `weak_ptr` also releases it. Two allocation strategies are offered,
 * mirroring `std::allocate_shared` vs. a hand-rolled `unique_ptr` plus a
 * separate control block:
 *
 * - @ref try_allocate_combined_shared / @ref try_create_combined_shared:
 *   one allocation holds both the object and the control block (like
 *   `std::make_shared`). Cheaper (a single allocate/deallocate pair) but
 *   keeps the object's storage alive for as long as *any* `weak_ptr`
 *   survives, even after every `shared_ptr` has released it.
 * - @ref try_allocate_shared / @ref try_create_shared: the object and the
 *   control block are allocated separately, so the object's storage is
 *   freed as soon as the last `shared_ptr` releases it; only the small
 *   control block itself waits on outstanding `weak_ptr`s.
 *
 * - @ref try_adopt_shared / @ref try_allocate_shared_with_deleter: custom
 *   deleters. Adoption wraps an object allocated elsewhere (the deleter is
 *   its only cleanup); the second form runs the deleter as a finalizer
 *   before the object is destroyed and freed.
 *
 * Building the `T` inside either layout is delegated to
 * `construction_helpers::try_construct` (see `construction_helpers.hpp`),
 * exactly like `unique_ptr::try_allocate`, so the same tiered
 * `try_construct`/`try_allocate`/`try_create`/plain-nothrow protocol applies.
 *
 * Every fallible entry point returns `reloco::result<T>` (see `error.hpp`).
 *
 * Like `allocator.hpp`/`unique_ptr.hpp`, this file keeps its raw operations
 * in narrow `RELOCO_UNSAFE("reason")` blocks: the control blocks placement-new/
 * placement-destroy directly into raw allocator storage, which has no
 * bounds-tracked alternative. The public `shared_ptr`/`weak_ptr` API itself
 * never exposes a raw pointer or caller-supplied storage and is not marked
 * `RELOCO_UNSAFE`, except for `unsafe_get()`, `unsafe_release()` and
 * `unsafe_adopt()`.
 */

#include "construction_helpers.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "lifetime.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"
#include "send_sync.hpp"
#include "shared_ref.h"
#include "sync_atomic.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class shared_ptr;
template <typename T> class weak_ptr;
template <typename T> class enable_shared_from_this;
template <typename Tp, typename... Args>
[[nodiscard]] result<shared_ptr<Tp>> try_allocate_combined_shared(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                  Args &&...args) noexcept;
template <typename Tp, typename F>
[[nodiscard]] result<shared_ptr<Tp>> try_allocate_cyclic_shared(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                F &&make) noexcept;

namespace detail {

/**
 * @brief Type-erased base for a `shared_ptr`/`weak_ptr` control block.
 *
 * Splits release into two independent atomic refcounts: `shared_count_`
 * gates the object's lifetime (`destroy_object`), `weak_count_` gates the
 * control block's own storage (`destroy_self`). The block always starts
 * with one implicit weak reference, released once `shared_count_` reaches
 * zero, so the control block never outlives the last owner of either kind.
 */
struct RELOCO_EXPORT sp_control_block {
  sync_atomic<std::size_t> shared_count_{1};
  sync_atomic<std::size_t> weak_count_{1};
  /** Weak references owned by the object itself (`enable_shared_from_this`), excluded from `weak_count()`. */
  std::size_t hidden_weak_{0};

  sp_control_block() noexcept = default;
  virtual ~sp_control_block() = default;

  sp_control_block(const sp_control_block &) = delete;
  sp_control_block &operator=(const sp_control_block &) = delete;

  virtual void destroy_object() noexcept = 0;
  virtual void destroy_self() noexcept = 0;
  /// The allocator the block came from: a copy made on write (`try_make_mut`) is allocated from it too.
  /// It borrows the allocator context, which outlives the block, not the block (Rust: `AllocatorRef<'alloc>`).
  RELOCO_LT_RETURN(alloc) [[nodiscard]] virtual allocator_ref allocator() const noexcept = 0;

  /// Claims the object for its only owner: the strong count goes from 1 to 0, so no weak_ptr can upgrade.
  [[nodiscard]] bool claim_unique() noexcept {
    std::size_t one = 1;
    return shared_count_.compare_exchange_strong(one, 0, std::memory_order_acquire, std::memory_order_relaxed);
  }
  /// No weak_ptr but the object's own observes it.
  [[nodiscard]] bool unobserved() const noexcept {
    return weak_count_.load(std::memory_order_acquire) == 1 + hidden_weak_;
  }
  /// Ends a claimed object (moved from by now) and the block's own weak count.
  void finish_claimed() noexcept {
    destroy_object();
    release_weak();
  }

  void release_shared() noexcept {
    if (shared_count_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      destroy_object();
      release_weak();
    }
  }

  /** Number of user-visible weak references: 0 once the object is gone. */
  std::size_t user_weak_count() const noexcept {
    if (shared_count_.load(std::memory_order_acquire) == 0)
      return 0;
    const auto total = weak_count_.load(std::memory_order_acquire);
    const auto owned = 1 + hidden_weak_;
    return total > owned ? total - owned : 0;
  }

  void release_weak() noexcept {
    if (weak_count_.fetch_sub(1, std::memory_order_acq_rel) == 1)
      destroy_self();
  }

  bool try_add_shared() noexcept {
    auto count = shared_count_.load(std::memory_order_relaxed);
    while (count != 0) {
      if (shared_count_.compare_exchange_weak(count, count + 1, std::memory_order_acq_rel, std::memory_order_relaxed))
        return true;
    }
    return false;
  }
};

// Object and control block live in two separate allocator blocks: the
// object's storage is freed as soon as the last `shared_ptr` releases it,
// independently of any surviving `weak_ptr`.
// Control blocks reference their object/allocator by design.
template <typename T> struct sp_control_block_separate final : sp_control_block {
  T *ptr_;
  allocator_ref alloc_ RELOCO_LT(alloc);

  RELOCO_UNSAFE("adopts ptr: callers pass a T constructed in a block from alloc that nothing else owns")
  sp_control_block_separate(T *ptr, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : ptr_(ptr), alloc_(alloc) {}

  void destroy_object() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      ptr_->~T();
      alloc_.deallocate(ptr_, sizeof(T));
    }
  }

  RELOCO_LT_RETURN(alloc) [[nodiscard]] allocator_ref allocator() const noexcept override { return alloc_; }

  void destroy_self() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      allocator_ref alloc = alloc_;
      this->~sp_control_block_separate();
      alloc.deallocate(this, sizeof(*this));
    }
  }
};

// Object storage is embedded directly in the control block: a single
// allocation, but the whole block (object bytes included) stays alive until
// the last `weak_ptr` also releases it.
// Control blocks reference their object/allocator by design.
template <typename T> struct sp_control_block_combined final : sp_control_block {
  // Raw aligned storage for in-place construction of T.
  RELOCO_UNSAFE("raw storage for the shared value, alive while the strong count is not zero")
  alignas(T) std::byte storage_[sizeof(T)];
  allocator_ref alloc_ RELOCO_LT(alloc);

  explicit sp_control_block_combined(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}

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

  RELOCO_LT_RETURN(alloc) [[nodiscard]] allocator_ref allocator() const noexcept override { return alloc_; }

  void destroy_self() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      allocator_ref alloc = alloc_;
      this->~sp_control_block_combined();
      alloc.deallocate(this, sizeof(*this));
    }
  }
};

// Holds the user's deleter; an empty, non-final functor (typically a captureless lambda) costs no space.
template <typename D, bool = std::is_empty_v<D> && !std::is_final_v<D>> class sp_deleter_storage : private D {
public:
  explicit sp_deleter_storage(D &&deleter) noexcept : D(std::move(deleter)) {}
  D &get() & noexcept RELOCO_LIFETIMEBOUND { return *this; }
};
template <typename D> class RELOCO_OWNER sp_deleter_storage<D, false> {
public:
  explicit sp_deleter_storage(D &&deleter) noexcept : deleter_(std::move(deleter)) {}
  D &get() & noexcept RELOCO_LIFETIMEBOUND { return deleter_; }

private:
  D deleter_;
};

// Separate control block with a user deleter. `AllocatedByUs == false` is adoption: the deleter alone releases the
// object. `AllocatedByUs == true` is construct-with-deleter: the deleter runs first as a finalizer, then the object is
// destroyed and its storage is returned to the allocator it came from.
// Control blocks reference their object/allocator by design.
template <typename T, typename D, bool AllocatedByUs> struct sp_control_block_deleter final : sp_control_block {
  T *ptr_;
  sp_deleter_storage<D> deleter_;
  allocator_ref alloc_ RELOCO_LT(alloc);

  sp_control_block_deleter(T *ptr RELOCO_LIFETIMEBOUND, D &&deleter, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : ptr_(ptr), deleter_(std::move(deleter)), alloc_(alloc) {}

  void destroy_object() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      deleter_.get()(ptr_);
      if constexpr (AllocatedByUs) {
        ptr_->~T();
        alloc_.deallocate(ptr_, sizeof(T));
      }
    }
  }

  RELOCO_LT_RETURN(alloc) [[nodiscard]] allocator_ref allocator() const noexcept override { return alloc_; }

  void destroy_self() noexcept override {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      allocator_ref alloc = alloc_;
      this->~sp_control_block_deleter();
      alloc.deallocate(this, sizeof(*this));
    }
  }
};

struct RELOCO_EXPORT enable_shared_from_this_base {};

} // namespace detail

/**
 * @brief Reference-counted, allocator-backed smart pointer.
 *
 * Copyable (increments the shared refcount) and movable. Construct via
 * `try_allocate_shared`/`try_create_shared` (separate control block) or
 * `try_allocate_combined_shared`/`try_create_combined_shared` (single
 * allocation, recommended default) rather than directly.
 */
template <typename T> class RELOCO_OWNER RELOCO_SHARED_OWNER shared_ptr : private detail::requires_explicit_send_sync {
public:
  /// @brief Marks an owner of its target, for `as_deref` (see `detail::owns_pointee`).
  using reloco_owns_pointee = void;
  RELOCO_BLOCK_RVALUE_ACCESS(T);

  constexpr shared_ptr() noexcept = default;
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr shared_ptr(std::nullptr_t) noexcept {}

  shared_ptr(const shared_ptr &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE(
        "block_ is null or the live control block other holds a strong count in, and other outlives this call") {
      if (block_ != nullptr)
        block_->shared_count_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  /** @brief Converting copy from a compatible `shared_ptr<U>`. */
  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  shared_ptr(const shared_ptr<U> &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE(
        "block_ is null or the live control block other holds a strong count in, and other outlives this call") {
      if (block_ != nullptr)
        block_->shared_count_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  /** @brief Aliasing constructor: shares ownership with `other` but points
   * at `ptr` instead (used by the `*_pointer_cast` helpers below). */
  template <typename U>
  RELOCO_UNSAFE("callers pass null or a pointer into the object other owns")
  inline shared_ptr(const shared_ptr<U> &other, T *ptr) noexcept : ptr_(ptr), block_(other.block_) {
    RELOCO_UNSAFE("callers pass null or a pointer into the object other owns") {
      if (block_ != nullptr)
        block_->shared_count_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  constexpr shared_ptr(shared_ptr &&other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    other.ptr_ = nullptr;
    other.block_ = nullptr;
  }

  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  constexpr shared_ptr(shared_ptr<U> &&other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    other.ptr_ = nullptr;
    other.block_ = nullptr;
  }

  ~shared_ptr() {
    RELOCO_UNSAFE("block_ is null or the control block this shared_ptr holds a strong count in, released here once") {
      if (block_ != nullptr)
        block_->release_shared();
    }
  }

  shared_ptr &operator=(const shared_ptr &other) noexcept {
    if (this != &other) {
      shared_ptr(other).swap(*this);
    }
    return *this;
  }

  shared_ptr &operator=(shared_ptr &&other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      block_ = other.block_;
      other.ptr_ = nullptr;
      other.block_ = nullptr;
    }
    return *this;
  }

  void swap(shared_ptr &other) noexcept {
    std::swap(ptr_, other.ptr_);
    std::swap(block_, other.block_);
  }

  /** @brief The shared object, read-only (Rust's `Arc` derefs to `&T`): change it through a cell, a lock or an
   * atomic inside it, or through `try_get_mut` while this is its only owner. */
  [[nodiscard]] const T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "shared_ptr: dereference of null shared_ptr");
    RELOCO_UNSAFE("ptr_ is not null, checked above; a non-null ptr_ points into the object block_ keeps alive while "
                  "this shared_ptr exists") {
      return *ptr_;
    }
  }

  [[nodiscard]] const T *operator->() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(ptr_ != nullptr, "shared_ptr: access of null shared_ptr");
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
    RELOCO_DEBUG_ASSERT(ptr_ != nullptr, "shared_ptr: access of null shared_ptr");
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

  /** @brief Number of `shared_ptr`s (including this one) sharing ownership,
   * or `0` for an empty pointer. */
  [[nodiscard]] std::size_t use_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this shared_ptr keeps alive") {
      return block_ != nullptr ? block_->shared_count_.load(std::memory_order_relaxed) : 0;
    }
  }

  /** @brief Rust-style alias of `use_count()`. */
  [[nodiscard]] std::size_t strong_count() const noexcept { return use_count(); }

  /** @brief Number of `weak_ptr`s observing this object (the hidden one held by
   * `enable_shared_from_this` is not counted). */
  [[nodiscard]] std::size_t weak_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this shared_ptr keeps alive") {
      return block_ != nullptr ? block_->user_weak_count() : 0;
    }
  }

  /** @brief `true` if this is the only owner and nobody observes it weakly. */
  [[nodiscard]] bool is_unique() const noexcept { return use_count() == 1 && weak_count() == 0; }

  /**
   * @brief Rust `Arc::get_mut`: mutable access, only while no other `shared_ptr` or `weak_ptr` could reach the
   * object. Nothing can make a new one meanwhile: that needs one of them, and this caller holds the only one.
   *
   * Fails with `error::empty_pointer` for an empty pointer and `error::invalid_state` when the object is shared.
   */
  [[nodiscard]] result<T &> try_get_mut() & noexcept RELOCO_LIFETIMEBOUND {
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above, so block_ is the live control block of its object; the acquire "
                  "loads see every write the other owners made before they let go") {
      if (block_->shared_count_.load(std::memory_order_acquire) != 1 || !block_->unobserved())
        return reloco::unexpected(error::invalid_state);
      return *ptr_;
    }
  }
  result<T &> try_get_mut() && = delete;

  /**
   * @brief Rust `Arc::make_mut`: clone-on-write. Mutable access to an object nobody else can reach: if other
   * `shared_ptr`s exist it is copied into a fresh block (they keep the original); if only `weak_ptr`s observe it,
   * it moves to a fresh block and they expire.
   *
   * Fails with `error::empty_pointer`, or with the allocator's or constructor's error; this pointer is unchanged on
   * failure. `T` must be copy-constructible and not polymorphic (a copy through a base would slice it).
   */
  [[nodiscard]] result<T &> try_make_mut() & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(std::is_copy_constructible_v<T>, "shared_ptr::try_make_mut requires a copy-constructible T");
    static_assert(!std::is_polymorphic_v<T>, "shared_ptr::try_make_mut would slice a polymorphic T");
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above, so block_ is the live control block of its object; while the "
                  "claim holds the strong count at 0, no weak_ptr upgrades and no other owner exists") {
      const allocator_ref alloc = block_->allocator();
      if (!block_->claim_unique()) {
        result<shared_ptr> fresh = try_allocate_combined_shared<T>(alloc, std::as_const(*ptr_));
        if (!fresh)
          return reloco::unexpected(fresh.error());
        *this = std::move(fresh.value());
        return *ptr_;
      }
      if (block_->unobserved()) {
        block_->shared_count_.store(1, std::memory_order_release);
        return *ptr_;
      }
      result<shared_ptr> fresh = try_allocate_combined_shared<T>(alloc, std::move(*ptr_));
      if (!fresh) {
        block_->shared_count_.store(1, std::memory_order_release);
        return reloco::unexpected(fresh.error());
      }
      detail::sp_control_block *old = std::exchange(block_, std::exchange(fresh->block_, nullptr));
      ptr_ = std::exchange(fresh->ptr_, nullptr);
      old->finish_claimed();
      return *ptr_;
    }
  }
  result<T &> try_make_mut() && = delete;

  /**
   * @brief Rust `Arc::try_unwrap`: moves the object out if this is the only `shared_ptr` (any `weak_ptr`s expire).
   *
   * Fails with `error::empty_pointer`, or `error::invalid_state` if other `shared_ptr`s exist; this pointer is
   * unchanged on failure and empty on success.
   */
  [[nodiscard]] result<T> try_unwrap() & noexcept {
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above, so block_ is the live control block of its object; the claim "
                  "makes this caller its last owner") {
      if (!block_->claim_unique())
        return reloco::unexpected(error::invalid_state);
      return take_claimed();
    }
  }

  /**
   * @brief Rust `Arc::into_inner`: drops this `shared_ptr`, moving the object out if it was the last one. Of
   * threads racing to drop the last owners, exactly one gets the object. Fails with `error::empty_pointer`, or
   * `error::invalid_state` when other `shared_ptr`s remain.
   */
  [[nodiscard]] result<T> into_inner() && noexcept {
    if (ptr_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("ptr_ is not null, checked above: block_ is the live control block this pointer counts in, and "
                  "the decrement that reaches 0 makes it the last owner") {
      if (block_->shared_count_.fetch_sub(1, std::memory_order_acq_rel) != 1) {
        ptr_ = nullptr;
        block_ = nullptr;
        return reloco::unexpected(error::invalid_state);
      }
      return take_claimed();
    }
  }

  /**
   * @brief Rust `Arc::unwrap_or_clone`: moves the object out if this is the only `shared_ptr`, otherwise copies
   * it. Always consumes this pointer; fails only with `error::empty_pointer`.
   */
  [[nodiscard]] result<T> unwrap_or_clone() && noexcept {
    static_assert(std::is_copy_constructible_v<T>, "shared_ptr::unwrap_or_clone requires a copy-constructible T");
    result<T> taken = try_unwrap();
    if (taken || taken.error() == error::empty_pointer)
      return taken;
    RELOCO_UNSAFE("ptr_ is not null (try_unwrap found other owners), and this pointer keeps the object alive") {
      T value(std::as_const(*ptr_));
      reset();
      return value;
    }
  }

  /** @brief `true` if both point at the same allocation (Rust `Rc::ptr_eq`). */
  [[nodiscard]] bool ptr_eq(const shared_ptr &other) const noexcept { return block_ == other.block_; }

  /** @brief Releases ownership, destroying the object if this was the last
   * owner, and resets this pointer to the null state. */
  RELOCO_REINITIALIZES void reset() noexcept {
    if (block_ != nullptr) {
      RELOCO_UNSAFE("block_ is not null, checked above: the control block this shared_ptr holds a strong count in, "
                    "released here once") {
        block_->release_shared();
      }
      block_ = nullptr;
      ptr_ = nullptr;
    }
  }

  /**
   * @brief Gives up ownership without releasing it, returning the reference as
   * a plain-C `reloco_shared_ref` that can live in a legacy C structure.
   *
   * The shared count is not changed and this pointer becomes empty. The slot
   * owns exactly one reference: pair it with exactly one `unsafe_adopt`.
   * Aliasing pointers round-trip because the object pointer is stored too.
   */
  RELOCO_UNSAFE("callers adopt or release the returned reference exactly once")
  [[nodiscard]] reloco_shared_ref unsafe_release() noexcept {
    RELOCO_UNSAFE("callers adopt or release the returned reference exactly once") {
      reloco_shared_ref ref{const_cast<std::remove_cv_t<T> *>(ptr_), block_};
      ptr_ = nullptr;
      block_ = nullptr;
      return ref;
    }
  }

  /**
   * @brief Takes over the reference stored by `unsafe_release()` without
   * incrementing the shared count. An empty slot yields an empty pointer.
   *
   * `T` must be the type the slot was released from (or a base of it that
   * `ptr` already points to); a slot must be adopted at most once.
   */
  RELOCO_UNSAFE("callers pass a pointer that carries one reference they give up")
  [[nodiscard]] static shared_ptr unsafe_adopt(reloco_shared_ref ref) noexcept {
    RELOCO_UNSAFE("callers pass a pointer that carries one reference they give up") {
      return shared_ptr(static_cast<detail::sp_control_block *>(ref.block), static_cast<T *>(ref.ptr));
    }
  }

  template <typename U> bool owner_before(const shared_ptr<U> &other) const noexcept { return block_ < other.block_; }

  template <typename U> bool owner_before(const weak_ptr<U> &other) const noexcept { return block_ < other.block_; }

private:
  // Moves the object out of a block this pointer has claimed (strong count 0), then ends it.
  RELOCO_UNSAFE("callers claimed the block: ptr_ is its object, which no other owner can reach")
  [[nodiscard]] result<T> take_claimed() noexcept {
    RELOCO_UNSAFE("callers claimed the block: ptr_ is its object, which no other owner can reach") {
      T value(std::move(*ptr_));
      detail::sp_control_block *old = std::exchange(block_, nullptr);
      ptr_ = nullptr;
      old->finish_claimed();
      return value;
    }
  }

  RELOCO_UNSAFE("adopts one shared count of block: callers took it, and ptr is the object block manages")
  constexpr shared_ptr(detail::sp_control_block *block RELOCO_LIFETIMEBOUND, T *ptr) noexcept
      : ptr_(ptr), block_(block) {}

  T *ptr_{nullptr};
  detail::sp_control_block *block_{nullptr};

  template <typename U> friend class shared_ptr;
  template <typename U> friend class weak_ptr;
  template <typename U> friend class enable_shared_from_this;

  template <typename Tp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_shared(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_combined_shared(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename Dp> friend result<shared_ptr<Tp>> try_adopt_shared(allocator_ref, Tp *, Dp) noexcept;
  template <typename Tp, typename F>
  friend result<shared_ptr<Tp>> try_allocate_cyclic_shared(allocator_ref alloc, F &&make) noexcept;

  template <typename Tp, typename Dp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_shared_with_deleter(allocator_ref, Dp, Args &&...) noexcept;
};

template <typename T> void swap(shared_ptr<T> &lhs, shared_ptr<T> &rhs) noexcept { lhs.swap(rhs); }

template <typename T> [[nodiscard]] bool operator==(const shared_ptr<T> &lhs, std::nullptr_t) noexcept {
  return lhs.get() == nullptr;
}

template <typename T> [[nodiscard]] bool operator==(std::nullptr_t, const shared_ptr<T> &rhs) noexcept {
  return rhs.get() == nullptr;
}

template <typename T> [[nodiscard]] bool operator!=(const shared_ptr<T> &lhs, std::nullptr_t) noexcept {
  return lhs.get() != nullptr;
}

template <typename T> [[nodiscard]] bool operator!=(std::nullptr_t, const shared_ptr<T> &rhs) noexcept {
  return rhs.get() != nullptr;
}

template <typename T, typename U>
[[nodiscard]] bool operator==(const shared_ptr<T> &lhs, const shared_ptr<U> &rhs) noexcept {
  return lhs.get() == rhs.get();
}

template <typename T, typename U>
[[nodiscard]] bool operator!=(const shared_ptr<T> &lhs, const shared_ptr<U> &rhs) noexcept {
  return lhs.get() != rhs.get();
}

template <typename T, typename U>
[[nodiscard]] bool operator<(const shared_ptr<T> &lhs, const shared_ptr<U> &rhs) noexcept {
  return lhs.get() < rhs.get();
}

/**
 * @brief Non-owning observer of an object managed by `shared_ptr`.
 *
 * Does not keep the object alive; call `lock()` to obtain a `shared_ptr`
 * (or `error::pointer_expired` if the object is already gone).
 */
template <typename T> class RELOCO_OWNER RELOCO_SHARED_OWNER weak_ptr : private detail::requires_explicit_send_sync {
public:
  constexpr weak_ptr() noexcept = default;

  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  weak_ptr(const shared_ptr<T> &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE(
        "block_ is null or the live control block other holds a strong count in, and other outlives this call") {
      if (block_ != nullptr)
        block_->weak_count_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  weak_ptr(const weak_ptr &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE("block_ is null or the control block other holds a weak count in, and other outlives this call") {
      if (block_ != nullptr)
        block_->weak_count_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  template <typename U, typename = std::enable_if_t<std::is_convertible_v<U *, T *>>>
  // mirrors the std smart pointers: implicit from nullptr_t and from convertible pointer types.
  weak_ptr(const weak_ptr<U> &other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    RELOCO_UNSAFE("block_ is null or the control block other holds a weak count in, and other outlives this call") {
      if (block_ != nullptr)
        block_->weak_count_.fetch_add(1, std::memory_order_relaxed);
    }
  }

  constexpr weak_ptr(weak_ptr &&other) noexcept : ptr_(other.ptr_), block_(other.block_) {
    other.ptr_ = nullptr;
    other.block_ = nullptr;
  }

  ~weak_ptr() {
    RELOCO_UNSAFE("block_ is null or the control block this weak_ptr holds a weak count in, released here once") {
      if (block_ != nullptr)
        block_->release_weak();
    }
  }

  weak_ptr &operator=(const weak_ptr &other) noexcept {
    if (this != &other) {
      weak_ptr(other).swap(*this);
    }
    return *this;
  }

  weak_ptr &operator=(const shared_ptr<T> &other) & noexcept {
    weak_ptr(other).swap(*this);
    return *this;
  }

  weak_ptr &operator=(weak_ptr &&other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      block_ = other.block_;
      other.ptr_ = nullptr;
      other.block_ = nullptr;
    }
    return *this;
  }

  void swap(weak_ptr &other) noexcept {
    std::swap(ptr_, other.ptr_);
    std::swap(block_, other.block_);
  }

  /** @brief `true` once the last `shared_ptr` has released the object (or
   * this observer was never bound to one). */
  [[nodiscard]] bool expired() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this weak_ptr's weak count keeps allocated") {
      return block_ == nullptr || block_->shared_count_.load(std::memory_order_relaxed) == 0;
    }
  }

  /** @brief Attempts to promote this observer to a `shared_ptr`, atomically
   * failing with `error::pointer_expired` if the object is already gone. */
  [[nodiscard]] result<shared_ptr<T>> lock() const noexcept {
    if (block_ == nullptr)
      return reloco::unexpected(error::empty_pointer);
    RELOCO_UNSAFE("block_ is not null, checked above: a control block this weak_ptr's weak count keeps allocated") {
      if (!block_->try_add_shared())
        return reloco::unexpected(error::pointer_expired);
    }
    RELOCO_UNSAFE("the shared count was taken just above; ptr_ is the object block_ manages") {
      return shared_ptr<T>(block_, ptr_);
    }
  }

  [[nodiscard]] std::size_t use_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this weak_ptr's weak count keeps allocated") {
      return block_ != nullptr ? block_->shared_count_.load(std::memory_order_relaxed) : 0;
    }
  }

  [[nodiscard]] std::size_t strong_count() const noexcept { return use_count(); }

  /** @brief Number of other `weak_ptr`s observing the same object. */
  [[nodiscard]] std::size_t weak_count() const noexcept {
    RELOCO_UNSAFE("block_ is null or a control block this weak_ptr's weak count keeps allocated") {
      return block_ != nullptr ? block_->user_weak_count() : 0;
    }
  }

  /** @brief Rust-style alias of `lock()`. */
  [[nodiscard]] result<shared_ptr<T>> upgrade() const noexcept { return lock(); }

  [[nodiscard]] bool ptr_eq(const weak_ptr &other) const noexcept { return block_ == other.block_; }

  RELOCO_REINITIALIZES void reset() noexcept {
    if (block_ != nullptr) {
      RELOCO_UNSAFE("block_ is not null, checked above: the control block this weak_ptr holds a weak count in, "
                    "released here once") {
        block_->release_weak();
      }
      block_ = nullptr;
      ptr_ = nullptr;
    }
  }

  template <typename U> bool owner_before(const weak_ptr<U> &other) const noexcept { return block_ < other.block_; }

  template <typename U> bool owner_before(const shared_ptr<U> &other) const noexcept { return block_ < other.block_; }

private:
  T *ptr_{nullptr};
  detail::sp_control_block *block_{nullptr};

  template <typename U> friend class weak_ptr;
  template <typename U> friend class shared_ptr;
  template <typename U> friend class enable_shared_from_this;

  template <typename Tp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_shared(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_combined_shared(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename Dp> friend result<shared_ptr<Tp>> try_adopt_shared(allocator_ref, Tp *, Dp) noexcept;
  template <typename Tp, typename F>
  friend result<shared_ptr<Tp>> try_allocate_cyclic_shared(allocator_ref alloc, F &&make) noexcept;

  template <typename Tp, typename Dp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_shared_with_deleter(allocator_ref, Dp, Args &&...) noexcept;
};

template <typename T> void swap(weak_ptr<T> &lhs, weak_ptr<T> &rhs) noexcept { lhs.swap(rhs); }

/**
 * @brief Lets a type obtain a `shared_ptr<T>` to itself from within one of
 * its own member functions, without storing a `shared_ptr` and creating a
 * reference cycle.
 *
 * `T` must publicly derive from `enable_shared_from_this<T>` and must only
 * ever be owned by `shared_ptr<T>` obtained through
 * `try_allocate_shared`/`try_create_shared`/`try_allocate_combined_shared`/
 * `try_create_combined_shared` -- those entry points populate the internal
 * `weak_ptr` this relies on; calling `shared_from_this()` before that (e.g.
 * from the constructor) or on an object not owned by any `shared_ptr`
 * fails with `error::pointer_expired`/`error::empty_pointer` rather than
 * invoking undefined behavior.
 */
template <typename T> class enable_shared_from_this : detail::enable_shared_from_this_base {
public:
  [[nodiscard]] result<shared_ptr<T>> shared_from_this() const noexcept { return weak_this_.lock(); }

  [[nodiscard]] weak_ptr<T> weak_from_this() const noexcept { return weak_this_; }

protected:
  constexpr enable_shared_from_this() noexcept = default;
  constexpr enable_shared_from_this(const enable_shared_from_this &) noexcept {}
  enable_shared_from_this &operator=(const enable_shared_from_this &) noexcept { return *this; }
  enable_shared_from_this(enable_shared_from_this &&) noexcept {}
  enable_shared_from_this &operator=(enable_shared_from_this &&) noexcept { return *this; }
  ~enable_shared_from_this() = default;

private:
  // set once by shared_ptr construction (enable_shared_from_this protocol).
  RELOCO_UNSAFE("set once, by the shared_ptr that takes ownership of the object, before any other thread can reach it")
  mutable weak_ptr<T> weak_this_;

  template <typename Tp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_shared(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_combined_shared(allocator_ref alloc, Args &&...args) noexcept;

  template <typename Tp, typename Dp> friend result<shared_ptr<Tp>> try_adopt_shared(allocator_ref, Tp *, Dp) noexcept;
  template <typename Tp, typename F>
  friend result<shared_ptr<Tp>> try_allocate_cyclic_shared(allocator_ref alloc, F &&make) noexcept;

  template <typename Tp, typename Dp, typename... Args>
  friend result<shared_ptr<Tp>> try_allocate_shared_with_deleter(allocator_ref, Dp, Args &&...) noexcept;
};

/**
 * @brief Allocates the object and the control block separately, using
 * `alloc` explicitly.
 *
 * Prefer @ref try_allocate_combined_shared unless you specifically need the
 * object's storage released as soon as the last `shared_ptr` (not
 * `weak_ptr`) releases it.
 */
template <typename T, typename... Args>
[[nodiscard]] result<shared_ptr<T>> try_allocate_shared(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                        Args &&...args) noexcept {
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

    using control_block_t = detail::sp_control_block_separate<T>;
    auto cb_block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!cb_block) {
      raw_ptr->~T();
      alloc.deallocate(object_block->ptr, object_block->size);
      return reloco::unexpected(cb_block.error());
    }
    auto *cb = new (cb_block->ptr) control_block_t(raw_ptr, alloc);

    if constexpr (std::is_base_of_v<detail::enable_shared_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      cb->weak_count_.fetch_add(1, std::memory_order_relaxed);
      cb->hidden_weak_ = 1;
    }

    return shared_ptr<T>(cb, raw_ptr);
  }
}

namespace detail {

template <typename T, typename D> constexpr void check_shared_deleter() noexcept {
  static_assert(std::is_nothrow_move_constructible_v<D>, "a shared_ptr deleter must be nothrow move-constructible");
  static_assert(std::is_nothrow_invocable_v<D &, T *>,
                "a shared_ptr deleter must be callable as `noexcept` deleter(T *)");
}

} // namespace detail

/**
 * @brief Adopts an existing object: the last owner calls `deleter(ptr)` and nothing else, so the deleter must destroy
 * the object and release its storage (a C API `free`-style function, a pool return, ...).
 *
 * Only the control block is allocated, from `alloc`. On failure `ptr` is **not** adopted and `deleter` is **not**
 * invoked: ownership stays with the caller. A null `ptr` is rejected with `error::invalid_argument`.
 *
 * `deleter` must be nothrow move-constructible and invocable as `noexcept` `deleter(T *)`. Its thread-safety is the
 * caller's responsibility: it may run on whichever thread releases the last reference.
 */
template <typename T, typename D>
[[nodiscard]] result<shared_ptr<T>>
try_adopt_shared(allocator_ref alloc RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY(ptr), T *ptr RELOCO_LIFETIMEBOUND,
                 D deleter) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    detail::check_shared_deleter<T, D>();
    if (ptr == nullptr)
      return reloco::unexpected(error::invalid_argument);

    using control_block_t = detail::sp_control_block_deleter<T, D, false>;
    auto cb_block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!cb_block)
      return reloco::unexpected(cb_block.error());
    auto *cb = new (cb_block->ptr) control_block_t(ptr, std::move(deleter), alloc);
    if constexpr (std::is_base_of_v<detail::enable_shared_from_this_base, T>) {
      ptr->weak_this_.ptr_ = ptr;
      ptr->weak_this_.block_ = cb;
      cb->weak_count_.fetch_add(1, std::memory_order_relaxed);
      cb->hidden_weak_ = 1;
    }
    return shared_ptr<T>(cb, ptr);
  }
}

/** @brief `try_adopt_shared` using the process-wide default allocator for the control block. */
template <typename T, typename D>
[[nodiscard]] result<shared_ptr<T>> try_adopt_shared(T *ptr RELOCO_LIFETIMEBOUND, D deleter) noexcept {
  return try_adopt_shared<T>(default_allocator(), ptr, std::move(deleter));
}

/**
 * @brief Like @ref try_allocate_shared (object and control block allocated separately from `alloc`), plus a custom
 * `deleter` that runs as a finalizer.
 *
 * When the last `shared_ptr` releases the object, `deleter(ptr)` is called first (flush a buffer, unregister from a
 * registry, close a handle the object owns, ...); then `~T()` runs and the storage is returned to `alloc`. Use
 * @ref try_adopt_shared instead when the object was not allocated by reloco. Requirements on `deleter` are the same as
 * for `try_adopt_shared`. On failure everything allocated so far is released and `deleter` is not invoked.
 */
template <typename T, typename D, typename... Args>
[[nodiscard]] result<shared_ptr<T>> try_allocate_shared_with_deleter(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                     D deleter, Args &&...args) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    detail::check_shared_deleter<T, D>();
    auto object_block = alloc.allocate(sizeof(T), alignof(T));
    if (!object_block)
      return reloco::unexpected(object_block.error());
    auto *raw_ptr = static_cast<T *>(object_block->ptr);

    auto ctor_res = construction_helpers::try_construct<T>(alloc, raw_ptr, std::forward<Args>(args)...);
    if (!ctor_res) {
      alloc.deallocate(object_block->ptr, object_block->size);
      return reloco::unexpected(ctor_res.error());
    }

    using control_block_t = detail::sp_control_block_deleter<T, D, true>;
    auto cb_block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!cb_block) {
      raw_ptr->~T();
      alloc.deallocate(object_block->ptr, object_block->size);
      return reloco::unexpected(cb_block.error());
    }
    auto *cb = new (cb_block->ptr) control_block_t(raw_ptr, std::move(deleter), alloc);
    if constexpr (std::is_base_of_v<detail::enable_shared_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      cb->weak_count_.fetch_add(1, std::memory_order_relaxed);
      cb->hidden_weak_ = 1;
    }
    return shared_ptr<T>(cb, raw_ptr);
  }
}

/**
 * @brief Allocates the object and its control block in a single allocation,
 * like `std::make_shared`. Recommended default.
 */
template <typename T, typename... Args>
[[nodiscard]] result<shared_ptr<T>> try_allocate_combined_shared(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                 Args &&...args) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    using control_block_t = detail::sp_control_block_combined<T>;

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

    if constexpr (std::is_base_of_v<detail::enable_shared_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      cb->weak_count_.fetch_add(1, std::memory_order_relaxed);
      cb->hidden_weak_ = 1;
    }

    return shared_ptr<T>(cb, raw_ptr);
  }
}

/**
 * @brief `try_allocate_shared` using the process-wide default allocator
 * (see `default_allocator()`).
 */
template <typename T, typename... Args> [[nodiscard]] result<shared_ptr<T>> try_create_shared(Args &&...args) noexcept {
  return try_allocate_shared<T>(default_allocator(), std::forward<Args>(args)...);
}

/**
 * @brief `try_allocate_combined_shared` using the process-wide default
 * allocator (see `default_allocator()`). Recommended default entry point.
 */
template <typename T, typename... Args>
[[nodiscard]] result<shared_ptr<T>> try_create_combined_shared(Args &&...args) noexcept {
  return try_allocate_combined_shared<T>(default_allocator(), std::forward<Args>(args)...);
}

/**
 * @brief Rust `Arc::new_cyclic`: builds an object that holds a `weak_ptr` to itself, in one allocation.
 *
 * @p make is called as `make(const weak_ptr<T> &self)` and must return the `T` to store (it is constructed in
 * place; no move). While `make` runs the object does not exist yet, so `self.lock()` fails with
 * `error::pointer_expired`; copy `self` into the object to keep the back-pointer.
 */
template <typename T, typename F>
[[nodiscard]] result<shared_ptr<T>> try_allocate_cyclic_shared(allocator_ref alloc, F &&make) noexcept {
  RELOCO_UNSAFE(
      "Allocates the block this owner will hold and constructs into it; a failure frees it before returning.") {
    using control_block_t = detail::sp_control_block_combined<T>;
    static_assert(std::is_same_v<std::invoke_result_t<F &, const weak_ptr<T> &>, T>,
                  "try_allocate_cyclic_shared: the callable must return T by value");

    auto block = alloc.allocate(sizeof(control_block_t), alignof(control_block_t));
    if (!block)
      return reloco::unexpected(block.error());

    auto *cb = new (block->ptr) control_block_t(alloc);
    T *raw_ptr = cb->object();
    // No owner exists until the object is built: upgrading the weak handle must fail meanwhile.
    cb->shared_count_.store(0, std::memory_order_relaxed);
    {
      weak_ptr<T> self;
      self.ptr_ = raw_ptr;
      self.block_ = cb;
      cb->weak_count_.fetch_add(1, std::memory_order_relaxed);
      new (static_cast<void *>(raw_ptr)) T(make(std::as_const(self)));
    }

    if constexpr (std::is_base_of_v<detail::enable_shared_from_this_base, T>) {
      raw_ptr->weak_this_.ptr_ = raw_ptr;
      raw_ptr->weak_this_.block_ = cb;
      cb->weak_count_.fetch_add(1, std::memory_order_relaxed);
      cb->hidden_weak_ = 1;
    }
    // Publishes the object to every weak_ptr make copied: an upgrade that sees 1 sees it built.
    cb->shared_count_.store(1, std::memory_order_release);
    return shared_ptr<T>(cb, raw_ptr);
  }
}

/** @brief `try_allocate_cyclic_shared` using the process-wide default allocator. */
template <typename T, typename F> [[nodiscard]] result<shared_ptr<T>> try_create_cyclic_shared(F &&make) noexcept {
  return try_allocate_cyclic_shared<T>(default_allocator(), std::forward<F>(make));
}

template <typename T, typename U>
RELOCO_UNSAFE("callers ensure other is empty or owns an object that is a T (a downcast is not checked)")
shared_ptr<T> static_pointer_cast(const shared_ptr<U> &other RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("callers ensure other is empty or owns an object that is a T (a downcast is not checked)") {
    return shared_ptr<T>(other, static_cast<T *>(const_cast<U *>(other.get())));
  }
}

template <typename T, typename U>
shared_ptr<T> dynamic_pointer_cast(const shared_ptr<U> &other RELOCO_LIFETIMEBOUND) noexcept {
  if (auto *ptr = dynamic_cast<const T *>(other.get()))
    RELOCO_UNSAFE("ptr is the T dynamic_cast found inside the object other owns; its constness is the shared-deref "
                  "rule, not the object's") {
      return shared_ptr<T>(other, const_cast<T *>(ptr));
    }
  return shared_ptr<T>();
}

template <typename T, typename U>
RELOCO_UNSAFE("callers ensure the object was not created const and no one reads it as const while it is changed")
shared_ptr<T> const_pointer_cast(const shared_ptr<U> &other) noexcept {
  RELOCO_UNSAFE("callers ensure the object was not created const and no one reads it as const while it is changed") {
    return shared_ptr<T>(other, const_cast<T *>(static_cast<const T *>(other.get())));
  }
}

template <typename T, typename U>
RELOCO_UNSAFE("callers ensure the object other owns may be accessed as a T")
shared_ptr<T> reinterpret_pointer_cast(const shared_ptr<U> &other) noexcept {
  RELOCO_UNSAFE("callers ensure the object other owns may be accessed as a T") {
    // Aliasing/in-place storage cast required by the control-block design.
    return shared_ptr<T>(other, reinterpret_cast<T *>(const_cast<U *>(other.get())));
  }
}

/**
 * @brief `shared_ptr<T>` only holds a `T *` and a control-block pointer
 * (itself never self-referential): relocating those two words to a new
 * address and abandoning the old one never invalidates the pointee or the
 * control block. True regardless of `T`.
 */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<shared_ptr<T>> : std::true_type {};

/** @brief Same rationale as `is_trivially_relocatable<shared_ptr<T>>`:
 * `weak_ptr<T>` only holds a `T *` and a control-block pointer. */
template <typename T>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<weak_ptr<T>> : std::true_type {};

/**
 * @brief `shared_ptr<T>`'s refcount is atomic, matching Rust's `Arc<T>`:
 * `Send`/`Sync` only when `T` itself is both -- the smart pointer is
 * always safe to transfer/share, but the `T` it protects is reachable
 * concurrently through any live clone.
 */
template <typename T>
struct RELOCO_UNSAFE("the count is atomic, and every clone reaches the same T, which is Send and Sync")
    is_send<shared_ptr<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};

/** @brief Same rationale/bound as `is_send<shared_ptr<T>>`. */
template <typename T>
struct RELOCO_UNSAFE("the count is atomic, and every clone reaches the same T, which is Send and Sync")
    is_sync<shared_ptr<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};

/** @brief Same rationale/bound as `is_send<shared_ptr<T>>`: `weak_ptr<T>`
 * shares `shared_ptr<T>`'s atomic control block. */
template <typename T>
struct RELOCO_UNSAFE("the count is atomic, and every clone it upgrades to reaches the same T, which is Send and Sync")
    is_send<weak_ptr<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};

/** @brief Same rationale/bound as `is_sync<shared_ptr<T>>`. */
template <typename T>
struct RELOCO_UNSAFE("the count is atomic, and every clone it upgrades to reaches the same T, which is Send and Sync")
    is_sync<weak_ptr<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};

/** @brief Creates a `weak_ptr` observing `p` (Rust `Rc::downgrade`). */
template <typename T> [[nodiscard]] weak_ptr<T> downgrade(const shared_ptr<T> &p) noexcept { return weak_ptr<T>(p); }

/** @brief `true` if both `shared_ptr`s share one allocation (Rust `Rc::ptr_eq`). */
template <typename T> [[nodiscard]] bool ptr_eq(const shared_ptr<T> &a, const shared_ptr<T> &b) noexcept {
  return a.ptr_eq(b);
}

} // namespace reloco

namespace std {

template <typename T> struct hash<reloco::shared_ptr<T>> {
  std::size_t operator()(const reloco::shared_ptr<T> &p) const noexcept { return hash<const T *>{}(p.get()); }
};

} // namespace std
