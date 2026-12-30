// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls_slot_vector.hpp
 * @brief The classic pthread-key design (a global slot table + an
 * atomic generation counter, a per-context growable pointer vector) as
 * an alternative to `keyed_intrusive_registry.hpp`'s hash-table-per-
 * owner-key model -- both exist to back a `RELOCO_TLS_MODEL_OS` port
 * (`detail/porting/tls_provider.hpp`, see `tls_provider.hpp`); pick
 * whichever shape fits the target better.
 *
 * `keyed_intrusive_registry` pays a hash + lock on *every* `get()`/
 * `set()`, for every distinct `Tag`, because it has no cheaper way to
 * find "this context's node" than walking a bucket chain. This file
 * takes the opposite trade: assign every distinct `(T, Tag)` pair used
 * anywhere in the program a small integer *slot index*, once, the very
 * first time it is touched (`tls_slot_index<T, Tag>`, guarded by a
 * `once_lock<std::size_t>` -- never a function-local "magic" static,
 * which some bare-metal C++ runtimes cannot support at all without extra
 * guard-variable machinery). Every calling context then only ever needs
 * *one* growable `void *` array, indexed directly by that slot number --
 * no hashing, no bucket-chain walk, `O(1)` either way.
 *
 * - `detail::tls_slot_table`: process-wide (there is exactly one, ever),
 *   fixed-capacity (`RELOCO_TLS_MAX_SLOTS`, default `256` -- define it
 *   before including this header to raise it) table of every registered
 *   slot's destroy thunk, plus an atomic slot count read lock-free by
 *   every `tls_slot_vector` as its "generation" signal: `slot_count()`
 *   only ever increases (once per distinct `(T, Tag)` pair, ever, across
 *   the whole program's lifetime -- registration itself is rare enough
 *   that guarding it with a plain `reloco::spin_lock` is fine). That
 *   type name is itself the OS customization point (see
 *   `RELOCO_SPIN_LOCK_BACKEND_CUSTOM` in `spin_lock.hpp`): a kernel/RTOS
 *   port that defines it gets its own native spinlock here automatically,
 *   the same way every other reloco component that spells `spin_lock`
 *   does, with no separate template parameter needed on this file's own
 *   process-wide, always-a-singleton table. Any vector whose own
 *   capacity has fallen behind the generation knows exactly how far it
 *   needs to grow to catch up.
 * - `tls_slot_index<T, Tag>::get()`: the slot index for this `(T, Tag)`
 *   pair, assigning + registering it (via `detail::tls_slot_table::
 *   register_slot`) the first time it is ever called, for any `T, Tag`.
 * - `tls_slot_vector<Lock, Growth>`: one growable `void *` array,
 *   representing *one calling context's* storage (a thread, a task,
 *   whatever `Lock` is chosen to protect against -- see below). Grows
 *   (via its own `allocator_ref`, given once at construction and reused
 *   for every allocation this vector ever makes -- unlike
 *   `keyed_intrusive_registry`, which accepts a fresh `allocator_ref` per
 *   call, this file deliberately does not, since a real per-thread/
 *   per-task slot array is essentially always sized/freed by the same
 *   allocator throughout its life) by a `Growth` strategy
 *   (`bucket_growth.hpp`, default `bucket_growth::doubling_then_ratio`)
 *   sized against `detail::tls_slot_table::slot_count()`, not merely the
 *   one slot index that triggered the grow -- so catching up to the
 *   current generation in one grow leaves room for whatever other
 *   `(T, Tag)` pairs some other thread has *already* registered, instead
 *   of growing one slot at a time as each is individually first touched
 *   by *this* context.
 * - `tls_local_state_traits<Tag>`: the one trait an OS/porting layer
 *   must specialize to plug `tls_local_slots` into its own per-thread/
 *   per-task storage -- deliberately not the full `tls_provider<T, Tag>`
 *   machinery (`tls_provider.hpp`), whose `result<>`-returning, four-
 *   backend-model shape only complicates gluing through a single,
 *   always-present, never-failing raw pointer. The contract is exactly
 *   two functions, `void *get() noexcept` / `void set(void *) noexcept`,
 *   returning/storing one pointer-sized slot per calling context,
 *   nothing else -- semantically identical to what a `pthread_key_t`
 *   backend already looks like internally, or a single dedicated field
 *   in a kernel's own TCB/task struct. A hosted, `thread_local`-backed
 *   default specialization (`Tag = void`) is provided below, but only
 *   when `RELOCO_KERNEL` is not defined -- a kernel/bare-metal build
 *   must always supply its own.
 * - `tls_local_slots<Lock, Growth, Tag>`: ties the two together --
 *   lazily allocates (through whatever `allocator_ref` the first
 *   `with_or_create`/`set` call provides) exactly one
 *   `tls_slot_vector<Lock, Growth>` per calling context the first time
 *   it is needed, publishing it through `tls_local_state_traits<Tag>`,
 *   then forwards every call to it. `clear_current()` runs every
 *   populated slot's destructor and frees the vector itself -- **the
 *   caller is entirely responsible for calling this at whatever point it
 *   already detects the underlying thread/task is going away**; nothing
 *   in this file hooks into thread/task exit on its own (there is no
 *   portable, allocation-free way to do so in a kernel/bare-metal
 *   target, which is this whole file's reason to exist in the first
 *   place).
 *
 * `Lock` defaults to `null_mutex` (`pool_allocator.hpp`) throughout,
 * matching `keyed_intrusive_registry.hpp`'s own default -- appropriate
 * whenever a `tls_slot_vector`/`tls_local_slots` instance is only ever
 * reached from the one context it belongs to (the common case: nothing
 * else should ever be touching *this* thread's slots); pass
 * `reloco::mutex`/`reloco::spin_lock` only if some other context
 * (e.g. a reaper cleaning up a dead thread's state from a different
 * thread) may reach the same instance concurrently. If that other
 * context reaches it with preemption disabled (e.g. a per-CPU vector
 * indexed by `PCPU_GET(cpuid)` instead of a per-thread one -- see
 * `keyed_intrusive_registry.hpp`'s own "Locking" section for the exact
 * same distinction), `Lock` must be `reloco::spin_lock`, never
 * `reloco::mutex`: blocking while preemption is disabled is illegal on
 * most kernels. `with_or_create`/`set` already keep the
 * allocator call itself outside `lock_` (the same "unlock, allocate,
 * relock" discipline `keyed_intrusive_registry.hpp` uses), but a caller
 * whose own preemption is disabled still must not call into any of them
 * while it stays disabled if the call might allocate -- re-enable
 * preemption first, call, then retry a preemption-disabled-only
 * `with` afterwards. A per-CPU vector's final capacity (the CPU
 * count) is typically already known before any AP starts, though, in
 * which case `tls_slot_vector::reserve(cpu_count)` called once, single-
 * threaded, during that same boot window sidesteps the whole concern:
 * no AP-side `with_or_create`/`set` call ever needs to grow (or allocate)
 * again.
 *
 * Values are lent to a function (`with`, `with_or_create`) while the lock is held, as Rust's `LocalKey::with` does.
 * References that outlive the call need exclusive access to a `tls_slot_vector`, or the unsafe `*_unguarded`
 * functions.
 *
 * Shared objects: the slot table and the hosted `tls_local_state_traits<void>`
 * are process-wide, so their members are `RELOCO_API` (tls_slot_vector.ipp,
 * owned by the `RELOCO_SHARED_BUILD` translation unit under `RELOCO_SHARED`). A `tls_slot_index<T, Tag>` is
 * per `(T, Tag)`; for a hidden `T` or `Tag`, give it one owning module with
 * `RELOCO_TLS_SLOT_INDEX_DECLARE(T, Tag);` next to `Tag` and
 * `RELOCO_TLS_SLOT_INDEX_DEFINE(T, Tag);` in one translation unit of the
 * owner, or each shared object registers its own index (and destructor)
 * for the same slot.
 */

#include "allocator.hpp"
#include "bucket_growth.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "detail/slot_instance.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "once_lock.hpp"
#include "pool_allocator.hpp" // for null_mutex
#include "send_sync.hpp"
#include "spin_lock.hpp"
#include "unique_lock.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>

#if !defined(RELOCO_TLS_MAX_SLOTS)
#define RELOCO_TLS_MAX_SLOTS 256
#endif

// The slot table lives in the reloco library; inline consumer code bounds indices with the same limit
// (detail/abi_check.hpp).
#include "detail/abi_check.hpp"
RELOCO_DETAIL_ABI_CHECK(RELOCO_DETAIL_ABI_CAT(tls_max_slots_, RELOCO_TLS_MAX_SLOTS));

namespace reloco {

namespace detail {

/** @brief `void (*)(void *value, allocator_ref alloc) noexcept`: destroys
 * and deallocates one slot's value, exactly like `keyed_intrusive_
 * registry.hpp`'s `node::alloc`-based `destroy_node` -- generated
 * automatically per `(T, Tag)` pair by `tls_slot_index`, never supplied
 * by the caller. */
using tls_destroy_fn = void (*)(void *, allocator_ref) noexcept;

/**
 * @brief Process-wide (exactly one instance, ever -- every member is
 * `static`) fixed-capacity table of every `(T, Tag)` slot index ever
 * registered by `tls_slot_index`. See the file-level doc comment.
 */
// One table across shared objects: every module must draw slot indices from,
// and register destructors in, the same table, so the members are RELOCO_API
// (tls_slot_vector.ipp) and the build translation unit owns the state.
class RELOCO_EXPORT tls_slot_table {
public:
  tls_slot_table() = delete; // namespacing only -- every member is static, never instantiated.

  /**
   * @brief Registers a brand-new slot, returning its index.
   * `RELOCO_ASSERT`s `RELOCO_TLS_MAX_SLOTS` has not been exceeded --
   * raise that macro (defined before this header is first included) if
   * the program genuinely uses more than the default `256` distinct
   * `(T, Tag)` pairs across every `tls_slot_index`/`tls_local_slots` use
   * anywhere.
   */
  [[nodiscard]] static RELOCO_API std::size_t register_slot(tls_destroy_fn destroy) noexcept;

  /** @brief Monotonically increasing "generation": the number of slots
   * registered so far, process-wide. Lock-free -- this is the hot path
   * every `tls_slot_vector::ensure_capacity` call reads. */
  [[nodiscard]] static RELOCO_API std::size_t slot_count() noexcept;

  /** @brief `RELOCO_ASSERT`s `index < slot_count()`. */
  [[nodiscard]] static RELOCO_API tls_destroy_fn destroy_for(std::size_t index) noexcept;

private:
  static inline std::atomic<std::size_t> count_{0};
  RELOCO_UNSAFE("indexed only by slot ids below RELOCO_TLS_MAX_SLOTS")
  static inline tls_destroy_fn destroy_fns_[RELOCO_TLS_MAX_SLOTS] = {};
  // `reloco::spin_lock` -- already the OS-customizable backend (see
  // `RELOCO_SPIN_LOCK_BACKEND_CUSTOM` in spin_lock.hpp), not hardwired to
  // the freestanding `std::atomic<bool>` default; no separate Lock
  // template parameter is needed on this process-wide singleton table.
  static inline spin_lock lock_{};
};

} // namespace detail

/**
 * @brief See the file-level doc comment. Assigns @p T, @p Tag's global
 * slot index exactly once -- via `once_lock<std::size_t>`, never a
 * function-local "magic" static (some bare-metal C++ runtimes have no
 * guard-variable support at all) -- registering the `~T()` + deallocate
 * cleanup thunk `detail::tls_slot_table` needs into it at the same time.
 */
template <typename T, typename Tag> class tls_slot_index {
public:
  [[nodiscard]] static std::size_t get() noexcept {
    return slot().get_or_init([]() noexcept { return detail::tls_slot_table::register_slot(&destroy); });
  }

private:
  RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY
  static void destroy(void *ptr, allocator_ref alloc) noexcept {
    RELOCO_UNSAFE("ptr is a T that allocate_value made through alloc for this slot's type (destroy is registered per "
                  "type), freed once when its slot is cleared") {
      auto *p = static_cast<T *>(ptr);
      p->~T();
      alloc.deallocate(p, sizeof(T));
    }
  }
  RELOCO_END_ALLOW_USE_AFTER_DESTROY

  // The only access to `slot_`. Out of class and not `inline`, so
  // `RELOCO_TLS_SLOT_INDEX_DECLARE` suppresses it in every module but the
  // owner (see this file's docs).
  [[nodiscard]] static const once_lock<std::size_t> &slot() noexcept;

  static inline const once_lock<std::size_t> slot_{};
};

template <typename T, typename Tag> const once_lock<std::size_t> &tls_slot_index<T, Tag>::slot() noexcept {
  return slot_;
}

/**
 * @brief See the file-level doc comment. One calling context's growable
 * `void *` slot array, indexed directly by `tls_slot_index<T, Tag>::
 * get()`. Neither copyable nor movable (a live @p Lock, e.g.
 * `reloco::mutex`, is not either -- matching `keyed_intrusive_registry`'s
 * own decision for the same reason).
 * @tparam Lock Anything satisfying `lock()`/`unlock()`/`try_lock()`.
 *   Defaults to `null_mutex` -- see the file-level doc comment for when
 *   a real lock is actually needed here.
 * @tparam Growth A `bucket_growth.hpp` strategy (any type exposing
 *   `next_bucket_count(current_buckets, projected_elements,
 *   elements_per_bucket, min_buckets, max_buckets)`), used to size each
 *   grow against `detail::tls_slot_table::slot_count()`. Defaults to
 *   `bucket_growth::doubling_then_ratio`.
 */
template <typename Lock = null_mutex, typename Growth = bucket_growth::doubling_then_ratio> class tls_slot_vector {
public:
  /** @param alloc Allocator used for every allocation this vector ever
   * makes (both its own backing array and every slot value) -- see the
   * file-level doc comment for why this is fixed at construction rather
   * than accepted again per call. */
  explicit constexpr tls_slot_vector(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : alloc_(alloc) {}

  tls_slot_vector(const tls_slot_vector &) = delete;
  tls_slot_vector &operator=(const tls_slot_vector &) = delete;
  tls_slot_vector(tls_slot_vector &&) = delete;
  tls_slot_vector &operator=(tls_slot_vector &&) = delete;

  ~tls_slot_vector() noexcept { clear(); }

  /** @brief The allocator this vector (and every value it currently
   * holds) was created with -- what a caller tearing this vector down
   * from the outside (see `tls_local_slots::clear_current`) needs to
   * free the vector object itself through the correct allocator. */
  [[nodiscard]] constexpr allocator_ref allocator() const & noexcept { return alloc_; }

  /**
   * @brief Runs every currently populated slot's destroy thunk (via
   * `detail::tls_slot_table::destroy_for`), then frees this vector's own
   * backing array. Safe to call more than once (a no-op once already
   * empty/never populated). See the file-level doc comment: the caller
   * decides when this runs -- nothing here is triggered automatically.
   */
  void clear() const & noexcept {
    unique_lock<Lock> locked(lock_);
    RELOCO_ASSERT(visits_ == nullptr, "reloco::tls_slot_vector::clear: called from a function given to `with`");
    void **slots = slots_;
    std::size_t capacity = capacity_;
    slots_ = nullptr;
    capacity_ = 0;
    locked.unlock();

    if (slots == nullptr)
      return;
    for (std::size_t i = 0; i < capacity; ++i) {
      RELOCO_UNSAFE(
          "slots_ holds capacity_ pointers, each null or a T this vector allocated through alloc_ for the slot's type; "
          "i < capacity (the loop bound), and destroy_for(i) is the destroyer registered for slot i's type") {
        if (slots[i] != nullptr)
          detail::tls_slot_table::destroy_for(i)(slots[i], alloc_);
      }
    }
    RELOCO_UNSAFE("slots was allocated through alloc_ with capacity * sizeof(void *) bytes, and is freed once, here") {
      alloc_.deallocate(slots, capacity * sizeof(void *));
    }
  }

  /**
   * @brief Grows this vector's slot array, if needed, so it can hold at
   * least @p min_capacity slots -- without any later `get_or_create`/
   * `set` call needing to grow (and therefore allocate) at all, as long
   * as every `(T, Tag)` pair ever used against this vector was already
   * registered (via `tls_slot_index<T, Tag>::get()`, e.g. by touching it
   * through any `tls_slot_vector`/`tls_local_slots` instance at least
   * once) before this call.
   *
   * Exists for a per-CPU `tls_slot_vector` (see the file-level doc
   * comment's per-CPU/`reloco::spin_lock` guidance): its final capacity
   * -- the number of CPUs -- is already known once the boot processor
   * has discovered the topology, and can be reserved once, single-
   * threaded, before any AP (secondary CPU) is started. Doing so here
   * means no `get_or_create`/`set` call reached later from an AP running
   * with preemption disabled ever needs to grow this array (and
   * therefore never needs to call into `allocator()`, however briefly
   * unlocked, from that context) -- entirely sidestepping the
   * preemption-disabled/allocation-ordering concern that guidance
   * describes, rather than merely handling it correctly.
   */
  [[nodiscard]] result<void> reserve(std::size_t min_capacity) const & noexcept {
    if (min_capacity == 0)
      return {};
    unique_lock<Lock> locked(lock_);
    return ensure_capacity(locked, min_capacity - 1);
  }

  /**
   * @brief Runs `f(T &)` on this context's `(T, Tag)` value with the lock held, and returns what @p f returns. Fails
   * with `error::not_found` if there is no value yet. @p f may use other slots if @p Lock is a `null_mutex`; using
   * the same slot, or `clear`, is a bug and asserts.
   */
  template <typename T, typename Tag, typename F, typename R = std::invoke_result_t<F, T &>>
  [[nodiscard]] result<R> with(F &&f) const & noexcept {
    const std::size_t index = tls_slot_index<T, Tag>::get();
    unique_lock<Lock> locked(lock_);
    auto value = locate<T>(index);
    if (!value)
      return reloco::unexpected(value.error());
    return visit<R>(index, *value, std::forward<F>(f));
  }

  /**
   * @brief Like `with`, but first creates the value from @p initial if there is none. Fails only if `allocator()`
   * fails to grow the slot array or to allocate the value; both run without the lock.
   */
  template <typename T, typename Tag, typename F, typename R = std::invoke_result_t<F, T &>>
  [[nodiscard]] result<R> with_or_create(T initial, F &&f) const & noexcept {
    const std::size_t index = tls_slot_index<T, Tag>::get();
    spare_value<T> spare(alloc_); // freed after the lock is released
    unique_lock<Lock> locked(lock_);
    auto value = locate_or_create(locked, spare, index, std::move(initial));
    if (!value)
      return reloco::unexpected(value.error());
    return visit<R>(index, *value, std::forward<F>(f));
  }

  /**
   * @brief This context's `(T, Tag)` value, for a caller with exclusive access to the vector (Rust's
   * `Mutex::get_mut`): the reference outlives the lock. Fails with `error::not_found` if there is no value yet.
   */
  template <typename T, typename Tag> [[nodiscard]] result<T &> try_find() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the vector is borrowed exclusively, so nobody else reaches the value") {
      return try_find_unguarded<T, Tag>();
    }
  }

  /** @brief Like `try_find`, but first creates the value from @p initial if there is none; see `with_or_create`. */
  template <typename T, typename Tag>
  [[nodiscard]] result<T &> get_or_create(T initial = T{}) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the vector is borrowed exclusively, so nobody else reaches the value") {
      return get_or_create_unguarded<T, Tag>(std::move(initial));
    }
  }

  /** @brief `try_find` through a shared vector: only the lookup is locked, not the use of the value. */
  template <typename T, typename Tag>
  [[nodiscard]] RELOCO_UNSAFE("callers are the only ones using this slot's value, and nobody erases, sets or clears it "
                              "meanwhile") result<T &> try_find_unguarded() const & noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t index = tls_slot_index<T, Tag>::get();
    unique_lock<Lock> locked(lock_);
    return locate<T>(index);
  }

  /** @brief `get_or_create` through a shared vector; see `try_find_unguarded`. */
  template <typename T, typename Tag>
  [[nodiscard]] RELOCO_UNSAFE("callers are the only ones using this slot's value, and nobody erases, sets or clears it "
                              "meanwhile") result<T &> get_or_create_unguarded(T initial) const & noexcept
      RELOCO_LIFETIMEBOUND {
    const std::size_t index = tls_slot_index<T, Tag>::get();
    spare_value<T> spare(alloc_); // freed after the lock is released
    unique_lock<Lock> locked(lock_);
    return locate_or_create(locked, spare, index, std::move(initial));
  }

  /** @brief Stores @p value, creating the slot's value first if there is none; see `with_or_create`. */
  template <typename T, typename Tag> [[nodiscard]] result<void> set(T value) const & noexcept {
    const std::size_t index = tls_slot_index<T, Tag>::get();
    spare_value<T> spare(alloc_); // freed after the lock is released
    unique_lock<Lock> locked(lock_);
    if (auto found = locate<T>(index); found) {
      const visit_scope scope(*this, index); // the assignment runs T's code
      *found = std::move(value);
      return {};
    }
    auto created = locate_or_create(locked, spare, index, std::move(value));
    if (!created)
      return reloco::unexpected(created.error());
    if (T *unused = spare.get(); unused != nullptr) { // another caller stored one first: overwrite it
      const visit_scope scope(*this, index);
      RELOCO_UNSAFE("spare holds the value until this function returns") { *created = std::move(*unused); }
    }
    return {};
  }

  /** @brief Destroys and deallocates this context's `(T, Tag)` value.
   * Fails with `error::not_found` if absent. */
  template <typename T, typename Tag> [[nodiscard]] result<void> erase() const & noexcept {
    const std::size_t index = tls_slot_index<T, Tag>::get();
    spare_value<T> removed(alloc_); // freed after the lock is released
    unique_lock<Lock> locked(lock_);
    auto found = locate<T>(index);
    if (!found)
      return reloco::unexpected(found.error());
    RELOCO_UNSAFE("slots_ holds capacity_ pointers, each null or a T this vector made for that slot's type; index < "
                  "capacity_ and lock_ is held; the value leaves its slot, so removed is its only owner") {
      slots_[index] = nullptr;
      removed.hold(&*found);
    }
    return {};
  }

  allocator_ref allocator() const && = delete;
  void clear() && = delete;
  result<void> reserve(std::size_t min_capacity) && = delete;
  template <typename T, typename Tag, typename F> void with(F &&f) && = delete;
  template <typename T, typename Tag, typename F> void with_or_create(T initial, F &&f) && = delete;
  template <typename T, typename Tag> result<T &> try_find() && = delete;
  template <typename T, typename Tag> result<T &> get_or_create(T initial = T{}) && = delete;
  template <typename T, typename Tag> result<void> set(T value) && = delete;
  template <typename T, typename Tag> result<void> erase() && = delete;

private:
  /** @brief A value outside its slot: one that another caller's made unnecessary, or an erased one. Frees it. */
  template <typename T> class RELOCO_OWNER spare_value {
  public:
    explicit spare_value(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}
    spare_value(const spare_value &) = delete;
    spare_value &operator=(const spare_value &) = delete;
    RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY
    ~spare_value() noexcept {
      if (value_ == nullptr)
        return;
      RELOCO_UNSAFE("hold was given sole ownership of a T that locate_or_create made through alloc_") {
        value_->~T();
        alloc_.deallocate(value_, sizeof(T));
      }
    }
    RELOCO_END_ALLOW_USE_AFTER_DESTROY

    RELOCO_UNSAFE("callers pass, once, a T from alloc_ that nothing else owns") void hold(T *value) noexcept {
      value_ = value;
    }
    [[nodiscard]] T *get() const noexcept RELOCO_LIFETIMEBOUND { return value_; }

  private:
    allocator_ref alloc_;
    T *value_ = nullptr;
  };

  /** @brief Marks a slot as lent to a function, on the stack of the call that lends it. Used with `lock_` held. */
  class RELOCO_POINTER visit_scope {
  public:
    visit_scope(const tls_slot_vector &vector RELOCO_LIFETIMEBOUND, std::size_t index) noexcept
        : vector_(vector), outer_(vector.visits_), index_(index) {
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdangling-pointer" // GCC does not see that the destructor takes it back
#endif
      RELOCO_UNSAFE("this object leaves the list in its destructor, before the vector or the lock can go") {
        vector.visits_ = this;
      }
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 12
#pragma GCC diagnostic pop
#endif
    }
    ~visit_scope() noexcept { vector_.visits_ = outer_; }
    visit_scope(const visit_scope &) = delete;
    visit_scope &operator=(const visit_scope &) = delete;

    [[nodiscard]] bool covers(std::size_t index) const noexcept {
      for (const visit_scope *v = this; v != nullptr;) {
        RELOCO_UNSAFE("the scopes on the list are live: each belongs to a call that has not returned") {
          if (v->index_ == index)
            return true;
          v = v->outer_;
        }
      }
      return false;
    }

  private:
    const tls_slot_vector &vector_;
    const visit_scope *outer_;
    std::size_t index_;
  };

  /** @brief The value in slot @p index. Callers hold `lock_`. */
  template <typename T> [[nodiscard]] result<T &> locate(std::size_t index) const noexcept RELOCO_LIFETIMEBOUND {
    // A vector that threads share hands its values from one to another.
    static_assert(!is_sync_v<Lock> || is_send_v<T>, "tls_slot_vector: with a real lock, T must be Send");
    RELOCO_UNSAFE("visits_ is null or the newest live visit_scope") {
      RELOCO_ASSERT(visits_ == nullptr || !visits_->covers(index),
                    "reloco::tls_slot_vector: the function given to `with` used its own slot");
    }
    if (index >= capacity_)
      return reloco::unexpected(error::not_found);
    RELOCO_UNSAFE("slots_ holds capacity_ pointers, each null or a T this vector made for that slot's type; index < "
                  "capacity_ and lock_ is held") {
      if (slots_[index] == nullptr)
        return reloco::unexpected(error::not_found);
      return *static_cast<T *>(slots_[index]);
    }
  }

  /**
   * @brief Finds or makes the value in slot @p index. @p locked holds `lock_` on entry and on return, but not while
   * allocating; @p spare takes a value that turned out not to be needed.
   */
  template <typename T>
  [[nodiscard]] result<T &> locate_or_create(unique_lock<Lock> &locked, spare_value<T> &spare, std::size_t index,
                                             T initial) const noexcept RELOCO_LIFETIMEBOUND {
    if (auto found = locate<T>(index); found)
      return *found;
    locked.unlock(); // the allocation may block or sleep
    auto created = allocate_value(std::move(initial));
    locked.lock();
    if (!created)
      return reloco::unexpected(created.error());
    RELOCO_UNSAFE("allocate_value just made it through alloc_, and nothing else refers to it") { spare.hold(*created); }

    if (auto grown = ensure_capacity(locked, index); !grown)
      return reloco::unexpected(grown.error());
    if (auto raced = locate<T>(index); raced) // another caller may have made one meanwhile
      return *raced;
    RELOCO_UNSAFE("slots_ holds capacity_ pointers, each null or a T this vector made for that slot's type; index < "
                  "capacity_ and lock_ is held; the slot is empty and takes the value over from spare") {
      slots_[index] = *created;
      spare.hold(nullptr);
      return **created;
    }
  }

  /** @brief Calls @p f on the value in slot @p index. Callers hold `lock_`. */
  template <typename R, typename T, typename F>
  [[nodiscard]] result<R> visit(std::size_t index, T &value, F &&f) const noexcept {
    static_assert(!std::is_reference_v<R> && !std::is_pointer_v<R>,
                  "tls_slot_vector: the function must not return a reference or pointer");
    const visit_scope scope(*this, index);
    if constexpr (std::is_void_v<R>) {
      std::forward<F>(f)(value);
      return {};
    } else {
      return result<R>(std::forward<F>(f)(value));
    }
  }

  /**
   * @brief Makes `index < capacity_`, sizing the array for every slot registered so far, not only this one. @p locked
   * holds `lock_` on entry and on return, but not while allocating or freeing: so it checks again each time, as
   * another caller may have grown or cleared the vector.
   */
  [[nodiscard]] result<void> ensure_capacity(unique_lock<Lock> &locked, std::size_t index) const noexcept {
    while (index >= capacity_) {
      const std::size_t old_capacity = capacity_;
      locked.unlock();
      const std::size_t needed = (std::max)(detail::tls_slot_table::slot_count(), index + 1);
      std::size_t unused_capacity = growth_.next_bucket_count(old_capacity, needed, /*elements_per_bucket=*/1,
                                                              /*min_buckets=*/1, /*max_buckets=*/RELOCO_TLS_MAX_SLOTS);
      RELOCO_ASSERT(unused_capacity > index && unused_capacity <= RELOCO_TLS_MAX_SLOTS,
                    "reloco::tls_slot_vector: more slots than RELOCO_TLS_MAX_SLOTS");
      RELOCO_UNSAFE("the new block holds unused_capacity pointers; under lock_ it takes over the old slots, the rest "
                    "nulled, unless the array became as large meanwhile; the block left over is freed with its size") {
        auto block = alloc_.allocate(unused_capacity * sizeof(void *), alignof(void *));
        locked.lock();
        if (!block)
          return reloco::unexpected(block.error());
        auto *unused = static_cast<void **>(block->ptr);
        if (unused_capacity > capacity_) {
          std::copy_n(slots_, capacity_, unused);
          std::fill_n(unused + capacity_, unused_capacity - capacity_, nullptr);
          std::swap(slots_, unused);
          std::swap(capacity_, unused_capacity);
        }
        if (unused != nullptr) {
          locked.unlock();
          alloc_.deallocate(unused, unused_capacity * sizeof(void *));
          locked.lock();
        }
      }
    }
    return {};
  }

  template <typename T> [[nodiscard]] result<T *> allocate_value(T value) const noexcept {
    RELOCO_UNSAFE("the block has room and alignment for one T, which is constructed in it; its owner frees it with "
                  "the same size") {
      auto block = alloc_.allocate(sizeof(T), alignof(T));
      if (!block)
        return reloco::unexpected(block.error());
      return ::new (block->ptr) T(std::move(value));
    }
  }

  allocator_ref alloc_;
  RELOCO_UNSAFE("a lock: it synchronizes itself")
  RELOCO_NO_UNIQUE_ADDRESS mutable Lock lock_{};
  RELOCO_NO_UNIQUE_ADDRESS Growth growth_{};
  RELOCO_UNSAFE("changed only by the holder of lock_") mutable void **slots_ = nullptr;
  RELOCO_UNSAFE("changed only by the holder of lock_") mutable std::size_t capacity_ = 0;
  /// The slots lent to functions given to `with`, newest first.
  RELOCO_UNSAFE("changed only by the holder of lock_") mutable const visit_scope *visits_ = nullptr;
};

/** @brief Shared between threads when its lock is a real one; the vector then takes only Send values. */
template <typename Lock, typename Growth>
struct RELOCO_UNSAFE("the slots are reached only by the lock's holder, and hold Send values (see locate)")
    is_sync<tls_slot_vector<Lock, Growth>> : std::bool_constant<is_sync_v<Lock>> {};

/**
 * @brief See the file-level doc comment: the trait an OS/porting layer
 * must specialize (for its own `Tag`) to plug `tls_local_slots<..., Tag>`
 * into its own per-thread/per-task storage -- exactly one pointer-sized
 * slot per calling context, nothing else.
 */
template <typename Tag> struct tls_local_state_traits;

#if !defined(RELOCO_KERNEL)
/**
 * @brief Hosted default specialization (`Tag = void`): a plain C++11
 * `thread_local void *`. Only defined when `RELOCO_KERNEL` is not set --
 * a kernel/bare-metal port (which this whole file exists for) has no
 * business getting a hosted `thread_local` fallback handed to it for
 * free; it must always supply its own `tls_local_state_traits<Tag>`
 * specialization, for whatever `Tag` it passes to `tls_local_slots`,
 * against its own per-thread/per-task storage.
 *
 * Its accessors are `RELOCO_API` (tls_slot_vector.ipp), so every shared
 * object finds the calling thread's one slot vector.
 */
template <> struct RELOCO_EXPORT tls_local_state_traits<void> {
  [[nodiscard]] static RELOCO_API void *get() noexcept;
  static RELOCO_API void set(void *ptr RELOCO_REQUIRE_STATIC) noexcept;

private:
  static inline thread_local void *ptr_ = nullptr;
};
#endif // !RELOCO_KERNEL

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "tls_slot_vector.ipp"
#endif

/**
 * @brief See the file-level doc comment. Lazily creates exactly one
 * `tls_slot_vector<Lock, Growth>` per calling context (published through
 * `tls_local_state_traits<Tag>`) and forwards every call to it.
 * @tparam Tag Selects which `tls_local_state_traits<Tag>` specialization
 *   provides this calling context's storage slot; defaults to `void`
 *   (the hosted `thread_local` specialization above).
 */
template <typename Lock = null_mutex, typename Growth = bucket_growth::doubling_then_ratio, typename Tag = void>
class tls_local_slots {
public:
  using slot_vector = tls_slot_vector<Lock, Growth>;

  tls_local_slots() = delete; // namespacing only -- every member is static, never instantiated.

  /** @brief See `tls_slot_vector::with`. Fails with `error::not_found` if this context never created a `(T, Tag2)`
   * value (or never created a vector at all yet). */
  template <typename T, typename Tag2, typename F, typename R = std::invoke_result_t<F, T &>>
  [[nodiscard]] static result<R> with(F &&f) noexcept {
    const slot_vector *vec = current();
    if (vec == nullptr)
      return reloco::unexpected(error::not_found);
    RELOCO_UNSAFE("vec is this context's live slot vector; f cannot free it, as clear_current asserts that no slot "
                  "is lent") {
      return vec->template with<T, Tag2>(std::forward<F>(f));
    }
  }

  /** @brief See `tls_slot_vector::with_or_create`; lazily creates this context's vector itself (through @p alloc)
   * first, if needed. */
  template <typename T, typename Tag2, typename F, typename R = std::invoke_result_t<F, T &>>
  [[nodiscard]] static result<R>
  with_or_create(T initial, F &&f, allocator_ref alloc RELOCO_REQUIRE_STATIC = default_allocator()) noexcept {
    auto vec = ensure_vector(alloc);
    if (!vec)
      return reloco::unexpected(vec.error());
    RELOCO_UNSAFE("vec is this context's live slot vector; f cannot free it, as clear_current asserts that no slot "
                  "is lent") {
      return (*vec)->template with_or_create<T, Tag2>(std::move(initial), std::forward<F>(f));
    }
  }

  /** @brief This context's value, not guarded against the other operations: for ports that hand it out themselves. */
  template <typename T, typename Tag2>
  [[nodiscard]] RELOCO_UNSAFE("callers use one reference to the value at a time, and do not erase, set or clear it "
                              "meanwhile") static result<T &> try_find_unguarded() noexcept {
    const slot_vector *vec = current();
    if (vec == nullptr)
      return reloco::unexpected(error::not_found);
    RELOCO_UNSAFE("vec is this context's live slot vector; the rest is this function's contract") {
      return vec->template try_find_unguarded<T, Tag2>();
    }
  }

  /** @brief Like `try_find_unguarded`, but creates the value, and the vector, if needed; see `with_or_create`. */
  template <typename T, typename Tag2>
  [[nodiscard]] RELOCO_UNSAFE(
      "callers use one reference to the value at a time, and do not erase, set or clear it "
      "meanwhile") static result<T &> get_or_create_unguarded(T initial = T{},
                                                              allocator_ref alloc RELOCO_REQUIRE_STATIC =
                                                                  default_allocator()) noexcept {
    auto vec = ensure_vector(alloc);
    if (!vec)
      return reloco::unexpected(vec.error());
    RELOCO_UNSAFE("vec is this context's live slot vector; the rest is this function's contract") {
      return (*vec)->template get_or_create_unguarded<T, Tag2>(std::move(initial));
    }
  }

  /** @brief See `tls_slot_vector::set`; lazily creates this context's
   * vector itself (through @p alloc) first, if needed. */
  template <typename T, typename Tag2>
  [[nodiscard]] static result<void> set(T value,
                                        allocator_ref alloc RELOCO_REQUIRE_STATIC = default_allocator()) noexcept {
    auto vec = ensure_vector(alloc);
    if (!vec)
      return reloco::unexpected(vec.error());
    RELOCO_UNSAFE("vec is this context's live slot vector, created or found by ensure_vector") {
      return (*vec)->template set<T, Tag2>(std::move(value));
    }
  }

  /** @brief Fails with `error::not_found` if this context never created
   * a `(T, Tag2)` value (or never created a vector at all yet). */
  template <typename T, typename Tag2> [[nodiscard]] static result<void> erase() noexcept {
    slot_vector *vec = current();
    if (vec == nullptr)
      return reloco::unexpected(error::not_found);
    return vec->template erase<T, Tag2>();
  }

  /**
   * @brief Runs every populated slot's destructor for *this calling
   * context's* vector, then frees the vector object itself (through the
   * exact allocator it was created with -- `slot_vector::allocator()`,
   * so the caller does not need to remember/pass one) and resets
   * `tls_local_state_traits<Tag>`'s stored pointer to `nullptr`. A no-op
   * if this context never created a vector in the first place.
   *
   * **The caller is entirely responsible for calling this at whatever
   * point it already detects the underlying thread/task is going away**
   * -- see the file-level doc comment.
   */
  static void clear_current() noexcept {
    slot_vector *vec = current();
    if (vec == nullptr)
      return;
    RELOCO_UNSAFE("vec is this context's live slot vector, allocated through its own allocator by ensure_vector; it is "
                  "destroyed and freed once, here, as the context ends") {
      allocator_ref alloc = vec->allocator();
      vec->clear();
      vec->~slot_vector();
      alloc.deallocate(vec, sizeof(slot_vector));
      tls_local_state_traits<Tag>::set(nullptr);
    }
  }

private:
  [[nodiscard]] static slot_vector *current() noexcept {
    RELOCO_UNSAFE("the per-context pointer holds null or the slot_vector that ensure_vector stored for this Tag") {
      return static_cast<slot_vector *>(tls_local_state_traits<Tag>::get());
    }
  }

  [[nodiscard]] static result<slot_vector *>
  ensure_vector(allocator_ref alloc RELOCO_LIFETIMEBOUND RELOCO_REQUIRE_STATIC) noexcept {
    slot_vector *vec = current();
    if (vec != nullptr)
      return vec;
    RELOCO_UNSAFE("the block has room and alignment for a slot_vector, which is constructed in it and stored as this "
                  "context's vector") {
      auto block = alloc.allocate(sizeof(slot_vector), alignof(slot_vector));
      if (!block)
        return reloco::unexpected(block.error());
      auto *created = ::new (block->ptr) slot_vector(alloc);
      tls_local_state_traits<Tag>::set(created);
      return created;
    }
  }
};

} // namespace reloco

/**
 * @def RELOCO_TLS_SLOT_INDEX_DECLARE_API(api, T, Tag)
 * @brief Declares `reloco::tls_slot_index<T, Tag>` as owned by one module,
 * so every shared object uses the same slot index for `(T, Tag)`. Put it in
 * the header defining `Tag`, before any use. Same contract as
 * tls_provider.hpp's `RELOCO_TLS_DECLARE_API` (@p api is used on Windows
 * only).
 */
/**
 * @def RELOCO_TLS_SLOT_INDEX_DEFINE_API(api, T, Tag)
 * @brief Instantiates `reloco::tls_slot_index<T, Tag>` in the one module
 * that owns it. Use in exactly one translation unit, after the declaration.
 */
/**
 * @def RELOCO_TLS_SLOT_INDEX_DECLARE(T, Tag)
 * @brief The `_API` form without an `api` (a no-op on Windows).
 */
/**
 * @def RELOCO_TLS_SLOT_INDEX_DEFINE(T, Tag)
 * @brief The `_API` form without an `api` (a no-op on Windows).
 */
#if defined(_WIN32)
#define RELOCO_DETAIL_TLS_SLOT_INDEX_MEMBER(how, api, T, Tag)                                                          \
  how(api, const reloco::once_lock<std::size_t> &reloco::tls_slot_index<T, Tag>::slot() noexcept)
#define RELOCO_TLS_SLOT_INDEX_DECLARE_API(api, T, Tag)                                                                 \
  RELOCO_DETAIL_SLOT_MARK_DECLARED(reloco::tls_slot_index<T, Tag>);                                                    \
  RELOCO_DETAIL_TLS_SLOT_INDEX_MEMBER(RELOCO_DETAIL_SLOT_EXTERN_MEMBER, api, T, Tag)
#define RELOCO_TLS_SLOT_INDEX_DEFINE_API(api, T, Tag)                                                                  \
  RELOCO_DETAIL_SLOT_REQUIRE_DECLARED("RELOCO_TLS_SLOT_INDEX_DEFINE_API", reloco::tls_slot_index<T, Tag>);             \
  RELOCO_DETAIL_TLS_SLOT_INDEX_MEMBER(RELOCO_DETAIL_SLOT_INSTANTIATE_MEMBER, api, T, Tag)
#define RELOCO_TLS_SLOT_INDEX_DECLARE(T, Tag) static_assert(true, "no-op on Windows, see _API")
#define RELOCO_TLS_SLOT_INDEX_DEFINE(T, Tag) static_assert(true, "no-op on Windows, see _API")
#else
#define RELOCO_TLS_SLOT_INDEX_DECLARE_API(api, T, Tag) RELOCO_DETAIL_SLOT_DECLARE(class, reloco::tls_slot_index<T, Tag>)
#define RELOCO_TLS_SLOT_INDEX_DEFINE_API(api, T, Tag)                                                                  \
  RELOCO_DETAIL_SLOT_DEFINE(class, "RELOCO_TLS_SLOT_INDEX_DEFINE", reloco::tls_slot_index<T, Tag>)
#define RELOCO_TLS_SLOT_INDEX_DECLARE(T, Tag) RELOCO_TLS_SLOT_INDEX_DECLARE_API(, T, Tag)
#define RELOCO_TLS_SLOT_INDEX_DEFINE(T, Tag) RELOCO_TLS_SLOT_INDEX_DEFINE_API(, T, Tag)
#endif
