// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/**
 * @file fault_injection.hpp
 * @brief Header-based, C++-only fault injection framework for
 * deterministically reproducing concurrency races and other "impossible
 * timing" bugs in single-threaded tests.
 *
 * @details
 * A `RELOCO_FAULT_POINT(Tag)`/`RELOCO_FAULT_POINT_ARGS(Tag, ...)` call
 * marks one location in production code as an injectable fault point,
 * identified by a caller-defined tag type @p Tag (an ordinary, otherwise
 * unused type, e.g. `struct my_race_point {};`, exactly like the `Tag`
 * parameter `tls_provider<T, Tag>`/`pool_allocator_tag<Lock>` already use
 * elsewhere in reloco). By default -- whenever the consumer has not
 * defined `RELOCO_ENABLE_FAULT_INJECTION` before including this header --
 * every fault point macro expands to nothing: the whole mechanism compiles
 * out completely, at zero cost, in a normal build.
 *
 * When `RELOCO_ENABLE_FAULT_INJECTION` *is* defined, a test arms a fault
 * point by constructing a `reloco::fault_injector<Tag, Args...>` -- a
 * caller-owned, non-copyable, non-movable scoped control block, typically
 * a plain stack local -- carrying a hook closure. While that
 * `fault_injector` is alive, every `RELOCO_FAULT_POINT_ARGS(Tag, args...)`
 * reached *on the same thread* invokes the hook with references to
 * `args...`, letting a test mutate the exact local state the code under
 * test is about to act on -- deterministically simulating what a
 * concurrent CPU/ISR could have changed out from under it, without
 * needing an actual second thread or any real race to reliably reproduce:
 *
 * @code
 * // Production code:
 * struct commit_race_point {};
 *
 * void producer_commit(std::uint64_t &write_idx, std::uint64_t count) {
 *   std::uint64_t w = write_idx;
 *   RELOCO_FAULT_POINT_ARGS(commit_race_point, w); // hook may mutate `w` right here
 *   write_idx = w + count;
 * }
 *
 * // Test code:
 * TEST(Commit, SurvivesConcurrentIndexMutation) {
 *   auto hook = [](std::uint64_t &w) { w = 0xDEADBEEF; };
 *   reloco::fault_injector<commit_race_point, std::uint64_t> fi(hook);
 *   // ... call producer_commit() and assert on the resulting (mis)behavior ...
 * }
 * @endcode
 *
 * @par Storage: one TLS slot for the whole program, not one per `Tag`
 * The framework itself never allocates, and by default uses a *single*
 * thread-local, pointer-sized slot for its own bookkeeping -- shared by
 * every `Tag` a program ever defines, backed by `tls_provider<void *,
 * detail::fault_root_tag>` (always resolving to that provider's
 * zero-allocation raw-pointer specialization, on every `RELOCO_TLS_MODEL`;
 * see `tls_provider.hpp`). This is deliberate: some backends have a
 * severely limited number of distinct TLS slots (e.g.
 * `RELOCO_TLS_MODEL_PTHREAD`'s `pthread_key_create()` is only guaranteed
 * `PTHREAD_KEYS_MAX` keys process-wide -- as few as 128 on some libcs --
 * and a small fixed-size per-task slot table is typical of a custom
 * `RELOCO_TLS_MODEL_OS` port on an RTOS/kernel), so a design that spent
 * one TLS slot per `Tag` would risk exhausting them in any codebase with
 * more than a handful of fault points. Instead, that one slot holds the
 * head of an intrusive, per-thread singly linked stack of *every*
 * currently active `fault_injector`, across every `Tag` -- and it never
 * owns any of them. Every `fault_injector` is created, owned, and
 * destroyed entirely by the caller (a stack local in the common case);
 * its constructor and destructor just link/unlink it onto that one shared
 * stack (via its own `prev` member, inherited from `detail::fault_node`),
 * so nested `fault_injector`s -- for the same `Tag` or different ones --
 * compose correctly: the innermost one active for a given `Tag` is found
 * first when the stack is walked, and destroying any `fault_injector`
 * restores the stack to exactly what it was before that instance was
 * constructed, in strict LIFO/RAII order -- exactly like nested
 * `scope_guard`s. Because all `fault_injector`s on a thread now share one
 * stack, they must *all* be destroyed in strict reverse-construction
 * order (not just same-`Tag` ones) -- automatic for ordinary nested
 * scopes, and asserted in debug builds.
 *
 * Finding the right `fault_injector` for a given `Tag`/`Args...` means
 * walking that shared stack looking for the first (innermost) entry whose
 * signature matches -- `O(number of currently active fault_injectors on
 * this thread)`, rather than `O(1)`. In practice that count is a handful
 * at most (how many fault points a single test exercises at once), so
 * this trade is strongly worth making to keep TLS usage constant
 * regardless of how many fault points a codebase defines.
 *
 * @par Opting back into one TLS slot per `Tag`
 * On a backend where TLS slots are effectively unlimited --
 * `RELOCO_TLS_MODEL_THREAD_LOCAL` (an ordinary `thread_local` variable)
 * and `RELOCO_TLS_MODEL_SINGLE` (a single global static, meaningful only
 * in a single-threaded build) -- this header defines
 * `RELOCO_FAULT_INJECTION_UNLIMITED_TLS` itself, automatically, unless
 * the consumer already defined it (to `0` to force the shared-stack
 * design even there, or to `1` to force the per-`Tag` design under
 * `RELOCO_TLS_MODEL_PTHREAD`/`RELOCO_TLS_MODEL_OS` despite the slot-count
 * risk that describes) before including this header. When in effect,
 * every `Tag` gets back its own, private `tls_provider<void *, Tag>`
 * slot holding a private per-`Tag` stack, restoring `O(1)` lookup at the
 * cost of one TLS slot per distinct `Tag` the program defines -- free on
 * `THREAD_LOCAL`/`SINGLE`, since each such slot is just another
 * `thread_local`/`static` variable rather than a scarce OS-provided key.
 * The public API (`fault_injector`, `fault_armed`, the two macros) and
 * all caller-visible behavior -- caller ownership, no allocation,
 * stackable, strict LIFO, thread-local scope -- are identical either way;
 * only the TLS-slot budget vs. lookup complexity trade-off changes, and
 * only same-`Tag` nesting order matters when this macro is in effect
 * (nesting across different `Tag`s no longer shares any state, so their
 * relative construction/destruction order is unconstrained).
 *
 * @par Thread-locality is deliberate
 * Arming is thread-local by construction: a `fault_injector` armed on one
 * thread has no effect on `RELOCO_FAULT_POINT`/`RELOCO_FAULT_POINT_ARGS`
 * reached on a different thread. To inject into a specific worker thread
 * (e.g. one spawned via `reloco::spawn`/`thread_scope::spawn`), arm the
 * `fault_injector` from inside that thread's own closure, before it
 * reaches the fault point -- this is what makes the mechanism
 * deterministic and repeatable instead of racing against real concurrency.
 *
 * @par The `Tag` <-> `Args...` contract, and how it is checked
 * By default, every `fault_injector<Tag, Args...>` records its own
 * signature -- `Tag` followed by the exact `Args...` list -- as a sequence
 * of `reloco::type_id`s, one per type (see `type_id.hpp`), computed
 * without RTTI and without any allocation. Comparing per type, rather
 * than one identity for the whole `(Tag, Args...)` combination, lets a
 * signature match across shared objects whenever each of its types does:
 * a `Tag` registered with `RELOCO_TYPE_ID_NAME` (or itself of default
 * visibility) and fundamental `Args` -- see the "Shared-library builds"
 * section of docs/fault-injection.md. A fault point looks for the first stack entry
 * whose recorded signature matches its own `Tag`/`Args...`, so mismatched
 * `Args...` for the same `Tag` are never confused with each other at
 * runtime (they simply don't match, so the fault point behaves as
 * unarmed) -- unlike a design that trusted the caller never to mix them.
 * When `RELOCO_FAULT_INJECTION_UNLIMITED_TLS` is in effect (see the
 * file-level docs' "Opting back into one TLS slot per `Tag`" section --
 * on by default under `RELOCO_TLS_MODEL_THREAD_LOCAL`/`_SINGLE`), each
 * `Tag` has its own private TLS slot instead, so this check is
 * unnecessary and not performed -- a fault point unconditionally trusts
 * the `Args...` it was written with match every `fault_injector<Tag,
 * ...>` ever constructed for that `Tag`. Either way, pick a distinct,
 * single-purpose `Tag` type per fault point (matching every other reloco
 * `Tag` parameter's convention, e.g. `tls_provider<T, Tag>`), and exactly
 * one `Args...` signature per `Tag`, and this is never in practice
 * ambiguous.
 *
 * @par Convenience macros for the common case
 * `RELOCO_FAULT_TAG(name)` declares a fault-point `Tag` type in one line
 * (`struct name {};`), and `RELOCO_FAULT_INJECTOR(var, Tag, ...)` declares
 * both the hook local and the `fault_injector` local that arms `Tag` with
 * it, deducing `Args...` from the hook's own call signature instead of
 * spelling them out a second time -- and, since the macro always
 * declares the hook as a named local immediately before the
 * `fault_injector` that borrows it, it structurally cannot fall into the
 * dangling-inline-lambda pitfall described above:
 *
 * @code
 * RELOCO_FAULT_TAG(commit_race_point);
 * // ...
 * TEST(Commit, SurvivesConcurrentIndexMutation) {
 *   RELOCO_FAULT_INJECTOR(fi, commit_race_point, [](std::uint64_t &w) { w = 0xDEADBEEF; });
 *   // ... call producer_commit() and assert on the resulting (mis)behavior ...
 * }
 * @endcode
 *
 * @see [Fault injection](../docs/fault-injection.md) for the full guide,
 * design rationale, and worked examples.
 */

#pragma once

#include "detail/compat.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"

#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "optional.hpp"
#include "tls_provider.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

// Under RELOCO_SHARED the shared-stack design is mandatory: its single
// root slot is reached only through the non-template, RELOCO_API-guarded
// fault_root_head()/fault_root_set_head() (see fault_injection.ipp), so
// it can live out of line in the RELOCO_SHARED_BUILD library. The
// per-`Tag` design's slots are class-template statics, which RELOCO_API
// cannot move out of line -- see docs/fault-injection.md's "Shared-library
// builds" section.
#if defined(RELOCO_SHARED)
#if defined(RELOCO_FAULT_INJECTION_UNLIMITED_TLS) && RELOCO_FAULT_INJECTION_UNLIMITED_TLS
#error "RELOCO_FAULT_INJECTION_UNLIMITED_TLS=1 is not supported with RELOCO_SHARED: use the shared-stack design"
#endif
#undef RELOCO_FAULT_INJECTION_UNLIMITED_TLS
#define RELOCO_FAULT_INJECTION_UNLIMITED_TLS 0
#endif

// Auto-select the per-`Tag` (unlimited-slot-budget backends) design
// unless the consumer already picked one explicitly -- see the
// file-level docs' "Opting back into one TLS slot per `Tag`" section.
#if !defined(RELOCO_FAULT_INJECTION_UNLIMITED_TLS)
#if (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_THREAD_LOCAL) || (RELOCO_TLS_MODEL == RELOCO_TLS_MODEL_SINGLE)
#define RELOCO_FAULT_INJECTION_UNLIMITED_TLS 1
#else
#define RELOCO_FAULT_INJECTION_UNLIMITED_TLS 0
#endif
#endif

#if !RELOCO_FAULT_INJECTION_UNLIMITED_TLS
#include "array.hpp"
#include "span.hpp"
#include "type_id.hpp"
#endif
#endif

// A consumer that fires fault points needs a reloco library that has the hooks (detail/abi_check.hpp).
#include "detail/abi_check.hpp"
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
RELOCO_DETAIL_ABI_CHECK(fault_injection);
#endif

namespace reloco {

/** @brief Where a `RELOCO_FAULT_FAIL` stands. */
struct RELOCO_EXPORT fault_site {
  const char *RELOCO_STATIC_STR tag; ///< As it is written there.
  const char *RELOCO_STATIC_STR file;
  int line;
};

/** @brief The tag that every `RELOCO_FAULT_FAIL` asks after its own, for who wants to let any of them fail. */
struct RELOCO_EXPORT any_failure {};

} // namespace reloco

// The same types in each library of a program, so that what one arms fires in another.
RELOCO_TYPE_ID_NAME(reloco::fault_site, "reloco::fault_site");
RELOCO_TYPE_ID_NAME(reloco::any_failure, "reloco::any_failure");

namespace reloco {

#if defined(RELOCO_ENABLE_FAULT_INJECTION)
/**
 * @brief What tests did with one `RELOCO_FAULT_FAIL`. Each of them in the program has one of these from the start, also
 * if nothing ever comes there, so a list of them shows what no test has tried.
 *
 * A point in a template or in an inline function of several libraries may have several, with the same place.
 */
class RELOCO_SYNC RELOCO_UNSAFE("all that changes is atomic") fault_record {
public:
  constexpr explicit fault_record(const fault_site &site) noexcept : site_(site) {}
  fault_record(const fault_record &) = delete;
  fault_record &operator=(const fault_record &) = delete;

  [[nodiscard]] const fault_site &site() const noexcept RELOCO_LIFETIMEBOUND { return site_; }
  /** @brief How often the program came there. */
  [[nodiscard]] std::uint64_t reached() const noexcept { return reached_.load(std::memory_order_relaxed); }
  /** @brief How often a test let it fail. */
  [[nodiscard]] std::uint64_t failed() const noexcept { return failed_.load(std::memory_order_relaxed); }

  /** @brief The first one of the program, in no special order. */
  [[nodiscard]] RELOCO_EXPORT RELOCO_API static optional<const fault_record &> first() noexcept;
  [[nodiscard]] RELOCO_EXPORT RELOCO_API optional<const fault_record &> next() const noexcept;

  /** @brief Counts that the program came there. */
  void count(bool fails) const noexcept {
    reached_.fetch_add(1, std::memory_order_relaxed);
    failed_.fetch_add(fails ? 1 : 0, std::memory_order_relaxed);
  }
  /** @brief Puts it into the list, which others may read at the same time. A library that has some must stay loaded. */
  RELOCO_UNSAFE("callers give a static object, and only once")
  RELOCO_EXPORT RELOCO_API static bool add(const fault_record &record) noexcept;

private:
  fault_site site_;
  // Not sync_atomic: the model checker (model.hpp) must not try each order of these, which are no part of the code.
  // As wide as an address: many CPUs with 32 bits have no larger atomics.
  mutable std::atomic<std::size_t> reached_{0};
  mutable std::atomic<std::size_t> failed_{0};
  mutable std::atomic<const fault_record *> next_{nullptr};
};
#endif

#if defined(RELOCO_ENABLE_FAULT_INJECTION)

namespace detail {

/** @brief `tls_provider<T, Tag>::get()` returns `result<T>` by value on
 * backends with no addressable per-thread storage to reference (e.g.
 * `RELOCO_TLS_MODEL_PTHREAD`'s raw-pointer specialization, selected here
 * since `T = void *`), and `result<T &>` on every
 * other backend (see `tls_provider.hpp`'s own file-level docs). This
 * unwraps either shape down to the plain `void *` value, so the code
 * below stays portable across every `RELOCO_TLS_MODEL`. */
template <typename R> [[nodiscard]] inline void *tls_slot_value(const R &value) noexcept { return value; }

#if RELOCO_FAULT_INJECTION_UNLIMITED_TLS

/** @brief `Tag`'s own, private thread-local slot: holds the head of this
 * thread's intrusive stack of currently active `fault_injector<Tag,
 * ...>`s (type-erased as `void *`, `nullptr` if none). One such slot per
 * distinct `Tag` a program defines -- see the file-level docs' "Opting
 * back into one TLS slot per `Tag`" section. */
template <typename Tag> using fault_slot = tls_provider<void *, Tag>;

#else

/** @brief Non-template base every `fault_injector<Tag, Args...>`
 * publicly derives from, so the single shared stack (which does not know
 * any particular instantiation's `Tag`/`Args...` ahead of time) can be
 * walked, and each node's recorded `sig` (a view of its
 * `fault_signature<Tag, Args...>::ids`) compared against a fault point's
 * own `Tag`/`Args...`, before `static_cast`-ing back to the concrete
 * `fault_injector<Tag, Args...>*` once a match is found. Plain data, no
 * virtual functions -- the `static_cast` back down is well-defined single,
 * non-virtual inheritance. */
struct fault_node {
  fault_node *prev{nullptr};
  span<const type_id> sig{};
};

/** @brief The `(Tag, Args...)` signature as one `type_id` per type,
 * `Tag` first. Compared element by element (see
 * `fault_signature_matches()`), never by the array's own address: each
 * module may hold its own copy of `ids`, but a type's `type_id` is
 * process-wide whenever that type is exported or registered with
 * `RELOCO_TYPE_ID_NAME`, so two copies still compare equal across shared
 * objects. A single `type_id_of<some_composite<Tag, Args...>>()` would
 * not: GCC/Clang give that instantiation hidden visibility whenever `Tag`
 * is hidden, regardless of any registration of `Tag` itself. `inline
 * static const` (not `constexpr`): `type_id::of<T>()` is not a constant
 * expression for a `T` that falls back to `RELOCO_IMPLICIT_TYPEID`. */
template <typename Tag, typename... Args> struct fault_signature {
  static inline const array<type_id, 1 + sizeof...(Args)> ids{{type_id_of<Tag>(), type_id_of<Args>()...}};
};

/** @brief `true` if both signatures name the same types in the same
 * order. Out of line in `fault_injection.ipp`, like the root-slot
 * accessors below. */
[[nodiscard]] RELOCO_API bool fault_signature_matches(span<const type_id> have, span<const type_id> want) noexcept;

/** @brief Reads the single, program-wide TLS slot's current head.
 * `RELOCO_API`: out of line in `fault_injection.ipp`, so a
 * `RELOCO_SHARED` program has exactly one slot, owned by the
 * `RELOCO_SHARED_BUILD` library (see `detail/compat.hpp`). */
[[nodiscard]] RELOCO_API fault_node *fault_root_head() noexcept;

/** @brief Overwrites the single, program-wide TLS slot's head. Out of
 * line in `fault_injection.ipp`, like `fault_root_head()`. */
RELOCO_API void fault_root_set_head(fault_node *head) noexcept;

#endif // RELOCO_FAULT_INJECTION_UNLIMITED_TLS

} // namespace detail

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "fault_injection.ipp"
#endif

#endif // RELOCO_ENABLE_FAULT_INJECTION

/**
 * @class fault_injector
 * @brief Caller-owned scoped control block that arms one fault point
 * (`Tag`) on the calling thread for its own lifetime.
 *
 * @details
 * Stackable: constructing a `fault_injector<Tag, Args...>` while another
 * instance is already active on this thread nests it on top, in strict
 * LIFO order, exactly like `scope_guard`. By default (the shared-stack
 * design; see the file-level docs' "Storage" section), that "another
 * instance" may be for the same `Tag` or any other one -- all
 * `fault_injector`s on a thread share one stack, so *all* of them, not
 * just same-`Tag` ones, must be destroyed in strict reverse-construction
 * order (asserted in debug builds; ordinary nested scopes already
 * guarantee it). Under `RELOCO_FAULT_INJECTION_UNLIMITED_TLS`, each `Tag`
 * has its own independent stack instead, so only same-`Tag` nesting order
 * is constrained.
 *
 * Never copyable or movable: its identity (its own address, linked into
 * its stack) is load-bearing, so it must stay put for its entire
 * lifetime -- construct it directly where it is meant to live
 * (typically a plain stack local at the top of a test or a scoped block
 * within one), never as a temporary or a relocated/returned value.
 *
 * @tparam Tag Caller-defined tag type identifying this fault point.
 * @tparam Args Reference-bound argument types the hook receives; must
 * exactly match every `RELOCO_FAULT_POINT_ARGS(Tag, ...)` call site for
 * this `Tag` (see the file-level docs' "`Tag` <-> `Args...` contract").
 */
template <typename Tag, typename... Args>
class fault_injector
#if defined(RELOCO_ENABLE_FAULT_INJECTION) && !RELOCO_FAULT_INJECTION_UNLIMITED_TLS
    : public detail::fault_node
#endif
{
public:
  /** @brief Non-owning hook signature: mutates its arguments by reference. */
  using hook_type = function_ref<void(Args &...)>;

  /**
   * @brief Arms this fault point on the calling thread for @p hook's
   * lifetime, nesting on top of whatever else is currently active for
   * this `Tag` (or, under the shared-stack design, for any `Tag`) on
   * this thread.
   * @param hook Closure invoked with references to the fault point's
   * arguments every time `RELOCO_FAULT_POINT_ARGS(Tag, ...)` is reached
   * on this thread while this guard is alive. Must outlive this
   * `fault_injector` -- pass a named local (e.g. `auto hook = [&](...)
   * {...};`) declared before it, not an inline temporary lambda with
   * captures, exactly like any other `function_ref`-taking reloco API.
   */
  explicit fault_injector(hook_type hook RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept : hook_(hook) {
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#if RELOCO_FAULT_INJECTION_UNLIMITED_TLS
    auto current = detail::fault_slot<Tag>::get();
    RELOCO_ASSERT(current.has_value(), "reloco::fault_injection: TLS slot unavailable");
    prev_ = detail::tls_slot_value(*current);
    auto stored = detail::fault_slot<Tag>::set(static_cast<void *>(this));
    RELOCO_ASSERT(stored.has_value(), "reloco::fault_injection: TLS slot unavailable");
#else
    RELOCO_UNSAFE("this injector cannot move and pops itself in its destructor (order asserted there), so the "
                  "thread's stack only ever links live injectors") {
      this->sig = detail::fault_signature<Tag, Args...>::ids.as_span();
      this->prev = detail::fault_root_head();
      detail::fault_root_set_head(this);
    }
#endif
#endif
  }

  fault_injector(const fault_injector &) = delete;
  fault_injector &operator=(const fault_injector &) = delete;
  fault_injector(fault_injector &&) = delete;
  fault_injector &operator=(fault_injector &&) = delete;

  /** @brief Disarms this fault point, restoring whatever this thread had
   * active for this `Tag` (or, under the shared-stack design, for any
   * `Tag`) before this instance was constructed. */
  ~fault_injector() noexcept {
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#if RELOCO_FAULT_INJECTION_UNLIMITED_TLS
    auto current = detail::fault_slot<Tag>::get();
    RELOCO_ASSERT(current.has_value() && detail::tls_slot_value(*current) == static_cast<void *>(this),
                  "reloco::fault_injector destroyed out of order -- every fault_injector for a Tag on a thread "
                  "must be destroyed in strict reverse-construction order");
    auto restored = detail::fault_slot<Tag>::set(prev_);
    RELOCO_ASSERT(restored.has_value(), "reloco::fault_injection: TLS slot unavailable");
#else
    RELOCO_ASSERT(detail::fault_root_head() == this,
                  "reloco::fault_injector destroyed out of order -- every fault_injector on a "
                  "thread, across all Tags, must be destroyed in strict reverse-construction order");
    detail::fault_root_set_head(this->prev);
#endif
#endif
  }

  /** @brief Runs the hook directly, exactly as
   * `RELOCO_FAULT_POINT_ARGS(Tag, args...)` would if this were the
   * active instance for `Tag`. Exposed for direct, macro-free use (e.g.
   * from generic test helpers). */
  void invoke(Args &...args) const noexcept { hook_(args...); }

private:
  hook_type hook_;
#if defined(RELOCO_ENABLE_FAULT_INJECTION) && RELOCO_FAULT_INJECTION_UNLIMITED_TLS
  void *prev_{nullptr};
#endif
};

namespace detail {

/** @brief Extracts a callable's own parameter types (by value, reference
 * stripped) from its call operator, so `make_fault_injector` can deduce
 * `fault_injector<Tag, Args...>`'s `Args...` straight from a hook lambda
 * instead of the caller spelling them out a second time. Supports plain
 * function pointers and non-generic lambdas/function objects, both
 * `noexcept`-qualified and not (a `noexcept` call operator is a distinct
 * type since C++17, so each qualifier combination needs its own
 * specialization) -- a generic lambda's `operator()` is itself a
 * template and has no single address to take, so it is deliberately not
 * supported here.
 *
 * `bind<Target, Prefix...>` generalizes the same deduced `Args...` to any
 * other class template `Target<Prefix..., Args...>` (e.g. `Prefix...`
 * empty for `fault_injector` itself, or some wrapper's own leading
 * template parameters) -- this is what lets a separate header build
 * further hook-wrapping utilities (fire-once, conditional, ...) on top of
 * this same deduction without needing to duplicate or otherwise touch it. */
template <typename Callable> struct fault_hook_signature : fault_hook_signature<decltype(&Callable::operator())> {};

#define RELOCO_DETAIL_FAULT_HOOK_SIGNATURE(qualifiers)                                                                 \
  template <typename C, typename R, typename... A> struct fault_hook_signature<R (C::*)(A...) qualifiers> {            \
    template <typename Tag> using injector_type = fault_injector<Tag, std::remove_reference_t<A>...>;                  \
    template <template <typename...> class Target, typename... Prefix>                                                 \
    using bind = Target<Prefix..., std::remove_reference_t<A>...>;                                                     \
  }

RELOCO_DETAIL_FAULT_HOOK_SIGNATURE();
RELOCO_DETAIL_FAULT_HOOK_SIGNATURE(const);
RELOCO_DETAIL_FAULT_HOOK_SIGNATURE(noexcept);
RELOCO_DETAIL_FAULT_HOOK_SIGNATURE(const noexcept);

#undef RELOCO_DETAIL_FAULT_HOOK_SIGNATURE

template <typename R, typename... A> struct fault_hook_signature<R (*)(A...)> {
  template <typename Tag> using injector_type = fault_injector<Tag, std::remove_reference_t<A>...>;
  template <template <typename...> class Target, typename... Prefix>
  using bind = Target<Prefix..., std::remove_reference_t<A>...>;
};

template <typename R, typename... A> struct fault_hook_signature<R (*)(A...) noexcept> {
  template <typename Tag> using injector_type = fault_injector<Tag, std::remove_reference_t<A>...>;
  template <template <typename...> class Target, typename... Prefix>
  using bind = Target<Prefix..., std::remove_reference_t<A>...>;
};

/** @brief Constructs `fault_injector<Tag, Args...>`, deducing `Args...`
 * from @p hook's own call signature -- powers `RELOCO_FAULT_INJECTOR`.
 * Never itself gated by `RELOCO_ENABLE_FAULT_INJECTION`: `fault_injector`
 * exists (and is cheaply constructible/destructible) either way, exactly
 * like using its constructor directly. */
template <typename Tag, typename Hook>
[[nodiscard]] inline auto make_fault_injector(Hook &hook RELOCO_LIFETIMEBOUND) noexcept {
  return typename fault_hook_signature<Hook>::template injector_type<Tag>(hook);
}

} // namespace detail

#if defined(RELOCO_ENABLE_FAULT_INJECTION)

namespace detail {

/** @brief Returns the currently active `fault_injector<Tag, Args...>` on
 * the calling thread, or `nullptr` if none is armed. Under the default
 * shared-stack design, walks the single shared, per-thread stack looking
 * for the first (innermost) entry whose recorded signature matches
 * `Tag`/`Args...` -- `O(number of currently active fault_injectors on
 * this thread)`. Under `RELOCO_FAULT_INJECTION_UNLIMITED_TLS`, simply
 * reads `Tag`'s own private slot -- `O(1)`. */
template <typename Tag, typename... Args> [[nodiscard]] inline fault_injector<Tag, Args...> *fault_active() noexcept {
#if RELOCO_FAULT_INJECTION_UNLIMITED_TLS
  auto current = fault_slot<Tag>::get();
  RELOCO_ASSERT(current.has_value(), "reloco::fault_injection: TLS slot unavailable");
  RELOCO_UNSAFE("Tag's slot holds null or the live fault_injector<Tag, Args...> that set it (they pop in order)") {
    return static_cast<fault_injector<Tag, Args...> *>(tls_slot_value(*current));
  }
#else
  const span<const type_id> want = fault_signature<Tag, Args...>::ids.as_span();
  RELOCO_UNSAFE("the thread's stack links only live injectors (they pop in asserted order); a node whose signature "
                "matches Tag and Args... is a fault_injector<Tag, Args...>") {
    for (fault_node *node = fault_root_head(); node != nullptr; node = node->prev) {
      if (fault_signature_matches(node->sig, want))
        return static_cast<fault_injector<Tag, Args...> *>(node);
    }
  }
  return nullptr;
#endif
}

template <typename Tag, typename... Args> inline void fault_trigger(Args &...args) noexcept {
  if (auto *active = fault_active<Tag, Args...>())
    RELOCO_UNSAFE("fault_active returns null or a live injector of this thread") { active->invoke(args...); }
}

/** @brief The record of the fault point whose place @p Here knows, and that it is in the list. Using `listed` somewhere
 * is enough to have both made before `main`. */
template <typename Here> struct fault_record_of {
  static inline const fault_record record{Here::site()};
  static inline const bool listed = [] {
    RELOCO_UNSAFE("a static object, and its initializer runs once") { return fault_record::add(record); }
  }();
};

/** @brief Whether the call at @p Here has to fail, and with which error: asks who armed @p Tag, then who armed
 * `any_failure`. */
template <typename Tag, typename Here> [[nodiscard]] inline bool fault_fails(error &why) noexcept {
  const bool &listed = fault_record_of<Here>::listed; // a reference, so that the compiler keeps it
  const fault_site &site = fault_record_of<Here>::record.site();
  bool fails = false;
  fault_trigger<Tag>(fails, why, site);
  if (!fails) {
    fault_trigger<any_failure>(fails, why, site);
  }
  fault_record_of<Here>::record.count(fails && listed);
  return fails;
}

/** @brief Whether a test wants the mistake @p Tag. */
template <typename Tag> [[nodiscard]] inline bool fault_planted() noexcept {
  bool planted = false;
  fault_trigger<Tag>(planted);
  return planted;
}

} // namespace detail

#endif // RELOCO_ENABLE_FAULT_INJECTION

/**
 * @brief `true` if a `fault_injector<Tag, Args...>` is currently armed on
 * the calling thread; always `false` when `RELOCO_ENABLE_FAULT_INJECTION`
 * is not defined. Useful to skip preparing an expensive fault-point
 * argument unless a test has actually armed it.
 */
template <typename Tag, typename... Args> [[nodiscard]] inline bool fault_armed() noexcept {
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
  return detail::fault_active<Tag, Args...>() != nullptr;
#else
  return false;
#endif
}

} // namespace reloco

/**
 * @def RELOCO_FAULT_POINT(Tag)
 * @brief Marks an argument-less injectable fault point. No-op unless
 * `RELOCO_ENABLE_FAULT_INJECTION` is defined, in which case it invokes
 * the hook of whichever `reloco::fault_injector<Tag>` (if any) is
 * currently armed for `Tag` on the calling thread.
 */
/**
 * @def RELOCO_FAULT_POINT_ARGS(Tag, ...)
 * @brief Marks an injectable fault point exposing one or more local
 * variables (passed by name) to the armed hook, by reference. No-op
 * unless `RELOCO_ENABLE_FAULT_INJECTION` is defined; when disabled, the
 * arguments are never evaluated at all (matching `RELOCO_ASSERT`'s own
 * disabled-mode convention) -- pass only side-effect-free lvalue
 * expressions (ordinarily just bare variable names).
 */
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#define RELOCO_FAULT_POINT(Tag) ::reloco::detail::fault_trigger<Tag>()
#define RELOCO_FAULT_POINT_ARGS(Tag, ...) ::reloco::detail::fault_trigger<Tag>(__VA_ARGS__)
#else
#define RELOCO_FAULT_POINT(Tag) ((void)0)
#define RELOCO_FAULT_POINT_ARGS(Tag, ...) ((void)0)
#endif

/**
 * @def RELOCO_FAULT_FAIL(Tag, error)
 * @brief A place where a test can let the function fail: it returns this error, or the one that the test gives. The
 * function returns a `result`. Nothing at all unless `RELOCO_ENABLE_FAULT_INJECTION` is defined.
 *
 * @code
 * result<void> connection::send(span<const std::byte> data) noexcept {
 *   RELOCO_FAULT_FAIL(fault::send, error::connection_reset);
 * @endcode
 *
 * Tests use it through `RELOCO_TEST_EVERY_FAULT` and `RELOCO_INJECT` of test_faults.hpp. A hook of your own is a
 * `fault_injector<Tag, bool, error, const fault_site>`, which sets the `bool`. Use a tag for these points only.
 */
/**
 * @def RELOCO_FAULT_FAIL_AS(Tag, Type, error)
 * @brief The same for a function that returns something made from a `result`, such as an `optional<result<int>>`:
 * @p Type is this `result`, by a name without a comma in it.
 */
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#define RELOCO_FAULT_FAIL(Tag, ...) RELOCO_DETAIL_FAULT_RETURN(Tag, , __VA_ARGS__)
#define RELOCO_FAULT_FAIL_AS(Tag, Type, ...) RELOCO_DETAIL_FAULT_RETURN(Tag, Type, __VA_ARGS__)
#define RELOCO_DETAIL_FAULT_RETURN(Tag, Type, ...)                                                                     \
  do {                                                                                                                 \
    struct reloco_here {                                                                                               \
      static constexpr ::reloco::fault_site site() noexcept { return {#Tag, __FILE__, __LINE__}; }                     \
    };                                                                                                                 \
    ::reloco::error reloco_why = (__VA_ARGS__);                                                                        \
    if (::reloco::detail::fault_fails<Tag, reloco_here>(reloco_why)) {                                                 \
      return Type(::reloco::unexpected(reloco_why));                                                                   \
    }                                                                                                                  \
  } while (0)
#else
#define RELOCO_FAULT_FAIL(Tag, ...) ((void)0)
#define RELOCO_FAULT_FAIL_AS(Tag, Type, ...) ((void)0)
#endif

/**
 * @def RELOCO_PLANTED(Tag)
 * @brief False, unless a test has planted the mistake @p Tag, to show that it would notice it: see
 * `RELOCO_TEST_NOTICES` of test_negative.hpp. Always false unless `RELOCO_ENABLE_FAULT_INJECTION` is defined.
 *
 * @code
 * if (!RELOCO_PLANTED(mistake::no_check)) { RELOCO_RETURN_IF_ERROR(check(header)); }
 * @endcode
 */
#if defined(RELOCO_ENABLE_FAULT_INJECTION)
#define RELOCO_PLANTED(Tag) ::reloco::detail::fault_planted<Tag>()
#else
#define RELOCO_PLANTED(Tag) false
#endif

/**
 * @def RELOCO_FAULT_TAG(name)
 * @brief Declares @p name as an ordinary, otherwise-unused fault-point
 * `Tag` type (`struct name {};`), matching the convention every other
 * reloco `Tag` template parameter already uses. Purely a naming
 * convenience -- an equivalent hand-written `struct` works identically.
 */
#define RELOCO_FAULT_TAG(name)                                                                                         \
  struct name {}

/**
 * @def RELOCO_FAULT_INJECTOR(var, Tag, ...)
 * @brief Declares a hook local (`var##_hook`) followed by a
 * `reloco::fault_injector<Tag, Args...>` local named @p var that arms
 * `Tag` with it, deducing `Args...` automatically from the hook's own
 * call signature (see `detail::make_fault_injector`) -- the common case
 * of "one hook, one scoped guard, right here" in a single line, with no
 * risk of the dangling-temporary pitfall a hand-written inline lambda
 * argument would otherwise invite (the hook is always a named local,
 * declared immediately before @p var, so it necessarily outlives it).
 * @param var Name of the resulting `fault_injector` local; the hook
 * itself becomes `var##_hook`, declared just before it.
 * @param Tag Caller-defined tag type identifying the fault point (see
 * `RELOCO_FAULT_TAG`).
 * @param ... The hook: any expression producing a callable (ordinarily a
 * lambda literal) whose call operator is not a template (a generic
 * lambda's parameter types cannot be deduced this way -- construct a
 * `fault_injector<Tag, Args...>` directly instead in that case).
 * @code
 * RELOCO_FAULT_TAG(commit_race_point);
 * // ...
 * RELOCO_FAULT_INJECTOR(fi, commit_race_point, [](std::uint64_t &w) { w = 0xDEADBEEF; });
 * // `fi` is a reloco::fault_injector<commit_race_point, std::uint64_t>, already armed.
 * @endcode
 */
#define RELOCO_FAULT_INJECTOR(var, Tag, ...)                                                                           \
  auto var##_hook = __VA_ARGS__;                                                                                       \
  auto var = ::reloco::detail::make_fault_injector<Tag>(var##_hook)
