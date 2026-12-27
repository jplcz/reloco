// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls_provider.hpp
 * @brief Tag-differentiated, fallible, allocator-aware thread-local
 * storage provider framework.
 *
 * Ported from `microfmt/include/microfmt/detail/tls_provider.hpp`
 * (`MICROFMT_TLS_*` -> `RELOCO_TLS_*`, `MICROFMT_API_CLASS`/raw
 * `RELOCO_TRAP()` calls -> `RELOCO_ASSERT` with a message, matching
 * `reloco/detail/assert.hpp`'s own idiom), then reworked into a public
 * reloco API: every `get()`/`set()` now takes an `allocator_ref` (default
 * `default_allocator()`) and returns `reloco::result<...>` instead of
 * asserting/`new`-ing unconditionally, matching the rest of the library's
 * fallible-construction protocol (`concepts.hpp`/`construction_helpers.hpp`).
 * Storage is uniquely differentiated by both the stored type @p T and a
 * unique tag type @p Tag, so `tls_provider<int, struct foo_tag>` and
 * `tls_provider<int, struct bar_tag>` are two independent per-thread slots.
 *
 * - **`RELOCO_TLS_MODEL_THREAD_LOCAL`** (default): backed by C++11
 *   `thread_local`. Portable to any hosted C++17 target; requires no
 *   extra header; never actually fails (no allocation happens), but keeps
 *   the same fallible, allocator-accepting signature as every other model
 *   for source-level portability between them.
 * - **`RELOCO_TLS_MODEL_PTHREAD`**: backed by `pthread_key_create`/
 *   `pthread_getspecific`/`pthread_setspecific`, for POSIX targets that
 *   for whatever reason want to avoid compiler `thread_local` support
 *   (e.g. matching an existing pthread-only codebase). The one-time key
 *   creation every specialization shares (`detail::tls_key_holder<Tag>`)
 *   is guarded by a `futex.hpp` `futex_word` rather than `pthread_once`:
 *   a `compare_exchange` picks a single winner thread to call
 *   `pthread_key_create`, every other concurrent caller blocks via
 *   `futex_wait` until the winner publishes the outcome and wakes them
 *   via `futex_wake_all` -- same "run exactly once, even if it fails"
 *   contract `pthread_once` itself provides. Three internal
 *   specializations pick the cheapest representation for a given `T`:
 *     - a raw pointer (`T *`) stored directly as the key's value -- no
 *       heap allocation, `get()`/`set()` can only fail if the underlying
 *       one-time `pthread_key_create` call itself fails
 *       (`error::resource_exhausted`);
 *     - a small trivial value bit-packed into the key's `void *` slot --
 *       likewise zero heap allocation, same failure mode as above;
 *     - anything else: a `T` heap-allocated (via the `allocator_ref`
 *       passed to `get()`/`set()`, *not* `new`) alongside the very same
 *       `allocator_ref` it was allocated with, so the `pthread_key_create`
 *       destructor that runs on thread exit can deallocate it correctly
 *       through that same allocator regardless of which allocator any
 *       particular `set()`/`get()` call used. Can additionally fail with
 *       whatever `error` the allocator itself reports.
 * - **`RELOCO_TLS_MODEL_OS`**: `#include`s a fixed path,
 *   `detail/porting/tls_provider.hpp`, right at the point the built-in
 *   models above define `template <typename T, typename Tag> struct
 *   tls_provider`, instead of the built-in models -- the same
 *   fixed-include mechanism `mutex.hpp`/`thread.hpp`/`spin_lock.hpp` use
 *   for their own `_CUSTOM` backends (see `mutex.hpp` for the full
 *   rationale: it makes correctness independent of where else the
 *   application includes its replacement from). A kernel/RTOS port
 *   supplies one generic `tls_provider<T, Tag>` definition -- for every
 *   `T`/`Tag`, exactly like `RELOCO_TLS_MODEL_PTHREAD` does with its own
 *   `pthread_key_t`-per-`Tag` mechanism -- backed by its own
 *   per-task/per-thread storage (a TCB field, a scheduler-provided slot,
 *   ...), matching the escape hatch `RELOCO_MUTEX_BACKEND_CUSTOM`/
 *   `RELOCO_THREAD_BACKEND_CUSTOM`/`RELOCO_SPIN_LOCK_BACKEND_CUSTOM`
 *   provide elsewhere (see `mutex.hpp`/`thread.hpp`/`spin_lock.hpp`).
 *   `detail/porting/tls_provider.hpp` does not ship in this repository
 *   (only `detail/porting/tls_provider.template.hpp`, an unused
 *   documentation-only scaffold, does); supply your own, most
 *   conveniently through the `JPLCZ_RELOCO_PORTING_HEADERS` CMake
 *   variable (see `CMakeLists.txt`), which copies it into that exact path
 *   and defines `RELOCO_TLS_MODEL=RELOCO_TLS_MODEL_OS` automatically.
 * - **`RELOCO_TLS_MODEL_SINGLE`**: a single, global (not actually
 *   per-thread) static instance -- for a single-threaded build that still
 *   wants to link against code written against the `tls_provider<T, Tag>`
 *   interface. Never actually fails, same rationale as
 *   `RELOCO_TLS_MODEL_THREAD_LOCAL` above.
 *
 * `get()` returns `result<T &>` rather than
 * `result<T &>` (`expected<T, E>` requires its value type to be nothrow
 * move constructible, which no reference type satisfies) wherever the
 * model has genuine addressable per-thread storage to reference
 * (`THREAD_LOCAL`, `SINGLE`, `OS`, and the `PTHREAD` heap-allocated
 * specialization); the `PTHREAD` raw-pointer/small-trivial
 * specializations have no such addressable storage (the value lives only
 * as a bit pattern inside the key itself), so their `get()` returns
 * `result<T>` by value instead.
 *
 * Win32 Fiber-Local-Storage support (microfmt's `MICROFMT_TLS_MODEL_
 * WIN32`) is deliberately not ported here, matching `mutex.hpp`/
 * `thread.hpp`'s own decision to leave native Win32 backends out for now;
 * a Win32 target can supply its own model via `RELOCO_TLS_MODEL_OS`.
 *
 * @code
 * // reloco_user_config.hpp
 * #define RELOCO_TLS_MODEL RELOCO_TLS_MODEL_PTHREAD
 * @endcode
 *
 * @par One slot across shared objects: `RELOCO_TLS_DECLARE`/`RELOCO_TLS_DEFINE`
 * Every model keeps a slot's state in a class template
 * (`tls_provider<T, Tag>`, or `detail::tls_key_holder<Tag>`'s
 * key under `RELOCO_TLS_MODEL_PTHREAD`). Under `-fvisibility=hidden`, each
 * shared object that uses a slot therefore gets its *own* copy -- a value
 * set from one module is invisible to another, and under the pthread model
 * each module also creates its own `pthread_key_t`. Exporting the template
 * does not help when `Tag` itself is hidden (GCC/Clang give an
 * instantiation the minimum visibility of its template arguments).
 *
 * The two macros give one slot a single owning module instead -- the same
 * split `RELOCO_SHARED`/`RELOCO_SHARED_BUILD` make for reloco's own
 * definitions, but per slot and independent of `RELOCO_SHARED`, so any
 * shared object (a plugin in an otherwise header-only program included)
 * can own a slot every other module binds to:
 *
 * @code
 * // mylib/slots.hpp -- included by every module that uses the slot, and by its owner
 * #include <reloco/tls_provider.hpp>
 * namespace mylib { struct request_ctx_tag {}; struct request_ctx; }
 * RELOCO_TLS_DECLARE(mylib::request_ctx *, mylib::request_ctx_tag);
 *
 * // mylib/slots.cpp -- compiled into exactly one module: the slot's owner (e.g. libmylib.so)
 * #include "slots.hpp"
 * RELOCO_TLS_DEFINE(mylib::request_ctx *, mylib::request_ctx_tag);
 * @endcode
 *
 * - `RELOCO_TLS_DECLARE(T, Tag)` is an `extern template` declaration, with
 *   default visibility, of every class template holding the slot's state
 *   under the active model: no module that sees it instantiates the slot
 *   itself. `RELOCO_TLS_DEFINE(T, Tag)` is the matching explicit
 *   instantiation, so every other module binds to the owner's one slot
 *   (see detail/slot_instance.hpp for why only the declaration carries the
 *   attribute). The definition `static_assert`s that the declaration came
 *   first in its translation unit.
 * - A module that sees the declaration but is not linked against the owner
 *   fails to link (undefined slot symbols) -- never a silently split slot.
 *   The declaration must therefore be visible before any use of the slot:
 *   put it in the header that defines `Tag`, right after it. That includes
 *   a mere call inside an inline function body, which already instantiates
 *   the class. A declaration that comes too late is not an error: GCC only
 *   warns "type attributes ignored after type is already defined"
 *   (`-Wattributes`) and the owner's definition stays hidden, so the
 *   modules link against nothing and fail to load or split the slot.
 * - Use both at global scope (or inside `namespace reloco`): an explicit
 *   instantiation must appear in a namespace enclosing `reloco`. `T` may
 *   be an alias (spell a type containing a comma through one). Neither
 *   ends in `;`: add one at the call site. Declare each `Tag` with exactly
 *   one `T` (under the pthread model every `T` of one `Tag` shares that
 *   `Tag`'s key).
 * - The `RELOCO_TLS_MODEL_THREAD_LOCAL`/`_SINGLE` providers reach their
 *   instance only through a non-inline, out-of-class `slot()` member,
 *   so a module bound to the owner calls the owner's exported `slot()` and
 *   never touches the variable (or, for `thread_local`, its TLS init
 *   function) itself: an inlined direct access to an `extern template`
 *   `thread_local` miscompiles on GCC (a call through a null weak
 *   TLS-init reference). A header-only build still inlines it as usual.
 * - `RELOCO_TLS_MODEL_OS`: a port decides where its slot state lives, and
 *   a kernel port may need more than template instantiations -- a
 *   control block or marker object per slot, a linker-section placement,
 *   a `SYSINIT`. It may therefore define `RELOCO_TLS_MODEL_OS_DECLARE(T,
 *   Tag)` and `RELOCO_TLS_MODEL_OS_DEFINE(T, Tag)` in its
 *   `detail/porting/tls_provider.hpp`; they replace these macros'
 *   expansion entirely and may expand to any sequence of namespace-scope
 *   declarations (without a trailing `;`), such as an explicit
 *   specialization of `tls_provider<T, Tag>` plus the variable it uses
 *   (detail/slot_instance.hpp's `RELOCO_DETAIL_SLOT_*` building blocks are
 *   available to them). Without the hooks, only `tls_provider<T, Tag>`
 *   itself is declared/instantiated, which suffices when the port keeps
 *   all slot state in it (member classes included).
 * - Windows (PE/COFF has no merged symbols, so the owner must export and
 *   every other module import): use `RELOCO_TLS_DECLARE_API(api, T, Tag)`/
 *   `RELOCO_TLS_DEFINE_API(api, T, Tag)`, passing the owning library's
 *   usual export switch (`__declspec(dllexport)` while building it,
 *   `__declspec(dllimport)` elsewhere). On Windows they export only the
 *   slot's out-of-line accessor (`slot()`, or `tls_key_holder<Tag>`'s
 *   `ensure()`/`key()` under the pthread model), never the class: MSVC
 *   rejects a dll interface on `thread_local` data, and MinGW does not
 *   export inline members from an explicit instantiation. On ELF the `_API`
 *   forms ignore `api` and match the plain ones, so portable code uses them
 *   everywhere. The plain forms remain no-ops on Windows. Verified with
 *   MinGW-w64 GCC (run under Wine); MSVC and clang-cl are not verified.
 *
 * Within reloco itself, state owned by the library (park.hpp's parker
 * slot, fault_injection.hpp's root slot) instead sits behind `RELOCO_API`
 * functions in `.ipp` files, which `RELOCO_SHARED` already gives one owner
 * on every platform; these macros are for slots in code without such a
 * build translation unit. `per_cpu_provider.hpp` offers the same pair for
 * per-CPU slots (`RELOCO_PER_CPU_DECLARE`/`RELOCO_PER_CPU_DEFINE`).
 */

#include "allocator.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "detail/slot_instance.hpp"
#include "error.hpp"
#include "lifetime.hpp"

/** @name Thread-Local Storage Models */
/// @{
#define RELOCO_TLS_MODEL_THREAD_LOCAL 0 ///< Standard C++11 `thread_local` storage model.
#define RELOCO_TLS_MODEL_PTHREAD 1      ///< POSIX threads (pthreads) key-based TLS model.
#define RELOCO_TLS_MODEL_OS 2           ///< Custom OS-specific or bare-metal per-task storage model.
#define RELOCO_TLS_MODEL_SINGLE 3       ///< Single-threaded fallback model (one global static instance).
/// @}

#if !defined(RELOCO_TLS_MODEL)
#define RELOCO_TLS_MODEL RELOCO_TLS_MODEL_THREAD_LOCAL
#endif

#if (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_PTHREAD)
#include "futex.hpp"

#include <cstdint>
#include <pthread.h>
#endif

#include <cstring>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>

namespace reloco {

#if (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_THREAD_LOCAL)

/**
 * @brief `thread_local`-backed storage provider.
 * @tparam T Type of the object being stored.
 * @tparam Tag Unique tag distinguishing this storage slot from others of type @p T.
 */
template <typename T, typename Tag> struct tls_provider {
  /**
   * @brief Gets a reference to the calling thread's instance. Never
   * actually fails (no allocation happens); @p alloc is accepted only to
   * keep the same signature as every other `RELOCO_TLS_MODEL`.
   */
  [[nodiscard]] static inline result<T &>
  get([[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    return slot();
  }

  /**
   * @brief Sets the calling thread's instance value. Never actually fails
   * -- see `get()`.
   */
  static inline result<void> set(T value, [[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    slot() = std::move(value);
    return {};
  }

private:
  /** @brief The calling thread's instance. Defined out of class and not
   * `inline`, so `RELOCO_TLS_DECLARE` suppresses it in every non-owning
   * module (see this file's docs). */
  [[nodiscard]] static T &slot() noexcept;
};

template <typename T, typename Tag> T &tls_provider<T, Tag>::slot() noexcept {
  // A local of slot(), not a static member: for a member that needs dynamic initialisation, GCC on Windows emits its
  // TLS init function as an ordinary symbol in every file that uses it, and those do not link together.
  static thread_local T instance = {};
  return instance;
}

#elif (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_PTHREAD)

namespace detail {

namespace pt_helpers {

/** @brief Creates a pthread TSD key, reporting a failure as
 * `error::resource_exhausted` (matching `thread_pthread.ipp`'s own
 * `pthread_create` failure mapping) instead of asserting. */
[[nodiscard]] inline result<void> create_key(pthread_key_t &key, void (*deleter)(void *)) noexcept {
  int rc = 0;
  RELOCO_UNSAFE("key is a live pthread_key_t the call writes; deleter is null or a function taking the stored value") {
    rc = pthread_key_create(&key, deleter);
  }
  if (rc != 0)
    return reloco::unexpected(error::resource_exhausted);
  return {};
}

[[nodiscard]] inline void *get(pthread_key_t key) noexcept { return pthread_getspecific(key); }

inline void set(pthread_key_t key, void *p) noexcept {
  int rc = 0;
  RELOCO_UNSAFE("pthread stores the pointer value only; its meaning belongs to the caller") {
    rc = pthread_setspecific(key, p);
  }
  RELOCO_ASSERT(rc == 0, "pthread_setspecific failed");
}

} // namespace pt_helpers

template <typename U>
constexpr inline bool tls_can_fit_in_pointer_v = std::is_trivial_v<U> && (sizeof(U) <= sizeof(void *));

/** @brief One-time pthread TSD key holder shared by every specialization
 * below: key creation must run exactly once process-wide (per `Tag`), so
 * `state_` (a `futex.hpp` `futex_word`) implements the same "claim the
 * one-time init, block everyone else on it" pattern `once_lock<T>` uses
 * -- `compare_exchange` from `empty` to `initializing` picks a single
 * winner to call `pthread_key_create`, every other concurrent caller
 * blocks on `futex_wait(state_, initializing)` until the winner publishes
 * `ready` and wakes them via `futex_wake_all`. Any `pthread_key_create`
 * failure is stashed in `key_create_failed_` and surfaced through
 * `ensure()`'s `result<void>` from then on (every caller across every
 * thread observes the same outcome, since the attempt itself only ever
 * happens once, matching `pthread_once`'s own "run exactly once even if
 * the routine fails" semantics -- there is deliberately no retry path). */
template <typename Tag> struct tls_key_holder {
  // Out of class and not `inline`, like tls_provider's `slot()`: the only
  // accesses to the static data members below, so `RELOCO_TLS_DECLARE`
  // suppresses them in every module but the slot's owner.
  [[nodiscard]] static result<void> ensure(void (*deleter)(void *)) noexcept;
  [[nodiscard]] static pthread_key_t key() noexcept;

private:
  static constexpr std::uint32_t empty = 0;
  static constexpr std::uint32_t initializing = 1;
  static constexpr std::uint32_t ready = 2;

  static inline futex_word state_ = empty;
  static inline pthread_key_t key_ = 0;
  static inline bool key_create_failed_ = false;
};

template <typename Tag> result<void> tls_key_holder<Tag>::ensure(void (*deleter)(void *)) noexcept {
  std::uint32_t s = state_.load(std::memory_order_acquire);
  if (s != ready) {
    for (;;) {
      std::uint32_t expected = empty;
      if (state_.compare_exchange_strong(expected, initializing, std::memory_order_acq_rel,
                                         std::memory_order_acquire)) {
        RELOCO_UNSAFE("this thread won the empty -> initializing exchange, so it alone writes key_ and "
                      "key_create_failed_ until it publishes ready (release); readers load ready (acquire) first") {
          pthread_key_t key = 0;
          const auto created = pt_helpers::create_key(key, deleter);
          key_ = key;
          key_create_failed_ = !created.has_value();
        }
        state_.store(ready, std::memory_order_release);
        futex_wake_all(state_);
        break;
      }
      if (expected == ready)
        break;
      // expected == initializing: another thread is running create_key(); wait for it to publish `ready`.
      futex_wait(state_, initializing);
    }
  }
  bool failed = false;
  RELOCO_UNSAFE("state_ is ready (acquired above), so key_create_failed_ is written and never changes again") {
    failed = key_create_failed_;
  }
  if (failed)
    return reloco::unexpected(error::resource_exhausted);
  return {};
}

template <typename Tag> pthread_key_t tls_key_holder<Tag>::key() noexcept {
  RELOCO_UNSAFE("callers call ensure() first, which acquires ready, so key_ is written and never changes again") {
    return key_;
  }
}

} // namespace detail

template <typename T, typename Tag, typename Enable = void> struct tls_provider;

/// Specialization for raw pointers (`T *`): the pointer value is stored directly as the key's value, no heap
/// allocation.
template <typename T, typename Tag, typename Enable> struct tls_provider<T *, Tag, Enable> {
  /** @brief Fails only if the one-time `pthread_key_create` call itself
   * fails (`error::resource_exhausted`); @p alloc is unused (no heap
   * allocation for this specialization), accepted only to keep the same
   * signature as every other `RELOCO_TLS_MODEL`/specialization. */
  [[nodiscard]] static inline result<T *> get([[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    auto ensured = key_holder::ensure(nullptr);
    if (!ensured)
      return reloco::unexpected(ensured.error());
    RELOCO_UNSAFE("the key was created by ensure() above, and this thread's value for it is null or what this "
                  "specialization stored: a T * set() stored") {
      return static_cast<T *>(detail::pt_helpers::get(key_holder::key()));
    }
  }

  /** @brief Same failure mode as `get()`. */
  static inline result<void> set(T *value, [[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    auto ensured = key_holder::ensure(nullptr);
    if (!ensured)
      return reloco::unexpected(ensured.error());
    detail::pt_helpers::set(key_holder::key(), value);
    return {};
  }

private:
  using key_holder = detail::tls_key_holder<Tag>;
};

/// Specialization for non-trivial or oversized values: heap-allocated through the caller-supplied allocator.
template <typename T, typename Tag>
struct tls_provider<T, Tag, std::enable_if_t<!std::is_pointer_v<T> && !detail::tls_can_fit_in_pointer_v<T>>> {
  /**
   * @brief Gets a reference to the calling thread's instance, allocating
   * it lazily (through @p alloc, not `new`) if necessary. Fails if the
   * one-time `pthread_key_create` call fails, or if @p alloc's own
   * allocation fails (only possible the first time this thread calls
   * `get()`/`set()` for this `Tag`).
   */
  [[nodiscard]] static result<T &>
  get(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto ensured = key_holder::ensure(&deleter);
    if (!ensured)
      return reloco::unexpected(ensured.error());
    void *ptr = detail::pt_helpers::get(key_holder::key());
    if (!ptr) {
      auto created = allocate_record(alloc);
      if (!created)
        return reloco::unexpected(created.error());
      ptr = *created;
      detail::pt_helpers::set(key_holder::key(), ptr);
    }
    RELOCO_UNSAFE(
        "the key was created by ensure() above, and this thread's value for it is null or what this specialization "
        "stored: a live record this thread allocated, freed only by deleter() at thread exit") {
      return static_cast<record *>(ptr)->value;
    }
  }

  /** @brief Same failure modes as `get()`. */
  static result<void> set(T value, allocator_ref alloc = default_allocator()) noexcept {
    auto ensured = key_holder::ensure(&deleter);
    if (!ensured)
      return reloco::unexpected(ensured.error());
    void *ptr = detail::pt_helpers::get(key_holder::key());
    if (ptr) {
      RELOCO_UNSAFE(
          "the key was created by ensure() above, and this thread's value for it is null or what this specialization "
          "stored: a live record this thread allocated, freed only by deleter() at thread exit") {
        static_cast<record *>(ptr)->value = std::move(value);
      }
      return {};
    }
    auto created = allocate_record(alloc, std::move(value));
    if (!created)
      return reloco::unexpected(created.error());
    detail::pt_helpers::set(key_holder::key(), *created);
    return {};
  }

private:
  using key_holder = detail::tls_key_holder<Tag>;

  /** @brief Heap block holding both the value and the very `allocator_ref`
   * it was allocated with, so `deleter()` (run by pthread on thread exit,
   * given only a `void *`) can deallocate it through the correct
   * allocator regardless of which allocator any particular `set()`/
   * `get()` call passed in. */
  struct record {
    allocator_ref alloc;
    T value;
  };

  template <typename... Args>
  [[nodiscard]] static result<void *> allocate_record(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                      Args &&...args) noexcept {
    RELOCO_UNSAFE("block is fresh, sized and aligned for a record; deleter() destroys and frees it through the "
                  "allocator stored in it") {
      auto block = alloc.allocate(sizeof(record), alignof(record));
      if (!block)
        return reloco::unexpected(block.error());
      return static_cast<void *>(::new (block->ptr) record{alloc, T(std::forward<Args>(args)...)});
    }
  }

  RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY
  static void deleter(void *p) noexcept {
    RELOCO_UNSAFE("pthread calls this once per thread with the non-null record this specialization allocated for "
                  "it; the allocator is copied out before the record is destroyed") {
      auto *rec = static_cast<record *>(p);
      allocator_ref alloc = rec->alloc;
      rec->~record();
      alloc.deallocate(rec, sizeof(record));
    }
  }
  RELOCO_END_ALLOW_USE_AFTER_DESTROY
};

/// Specialization for small trivial values: bit-packed directly into the key's `void *` slot, no heap allocation.
template <typename T, typename Tag>
struct tls_provider<T, Tag, std::enable_if_t<!std::is_pointer_v<T> && detail::tls_can_fit_in_pointer_v<T>>> {
  /** @brief Same failure mode as the raw-pointer specialization's `get()`
   * above (no heap allocation here either). */
  [[nodiscard]] static result<T> get([[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    auto ensured = key_holder::ensure(nullptr);
    if (!ensured)
      return reloco::unexpected(ensured.error());
    T value{};
    void *ptr = detail::pt_helpers::get(key_holder::key());
    RELOCO_UNSAFE("T is trivial and no larger than a pointer (tls_can_fit_in_pointer_v): copies its bytes out of the "
                  "pointer-sized value set() packed") {
      std::memcpy(&value, &ptr, sizeof(T));
    }
    return value;
  }

  /** @brief Same failure mode as `get()`. */
  static result<void> set(T value, [[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    auto ensured = key_holder::ensure(nullptr);
    if (!ensured)
      return reloco::unexpected(ensured.error());
    void *ptr = nullptr;
    RELOCO_UNSAFE("T is trivial and no larger than a pointer (tls_can_fit_in_pointer_v): packs its bytes into a "
                  "pointer-sized value pthread only stores") {
      std::memcpy(&ptr, &value, sizeof(T));
    }
    detail::pt_helpers::set(key_holder::key(), ptr);
    return {};
  }

private:
  using key_holder = detail::tls_key_holder<Tag>;
};

#elif (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_OS)

} // namespace reloco

// See this file's top-level docs and
// `detail/porting/tls_provider.template.hpp` for the exact
// `tls_provider<T, Tag>` shape this must define -- including opening its
// own `namespace reloco { ... }`, exactly like the built-in models above.
#include "detail/porting/tls_provider.hpp"

namespace reloco {

#elif (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_SINGLE)

/**
 * @brief Single-threaded fallback storage provider: one global static instance, not actually per-thread.
 * @tparam T Type of the object being stored.
 * @tparam Tag Unique tag distinguishing this storage slot from others of type @p T.
 */
template <typename T, typename Tag> struct tls_provider {
  /** @brief Gets a reference to the global static instance. Never
   * actually fails -- see the file-level documentation above. */
  [[nodiscard]] static inline result<T &>
  get([[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    return slot();
  }

  /** @brief Sets the global static instance value. Never actually fails
   * -- see `get()`. */
  static inline result<void> set(T value, [[maybe_unused]] allocator_ref alloc = default_allocator()) noexcept {
    slot() = std::move(value);
    return {};
  }

private:
  /** @brief The only access to `instance_`; out of class and not `inline`
   * for the same reason as the `RELOCO_TLS_MODEL_THREAD_LOCAL` provider's. */
  [[nodiscard]] static T &slot() noexcept;

  static inline T instance_ = {};
};

template <typename T, typename Tag> T &tls_provider<T, Tag>::slot() noexcept {
  RELOCO_UNSAFE("RELOCO_TLS_MODEL_SINGLE is chosen only for single-threaded targets, so no other thread reaches "
                "instance_ (not checked: see the per_cpu_provider finding)") {
    T *const at = &instance_;
    return *at;
  }
}

#else
#error "RELOCO_TLS_MODEL not set properly"
#endif

} // namespace reloco

/**
 * @def RELOCO_TLS_DECLARE_API(api, T, Tag)
 * @brief Declares the `reloco::tls_provider<T, Tag>` slot as owned by one
 * module (see `RELOCO_TLS_DEFINE_API`). Put it in the header defining
 * `Tag`, before any use. See this file's "One slot across shared objects"
 * docs.
 *
 * @p api is the owning library's usual export switch, used on Windows only:
 * `__declspec(dllexport)` while building the owner, `__declspec(dllimport)`
 * elsewhere. On ELF it is ignored (the declaration carries default
 * visibility itself), so a portable library passes its own `MYLIB_API`
 * either way.
 */
/**
 * @def RELOCO_TLS_DEFINE_API(api, T, Tag)
 * @brief Defines that slot in the one module that owns it. Use in exactly
 * one translation unit, after the declaration, with the same @p api.
 */
/**
 * @def RELOCO_TLS_DECLARE(T, Tag)
 * @brief `RELOCO_TLS_DECLARE_API` without an `api`: the same on ELF, a
 * no-op on Windows (each DLL keeps its own slot).
 */
/**
 * @def RELOCO_TLS_DEFINE(T, Tag)
 * @brief `RELOCO_TLS_DEFINE_API` without an `api` (no-op on Windows).
 */
#if (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_OS) && defined(RELOCO_TLS_MODEL_OS_DECLARE)
#define RELOCO_TLS_DECLARE_API(api, T, Tag) RELOCO_TLS_MODEL_OS_DECLARE(T, Tag)
#define RELOCO_TLS_DEFINE_API(api, T, Tag) RELOCO_TLS_MODEL_OS_DEFINE(T, Tag)
#define RELOCO_TLS_DECLARE(T, Tag) RELOCO_TLS_MODEL_OS_DECLARE(T, Tag)
#define RELOCO_TLS_DEFINE(T, Tag) RELOCO_TLS_MODEL_OS_DEFINE(T, Tag)
#elif defined(_WIN32)
#if (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_PTHREAD)
// The pthread providers are stateless: export tls_key_holder<Tag>'s accessors.
#define RELOCO_DETAIL_TLS_MEMBERS(how, api, T, Tag)                                                                    \
  how(api, reloco::result<void> reloco::detail::tls_key_holder<Tag>::ensure(void (*)(void *)) noexcept);               \
  how(api, pthread_key_t reloco::detail::tls_key_holder<Tag>::key() noexcept)
#elif (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_THREAD_LOCAL) || (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_SINGLE)
#define RELOCO_DETAIL_TLS_MEMBERS(how, api, T, Tag) how(api, T &reloco::tls_provider<T, Tag>::slot() noexcept)
#else
// An OS port without the RELOCO_TLS_MODEL_OS_DECLARE/_DEFINE hooks: nothing known to export.
#define RELOCO_DETAIL_TLS_MEMBERS(how, api, T, Tag) static_assert(true, "")
#endif
#define RELOCO_TLS_DECLARE_API(api, T, Tag)                                                                            \
  RELOCO_DETAIL_SLOT_MARK_DECLARED(reloco::tls_provider<T, Tag>);                                                      \
  RELOCO_DETAIL_TLS_MEMBERS(RELOCO_DETAIL_SLOT_EXTERN_MEMBER, api, T, Tag)
#define RELOCO_TLS_DEFINE_API(api, T, Tag)                                                                             \
  RELOCO_DETAIL_SLOT_REQUIRE_DECLARED("RELOCO_TLS_DEFINE_API", reloco::tls_provider<T, Tag>);                          \
  RELOCO_DETAIL_TLS_MEMBERS(RELOCO_DETAIL_SLOT_INSTANTIATE_MEMBER, api, T, Tag)
#define RELOCO_TLS_DECLARE(T, Tag) static_assert(true, "RELOCO_TLS_DECLARE: no-op on Windows, see _API")
#define RELOCO_TLS_DEFINE(T, Tag) static_assert(true, "RELOCO_TLS_DEFINE: no-op on Windows, see _API")
#else
#if (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_PTHREAD)
// The pthread providers are stateless: the slot's key lives in tls_key_holder<Tag>.
#define RELOCO_DETAIL_TLS_EXTERN_STATE(Tag)                                                                            \
  ;                                                                                                                    \
  RELOCO_DETAIL_SLOT_EXTERN(reloco::detail::tls_key_holder<Tag>)
#define RELOCO_DETAIL_TLS_INSTANTIATE_STATE(Tag)                                                                       \
  ;                                                                                                                    \
  RELOCO_DETAIL_SLOT_INSTANTIATE(reloco::detail::tls_key_holder<Tag>)
#else
#define RELOCO_DETAIL_TLS_EXTERN_STATE(Tag)
#define RELOCO_DETAIL_TLS_INSTANTIATE_STATE(Tag)
#endif
#define RELOCO_TLS_DECLARE_API(api, T, Tag)                                                                            \
  RELOCO_DETAIL_SLOT_MARK_DECLARED(reloco::tls_provider<T, Tag>);                                                      \
  RELOCO_DETAIL_SLOT_EXTERN(reloco::tls_provider<T, Tag>) RELOCO_DETAIL_TLS_EXTERN_STATE(Tag)
#define RELOCO_TLS_DEFINE_API(api, T, Tag)                                                                             \
  RELOCO_DETAIL_SLOT_REQUIRE_DECLARED("RELOCO_TLS_DEFINE", reloco::tls_provider<T, Tag>);                              \
  RELOCO_DETAIL_SLOT_INSTANTIATE(reloco::tls_provider<T, Tag>) RELOCO_DETAIL_TLS_INSTANTIATE_STATE(Tag)
#define RELOCO_TLS_DECLARE(T, Tag) RELOCO_TLS_DECLARE_API(, T, Tag)
#define RELOCO_TLS_DEFINE(T, Tag) RELOCO_TLS_DEFINE_API(, T, Tag)
#endif
