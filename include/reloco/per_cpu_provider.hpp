// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file per_cpu_provider.hpp
 * @brief `per_cpu_provider<T, Tag>`: one zero-filled `T` per CPU, reached only from atomic context.
 *
 * The per-CPU counterpart of `tls_provider.hpp`. Where `tls_provider<T, Tag>::get()` is per *thread* and may fail
 * (allocation), `per_cpu_provider<T, Tag>::get()` is per *CPU*, cannot fail, and may only be called where the
 * caller cannot migrate (preemption or interrupts off: `RELOCO_ATOMIC_ONLY`, checked by `reloco-atomic-context`).
 * The `T` of every CPU is **zero-filled** when the provider creates it; nothing runs afterwards except what the caller
 * does (see `per_cpu_slot.hpp`), and nothing ever destroys it: a CPU does not exit.
 *
 * One provider per *module* (one `Tag`), whose `T` is the module's block of per-CPU cells; that keeps the number of
 * per-CPU areas the OS must reserve proportional to the number of modules, not of variables.
 *
 * Models (`RELOCO_PER_CPU_MODEL`):
 * - **`RELOCO_PER_CPU_MODEL_SINGLE`** (default): one global instance, "one CPU". For hosted single-CPU builds.
 * - **`RELOCO_PER_CPU_MODEL_THREAD_LOCAL`**: one instance per *thread*, so a thread plays the part of a CPU. For hosted
 *   tests of per-CPU code under real concurrency; `cpu_count()` is 1 and `get_cpu(0)` is the calling thread's block.
 * - **`RELOCO_PER_CPU_MODEL_OS`**: includes `detail/porting/per_cpu_provider.hpp`, which defines
 *   `per_cpu_provider<T, Tag>` for the target kernel (see `detail/porting/per_cpu_provider.template.hpp`, a FreeBSD
 *   kernel sketch). Supply it through `JPLCZ_RELOCO_PORTING_HEADERS`, which also defines the model.
 *
 * docs/per-cpu-slot.md has the guide.
 *
 * One slot across shared objects (`RELOCO_PER_CPU_DECLARE`/`RELOCO_PER_CPU_DEFINE`): like `tls_provider`, the built-in
 * models keep a provider's block in a class-template static, so under `-fvisibility=hidden` every shared object that
 * uses it would get its own copy. `RELOCO_PER_CPU_DECLARE(T, Tag)` in the header defining `Tag` and
 * `RELOCO_PER_CPU_DEFINE(T, Tag)` in exactly one translation unit of the owning module give the provider one owner
 * that every other module binds to, independent of `RELOCO_SHARED` -- the same contract as tls_provider.hpp's
 * `RELOCO_TLS_DECLARE`/`RELOCO_TLS_DEFINE` (global scope or `namespace reloco`, no trailing `;`, definition must follow
 * the declaration, a missing owner is a link error, no-op on MSVC). The built-in providers reach their block only
 * through a non-inline, out-of-class `slot()`, so a non-owning module always calls the owner's.
 *
 * A `RELOCO_PER_CPU_MODEL_OS` port usually needs more than a template instantiation per provider -- a `DPCPU_DEFINE`
 * in a linker set, a per-CPU init `SYSINIT`, a control block registered with the kernel -- and may therefore define
 * `RELOCO_PER_CPU_MODEL_OS_DECLARE(T, Tag)`/`RELOCO_PER_CPU_MODEL_OS_DEFINE(T, Tag)` in its
 * `detail/porting/per_cpu_provider.hpp`. They replace the two macros' expansion entirely and may expand to any
 * sequence of namespace-scope declarations (without a trailing `;`); detail/slot_instance.hpp's `RELOCO_DETAIL_SLOT_*`
 * building blocks are available to them. `detail/porting/per_cpu_provider_dpcpu.template.hpp` maps them onto its
 * `RELOCO_DECLARE_DPCPU_PER_CPU`/`RELOCO_DEFINE_DPCPU_PER_CPU`. Without the hooks only `per_cpu_provider<T, Tag>`
 * itself is declared/instantiated.
 *
 * @code
 * struct net_stats { std::uint64_t rx; std::uint64_t tx; };      // zero is a valid state
 * struct net_tag {};
 *
 * void count_rx() noexcept RELOCO_ATOMIC_ONLY {                  // caller disabled preemption (critical_enter(9) on
 * FreeBSD) per_cpu_provider<net_stats, net_tag>::get().rx++;           // this CPU's block; no lock, no atomic
 * }
 * @endcode
 */

#include "atomic_context.hpp"
#include "detail/assert.hpp"
#include "detail/slot_instance.hpp"
#include "error.hpp"
#include "lifetime.hpp"

#include <cstddef>
#include <functional>
#include <type_traits>

/** @name Per-CPU Storage Models */
/// @{
#define RELOCO_PER_CPU_MODEL_SINGLE 0       ///< One global instance (a single "CPU").
#define RELOCO_PER_CPU_MODEL_THREAD_LOCAL 1 ///< One instance per thread: a thread stands in for a CPU (hosted tests).
#define RELOCO_PER_CPU_MODEL_OS 2           ///< Target-specific per-CPU areas (`detail/porting/per_cpu_provider.hpp`).
/// @}

#if !defined(RELOCO_PER_CPU_MODEL)
#define RELOCO_PER_CPU_MODEL RELOCO_PER_CPU_MODEL_SINGLE
#endif

namespace reloco {

#if (RELOCO_PER_CPU_MODEL == RELOCO_PER_CPU_MODEL_SINGLE)

/** @brief Single-CPU model: every call returns the one global block. @tparam T zero-valid. @tparam Tag distinguishes
 * providers. */
template <typename T, typename Tag> struct per_cpu_provider {
  static_assert(std::is_standard_layout_v<T>, "per_cpu_provider<T>: T must be standard layout (a block of cells)");

  /** @brief The current CPU's block. Atomic context only: the caller must not migrate while holding the reference. */
  [[nodiscard]] RELOCO_ATOMIC_ONLY static T &get() noexcept { return slot(); }

  /** @brief Number of CPUs the provider has blocks for. */
  [[nodiscard]] static std::size_t cpu_count() noexcept { return 1; }

  /** @brief The block of CPU `cpu` (for initialisation and aggregation); `error::out_of_bounds` past `cpu_count()`. */
  [[nodiscard]] static result<T &> get_cpu(std::size_t cpu) noexcept {
    if (cpu >= 1) {
      return reloco::unexpected(error::out_of_bounds);
    }
    return slot();
  }

private:
  /** @brief The only access to `instance_`. Out of class and not `inline`, so `RELOCO_PER_CPU_DECLARE` suppresses it
   * in every non-owning module (see this file's docs). */
  [[nodiscard]] static T &slot() noexcept;

  // The single-CPU model's one block; access is atomic-context only.
  static inline T instance_ = {};
};

template <typename T, typename Tag> T &per_cpu_provider<T, Tag>::slot() noexcept {
  RELOCO_UNSAFE("the single-CPU model: instance_ is reached only from atomic context (see this file's docs), so no two "
                "references are used at once (not checked, see findings)") {
    T *const at = &instance_;
    return *at;
  }
}

#elif (RELOCO_PER_CPU_MODEL == RELOCO_PER_CPU_MODEL_THREAD_LOCAL)

/** @brief Thread-as-CPU model: each thread has its own zero-filled block. @tparam T zero-valid. @tparam Tag
 * distinguishes providers. */
template <typename T, typename Tag> struct per_cpu_provider {
  static_assert(std::is_standard_layout_v<T>, "per_cpu_provider<T>: T must be standard layout (a block of cells)");

  /** @brief The calling thread's block. */
  [[nodiscard]] RELOCO_ATOMIC_ONLY static T &get() noexcept { return slot(); }

  /** @brief One: only the calling thread's block is reachable. */
  [[nodiscard]] static std::size_t cpu_count() noexcept { return 1; }

  /** @brief The calling thread's block for `cpu == 0`; `error::out_of_bounds` otherwise. */
  [[nodiscard]] static result<T &> get_cpu(std::size_t cpu) noexcept {
    if (cpu >= 1) {
      return reloco::unexpected(error::out_of_bounds);
    }
    return slot();
  }

private:
  /** @brief The calling thread's block. Out of class and not `inline`, so `RELOCO_PER_CPU_DECLARE` suppresses it
   * in every non-owning module (see this file's docs). */
  [[nodiscard]] static T &slot() noexcept;
};

template <typename T, typename Tag> T &per_cpu_provider<T, Tag>::slot() noexcept {
  // The hosted stand-in for the CPU-local block; it is thread-local.
  // A local of slot(), not a static member: for a member that needs dynamic initialisation, GCC on Windows emits its
  // TLS init function as an ordinary symbol in every file that uses it, and those do not link together.
  static thread_local T instance = {};
  return instance;
}

#elif (RELOCO_PER_CPU_MODEL == RELOCO_PER_CPU_MODEL_OS)

} // namespace reloco

// See this file's top-level docs and `detail/porting/per_cpu_provider.template.hpp` for the exact
// `per_cpu_provider<T, Tag>` shape this must define, including opening its own `namespace reloco { ... }`.
#include "detail/porting/per_cpu_provider.hpp"

namespace reloco {

#else
#error "RELOCO_PER_CPU_MODEL must be RELOCO_PER_CPU_MODEL_SINGLE, _THREAD_LOCAL or _OS"
#endif

} // namespace reloco

/**
 * @def RELOCO_PER_CPU_DECLARE_API(api, T, Tag)
 * @brief Declares the `reloco::per_cpu_provider<T, Tag>` provider as owned by one module (see
 * `RELOCO_PER_CPU_DEFINE_API`). Put it in the header defining `Tag`. @p api is the owning library's export switch,
 * used on Windows only (see tls_provider.hpp's `RELOCO_TLS_DECLARE_API`).
 */
/**
 * @def RELOCO_PER_CPU_DEFINE_API(api, T, Tag)
 * @brief Defines that provider's storage in the one module that owns it. Use in exactly one translation unit, after
 * the declaration, with the same @p api.
 */
/**
 * @def RELOCO_PER_CPU_DECLARE(T, Tag)
 * @brief `RELOCO_PER_CPU_DECLARE_API` without an `api` (a no-op on Windows).
 */
/**
 * @def RELOCO_PER_CPU_DEFINE(T, Tag)
 * @brief `RELOCO_PER_CPU_DEFINE_API` without an `api` (a no-op on Windows).
 */
#if (RELOCO_PER_CPU_MODEL == RELOCO_PER_CPU_MODEL_OS) && defined(RELOCO_PER_CPU_MODEL_OS_DECLARE)
#define RELOCO_PER_CPU_DECLARE_API(api, T, Tag) RELOCO_PER_CPU_MODEL_OS_DECLARE(T, Tag)
#define RELOCO_PER_CPU_DEFINE_API(api, T, Tag) RELOCO_PER_CPU_MODEL_OS_DEFINE(T, Tag)
#define RELOCO_PER_CPU_DECLARE(T, Tag) RELOCO_PER_CPU_MODEL_OS_DECLARE(T, Tag)
#define RELOCO_PER_CPU_DEFINE(T, Tag) RELOCO_PER_CPU_MODEL_OS_DEFINE(T, Tag)
#elif defined(_WIN32)
#if (RELOCO_PER_CPU_MODEL == RELOCO_PER_CPU_MODEL_OS)
#define RELOCO_DETAIL_PER_CPU_MEMBER(how, api, T, Tag) static_assert(true, "")
#else
#define RELOCO_DETAIL_PER_CPU_MEMBER(how, api, T, Tag) how(api, T &reloco::per_cpu_provider<T, Tag>::slot() noexcept)
#endif
#define RELOCO_PER_CPU_DECLARE_API(api, T, Tag)                                                                        \
  RELOCO_DETAIL_SLOT_MARK_DECLARED(reloco::per_cpu_provider<T, Tag>);                                                  \
  RELOCO_DETAIL_PER_CPU_MEMBER(RELOCO_DETAIL_SLOT_EXTERN_MEMBER, api, T, Tag)
#define RELOCO_PER_CPU_DEFINE_API(api, T, Tag)                                                                         \
  RELOCO_DETAIL_SLOT_REQUIRE_DECLARED("RELOCO_PER_CPU_DEFINE_API", reloco::per_cpu_provider<T, Tag>);                  \
  RELOCO_DETAIL_PER_CPU_MEMBER(RELOCO_DETAIL_SLOT_INSTANTIATE_MEMBER, api, T, Tag)
#define RELOCO_PER_CPU_DECLARE(T, Tag) static_assert(true, "RELOCO_PER_CPU_DECLARE: no-op on Windows, see _API")
#define RELOCO_PER_CPU_DEFINE(T, Tag) static_assert(true, "RELOCO_PER_CPU_DEFINE: no-op on Windows, see _API")
#else
#define RELOCO_PER_CPU_DECLARE_API(api, T, Tag) RELOCO_DETAIL_SLOT_DECLARE(struct, reloco::per_cpu_provider<T, Tag>)
#define RELOCO_PER_CPU_DEFINE_API(api, T, Tag)                                                                         \
  RELOCO_DETAIL_SLOT_DEFINE(struct, "RELOCO_PER_CPU_DEFINE", reloco::per_cpu_provider<T, Tag>)
#define RELOCO_PER_CPU_DECLARE(T, Tag) RELOCO_PER_CPU_DECLARE_API(, T, Tag)
#define RELOCO_PER_CPU_DEFINE(T, Tag) RELOCO_PER_CPU_DEFINE_API(, T, Tag)
#endif
