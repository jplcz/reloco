// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lifetime.hpp @brief Compiler-specific lifetime, access, nullability, and Clang safe-buffers annotations. */

#include "detail/compat.hpp"
#include <memory>
#include <type_traits>
#include <utility>

// ============================================================================
// Lifetime and Bounds Safety Attribute Macros
// ============================================================================

#if RELOCO_HAS_CPP_ATTRIBUTE(clang::lifetimebound)
#define RELOCO_LIFETIMEBOUND [[clang::lifetimebound]]
#elif RELOCO_HAS_ATTRIBUTE(lifetimebound)
#define RELOCO_LIFETIMEBOUND __attribute__((lifetimebound))
#else
#define RELOCO_LIFETIMEBOUND
#endif

#if RELOCO_HAS_CPP_ATTRIBUTE(gsl::Owner)
#define RELOCO_OWNER [[gsl::Owner]]
#else
#define RELOCO_OWNER
#endif

#if RELOCO_HAS_CPP_ATTRIBUTE(gsl::Pointer)
#define RELOCO_POINTER [[gsl::Pointer]]
#else
#define RELOCO_POINTER
#endif

#if RELOCO_HAS_CPP_ATTRIBUTE(clang::unsafe_buffer_usage)
#define RELOCO_UNSAFE_BUFFER_USAGE [[clang::unsafe_buffer_usage]]
#elif RELOCO_HAS_ATTRIBUTE(unsafe_buffer_usage)
#define RELOCO_UNSAFE_BUFFER_USAGE __attribute__((unsafe_buffer_usage))
#else
#define RELOCO_UNSAFE_BUFFER_USAGE
#endif

/** Declares that another parameter or the return value captures a borrow. */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::lifetime_capture_by)
#define RELOCO_LIFETIME_CAPTURE_BY(...) [[clang::lifetime_capture_by(__VA_ARGS__)]]
#elif RELOCO_HAS_ATTRIBUTE(lifetime_capture_by)
#define RELOCO_LIFETIME_CAPTURE_BY(...) __attribute__((lifetime_capture_by(__VA_ARGS__)))
#else
#define RELOCO_LIFETIME_CAPTURE_BY(...)
#endif

/** Declares that a constructor or member function captures a borrow in `this`. */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::lifetime_capture_by_this)
#define RELOCO_LIFETIME_CAPTURE_BY_THIS [[clang::lifetime_capture_by_this]]
#elif RELOCO_HAS_ATTRIBUTE(lifetime_capture_by_this)
#define RELOCO_LIFETIME_CAPTURE_BY_THIS __attribute__((lifetime_capture_by_this))
#else
#define RELOCO_LIFETIME_CAPTURE_BY_THIS RELOCO_LIFETIME_CAPTURE_BY(this)
#endif

/**
 * Declares that a method completely resets the object's state.
 * Suppresses use-after-move warnings when the object is reused after calling this method.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::reinitializes)
#define RELOCO_REINITIALIZES [[clang::reinitializes]]
#elif RELOCO_HAS_ATTRIBUTE(reinitializes)
#define RELOCO_REINITIALIZES __attribute__((reinitializes))
#else
#define RELOCO_REINITIALIZES
#endif

// ============================================================================
// Clang Safe Buffers Pragma Control Blocks
// ============================================================================

/**
 * @def RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
 * @brief Suppresses or opts a block of code out of Clang's -Wunsafe-buffer-usage checks.
 *
 * Essential for implementing custom underlying containers, span bounds checkers,
 * or performance-critical low-level routines.
 */
/**
 * @def RELOCO_END_UNSAFE_BUFFER_USAGE
 * @brief Closes a block opened by RELOCO_BEGIN_UNSAFE_BUFFER_USAGE.
 */
#define RELOCO_PRAGMA(x) _Pragma(#x)

#if defined(__clang__)
#define RELOCO_BEGIN_UNSAFE_BUFFER_USAGE RELOCO_PRAGMA(clang unsafe_buffer_usage begin)
#define RELOCO_END_UNSAFE_BUFFER_USAGE RELOCO_PRAGMA(clang unsafe_buffer_usage end)
#else
#define RELOCO_BEGIN_UNSAFE_BUFFER_USAGE
#define RELOCO_END_UNSAFE_BUFFER_USAGE
#endif

/**
 * @def RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY
 * @brief Silences Clang's `-Wlifetime-safety-invalidation` for the destroy-then-free pattern.
 *
 * Destroying an object and then handing its address to the allocator is not a use of the object, but
 * Clang's lifetime analysis sees a pointer used after the destructor ran, and reports it at the
 * parameter, so wrap the whole function that does destroy-then-free:
 *
 * @code
 * RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY       // the pointer below is only the block to free afterwards
 * void destroy_node(allocator_ref alloc, header *node) noexcept {
 *   node->~header();                         // end the object's lifetime
 *   alloc.deallocate(node, sizeof(header));  // release the storage
 * }
 * RELOCO_END_ALLOW_USE_AFTER_DESTROY
 * @endcode
 *
 * Compiles to nothing on compilers without the warning.
 */
#if defined(__clang__)
#define RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY                                                                           \
  RELOCO_PRAGMA(clang diagnostic push)                                                                                 \
  RELOCO_PRAGMA(clang diagnostic ignored "-Wunknown-warning-option")                                                   \
  RELOCO_PRAGMA(clang diagnostic ignored "-Wlifetime-safety-invalidation")
#define RELOCO_END_ALLOW_USE_AFTER_DESTROY RELOCO_PRAGMA(clang diagnostic pop)
#else
#define RELOCO_BEGIN_ALLOW_USE_AFTER_DESTROY
#define RELOCO_END_ALLOW_USE_AFTER_DESTROY
#endif

// ============================================================================
// reloco-tidy Borrow Checker Exemption
// ============================================================================

/**
 * @def RELOCO_LT
 * @brief Rust-style named lifetime, for the one signature clang's hints cannot state: a member function whose
 * result borrows what the object borrows (its input), not the object, like Rust's
 * `fn next(&mut self) -> Event<'input>`. Tag the field that holds the borrow `RELOCO_LT(a)` (after its name) and the
 * function `RELOCO_LT_RETURN(a)`:
 * @code
 * RELOCO_LT_RETURN(input) result<data_event> next() noexcept;  // events stay valid across further calls
 * string_view text_ RELOCO_LT(input);
 * @endcode
 * A parameter may carry a name too, for a free function whose result borrows some parameters and not others.
 * reloco-tidy reads the names only where it cannot see the body (a function compiled in a source file); where it
 * can, `reloco-annotation` checks them against it, requires them on a declaration apart from its definition when
 * Rust's elision (the result borrows the object) would be wrong, and reports a name no `RELOCO_LT_RETURN` uses.
 * Anything else is said by RELOCO_LIFETIMEBOUND and RELOCO_LIFETIME_CAPTURE_BY_THIS. Compiles to nothing for
 * GCC/MSVC.
 */
/**
 * @def RELOCO_LT_RETURN
 * @brief Declares which named lifetime(s) the return value borrows from (see RELOCO_LT). Place it at the start of
 * the declaration; stack several to borrow from several lifetimes.
 */
/**
 * @def RELOCO_LT_THIS
 * @brief Tags the receiver (`*this`) of a member function with lifetime `a`, so that RELOCO_LT_RETURN(a) makes the
 * result borrow the object as well. Place it at the start of the declaration.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_LT(name) [[clang::annotate("reloco_lt:" #name)]]
#define RELOCO_LT_RETURN(name) [[clang::annotate("reloco_lt_return:" #name)]]
#define RELOCO_LT_THIS(name) [[clang::annotate("reloco_lt_this:" #name)]]
#else
#define RELOCO_LT(name)
#define RELOCO_LT_RETURN(name)
#define RELOCO_LT_THIS(name)
#endif

/**
 * @def RELOCO_SHARED_OWNER
 * @brief Declares a class a shared owner, like Rust's `Rc`/`Arc`/`Weak`: its pointer members carry no lifetime of
 * their own, so a shared owner built or assigned from another is another owner of what it shares, not a borrow of
 * that other object. What it hands out (`get()`, `operator*`) still borrows it, as `Rc`'s `Deref` does.
 * reloco-tidy's `reloco-annotation` checks the shape behind the promise: some copy from a shared owner acts on the
 * shared state (a count, a retain call), and the destructor releases. Place it after the class key, next to
 * `RELOCO_OWNER`. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_SHARED_OWNER [[clang::annotate("reloco_shared_owner")]]
#else
#define RELOCO_SHARED_OWNER
#endif

/**
 * @def RELOCO_FREES
 * @brief Declares that a function frees (or gives up, as `realloc` does) what the parameters it names point to,
 * counting from 0, like a Rust `extern` function whose signature takes ownership. reloco-tidy derives this from a
 * visible body; the declaration is for callers that see only it, such as a function defined in a source file.
 * `reloco-annotation` requires it on such a declaration and reports it where the body frees nothing. Place it first,
 * before the declaration's specifiers: `RELOCO_FREES(0) static void deallocate(void *ptr, std::size_t);`.
 * Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_FREES(...) [[clang::annotate("reloco_frees", __VA_ARGS__)]]
#else
#define RELOCO_FREES(...)
#endif

/**
 * @def RELOCO_CORO_LIFETIMEBOUND
 * @brief Marks a coroutine return type (`task`) whose coroutines borrow their reference parameters: a call such as
 * `worker(local)` borrows `local` for as long as the returned object lives, like a Rust `async fn` whose future
 * captures its borrows. Clang then rejects passing a temporary, and reloco-tidy follows the borrow into whatever keeps
 * the task (an executor). Functions that return the type without being coroutines need RELOCO_CORO_WRAPPER.
 */
/**
 * @def RELOCO_CORO_WRAPPER
 * @brief Marks a function that returns a RELOCO_CORO_LIFETIMEBOUND type without being a coroutine.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::coro_lifetimebound) && RELOCO_HAS_CPP_ATTRIBUTE(clang::coro_return_type)
#define RELOCO_CORO_LIFETIMEBOUND [[clang::coro_return_type]] [[clang::coro_lifetimebound]]
#define RELOCO_CORO_WRAPPER [[clang::coro_wrapper]]
#else
#define RELOCO_CORO_LIFETIMEBOUND
#define RELOCO_CORO_WRAPPER
#endif

/**
 * @def RELOCO_SEND
 * @brief Marks a class as safe to move to another thread (Rust's `Send`), overriding the structural
 * rule of `reloco-send-sync` (a class is Send when all members and bases are Send, owners are Send when
 * their template arguments are, and raw pointers, references and views are not). Place after the class key:
 * `struct RELOCO_SEND channel_end { ... };`. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_SEND [[clang::annotate("reloco_send")]]
#else
#define RELOCO_SEND
#endif

/**
 * @def RELOCO_NOT_SEND
 * @brief Marks a class as never movable to another thread (thread-affine handles, TLS-backed state), even if
 * its members look Send. Place after the class key. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_NOT_SEND [[clang::annotate("reloco_not_send")]]
#else
#define RELOCO_NOT_SEND
#endif

/**
 * @def RELOCO_SYNC
 * @brief Marks a class as safe to share by reference between threads (Rust's `Sync`): it is immutable,
 * atomic, or guards all mutation with a mutex. Without it, `reloco-send-sync` accepts types that are atomic, a
 * mutex, all-const, or a mutex owner whose other members are guarded. Place after the class key.
 * Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_SYNC [[clang::annotate("reloco_sync")]]
#else
#define RELOCO_SYNC
#endif

/**
 * @def RELOCO_REQUIRE_SEND
 * @brief Marks a parameter (callable or argument handed to another thread/task, e.g. `spawn`) as requiring
 * a Send argument; `reloco-send-sync` checks every call. Lambdas count as Send only when all captures are by
 * value and Send. Place after the parameter name: `void spawn(F fn RELOCO_REQUIRE_SEND);`. Compiles to nothing
 * for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_REQUIRE_SEND [[clang::annotate("reloco_require_send")]]
#else
#define RELOCO_REQUIRE_SEND
#endif

/**
 * @def RELOCO_REQUIRE_SYNC
 * @brief Marks a reference/pointer parameter whose referent is shared between threads and must be Sync
 * (`void share(const T &v RELOCO_REQUIRE_SYNC);`). Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_REQUIRE_SYNC [[clang::annotate("reloco_require_sync")]]
#else
#define RELOCO_REQUIRE_SYNC
#endif

/**
 * @def RELOCO_NS
 * @brief Poisons a pointer type with an address-space tag, e.g. `RELOCO_NS(user)` for system-call arguments or
 * `RELOCO_NS(guest)` for memory coming from a VM. Such a pointer is only a number in a foreign address space: it
 * may not be dereferenced, subscripted, passed where a normal pointer (or a pointer of another tag) is expected,
 * assigned across tags or cast between tags. Only a function marked `RELOCO_NS_TRANSLATOR` may turn it into a real
 * pointer. Enforced by `reloco-ns-pointer`. Place it after the `*` it qualifies:
 * `long sys_read(int fd, char *RELOCO_NS(user) buf, size_t n);` or in an alias
 * `using user_ptr = char *RELOCO_NS(user);`. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate_type)
#define RELOCO_NS(tag) [[clang::annotate_type("reloco_ns", #tag)]]
#else
#define RELOCO_NS(tag)
#endif

/**
 * @def RELOCO_STATIC_STR
 * @brief Declares that a `const char *` has static storage duration (a string literal, or storage that lives
 * for the whole program), so it can never dangle. `reloco-no-raw-pointer` accepts such a pointer; any other
 * `const char *` must be a `reloco::string_view`. `reloco-static-string` verifies that every value returned or
 * passed through a RELOCO_STATIC_STR declaration really is static. Place it after the `*`:
 * `const char *RELOCO_STATIC_STR name() const noexcept;`. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate_type)
#define RELOCO_STATIC_STR [[clang::annotate_type("reloco_static_str")]]
#else
#define RELOCO_STATIC_STR
#endif

/**
 * @def RELOCO_NS_TRANSLATOR
 * @brief Marks a function allowed to convert `RELOCO_NS` pointers: its body may dereference and cast them, and it
 * hands back a real pointer or copies the data out. Place it first in the declaration:
 * `RELOCO_NS_TRANSLATOR const char *translate(const char *RELOCO_NS(user) p, size_t n) noexcept;`.
 * Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_NS_TRANSLATOR [[clang::annotate("reloco_ns_translator")]]
#else
#define RELOCO_NS_TRANSLATOR
#endif

/**
 * @def RELOCO_EARLY_STATIC
 * @brief Marks a class (or a single static-storage variable) that must work during bare-metal startup, before
 * the C++ runtime has run constructors or registered destructors. `reloco-early-static` requires the class to be a
 * literal type with only constexpr constructors and a trivial destructor, and every static/global object of it to
 * be constant-initialised (`constexpr` or `constinit`), so the compiler emits it into `.data`/`.rodata` and no
 * dynamic initialiser or `atexit` registration is generated. Place it after the class key:
 * `struct RELOCO_EARLY_STATIC uart_regs { constexpr uart_regs() noexcept = default; };`.
 * Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_EARLY_STATIC [[clang::annotate("reloco_early_static")]]
#else
#define RELOCO_EARLY_STATIC
#endif

/**
 * @def RELOCO_CHECKED
 * @brief Declares that a class's `operator[]`, unary `operator*` and `operator->` perform bounds
 * or null checking (e.g. return a `result`, assert, or clamp). reloco-tidy's `reloco-checked-operator`
 * treats every *use* of those operators on a type that is not RELOCO_CHECKED as a violation, and
 * flags definitions that lack the marker. Put it before the operator declaration, or before the
 * class to cover all three: `RELOCO_CHECKED T &operator[](size_t i) & noexcept;`.
 * Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_CHECKED [[clang::annotate("reloco_checked")]]
#else
#define RELOCO_CHECKED
#endif

// ============================================================================
// reloco-tidy Safety Check Regions
// ============================================================================

/**
 * @def RELOCO_BEGIN_SAFE_CODE
 * @brief Opts a block of code in to the reloco-tidy safety checks.
 *
 * Projects that merely use reloco can run reloco-tidy with `SafeCodeMode: opt-in`
 * (see docs/safety-checker.md): only code between RELOCO_BEGIN_SAFE_CODE and
 * RELOCO_END_SAFE_CODE is checked, so third-party sources are never reported.
 * In the default `all` mode (reloco, microfmt, structo) the block is checked like
 * everything else.
 *
 * The macros expand to `#pragma region` / `#pragma endregion`, which every
 * supported compiler (GCC, Clang, MSVC) accepts silently, including under
 * -Wall -Wextra -Wpedantic -Wunknown-pragmas; they have no effect on compilation.
 * Regions do not nest: the innermost most-recent marker wins.
 */
/**
 * @def RELOCO_END_SAFE_CODE
 * @brief Closes a block opened by RELOCO_BEGIN_SAFE_CODE.
 */
/**
 * @def RELOCO_UNSAFE
 * @brief Marks unsafe code, as Rust's `unsafe`: `RELOCO_UNSAFE("why this is sound") { ... }` on a block, or
 * `RELOCO_UNSAFE("what callers must ensure") void f();` on a function (whose calls are then unsafe code too).
 *
 * Inside, reloco-tidy allows what no check can prove sound: raw allocation and release, calls to unsafe
 * functions, pointer arithmetic, subscripts through a pointer, the C library's raw memory functions. The reason is
 * required (reloco-tidy reports an empty one). Keep the block as small as the operation it vouches for.
 */
#if defined(__clang__)
#define RELOCO_UNSAFE(reason) [[clang::annotate("reloco_unsafe", reason)]]
#else
#define RELOCO_UNSAFE(reason)
#endif

/**
 * @def RELOCO_BEGIN_UNSAFE_CODE
 * @brief Opts a block out of the reloco-tidy safety checks (for deliberate low-level code
 * or vendored code inside an otherwise checked file). Prefer the unsafe_* tier and
 * RELOCO_UNSAFE_BUFFER_USAGE where possible; every use should carry a reason comment.
 */
/**
 * @def RELOCO_END_UNSAFE_CODE
 * @brief Closes a block opened by RELOCO_BEGIN_UNSAFE_CODE.
 */
// These are pure markers for reloco-tidy. GCC rejects `#pragma` (even via _Pragma) inside expressions and template
// bodies, where the markers are routinely placed, so they expand to nothing there.
#if defined(__GNUC__) && !defined(__clang__)
#define RELOCO_BEGIN_SAFE_CODE
#define RELOCO_END_SAFE_CODE
#define RELOCO_BEGIN_UNSAFE_CODE
#define RELOCO_END_UNSAFE_CODE
#else
#define RELOCO_BEGIN_SAFE_CODE RELOCO_PRAGMA(region reloco_safe_begin)
#define RELOCO_END_SAFE_CODE RELOCO_PRAGMA(endregion reloco_safe_end)
#define RELOCO_BEGIN_UNSAFE_CODE RELOCO_PRAGMA(region reloco_unsafe_begin)
#define RELOCO_END_UNSAFE_CODE RELOCO_PRAGMA(endregion reloco_unsafe_end)
#endif

// ============================================================================
// GCC False-Positive Bounds-Checking Pragma Control Blocks
// ============================================================================

/**
 * @def RELOCO_BEGIN_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE
 * @brief Suppresses GCC 11/12's `-Waddress` ("the address of ... will never
 * be NULL") on `if (ops->fn)` checks inside type-erased resolvers.
 *
 * Reason: the same generic code is instantiated for every `T`, and the
 * `type_operations` slot is a captureless lambda converted to a function
 * pointer for some `T` and `nullptr` for others (e.g. trivially
 * destructible types). The null check is therefore required for the
 * `nullptr` instantiations; GCC only sees the non-null instantiation and
 * flags it. The check is correct and cheap, so it is kept rather than
 * restructured. No-op on Clang/MSVC.
 */
/**
 * @def RELOCO_END_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE
 * @brief Closes a block opened by RELOCO_BEGIN_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE.
 */

/**
 * @def RELOCO_BEGIN_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE
 * @brief Suppresses GCC's `-Warray-bounds`/`-Wstringop-overread`/
 * `-Wstringop-overflow`/`-Waggressive-loop-optimizations` false positives
 * on generic, runtime-bounds-checked code: GCC's static range analysis can
 * misjudge a branch guarded by an early-return runtime check (e.g. `if
 * (index >= size) return ...;`) as reachable with an out-of-range
 * index/trip-count, and warns on the (never actually taken) pointer
 * arithmetic/`memmove` inside it. No-op on Clang/MSVC, which do not
 * exhibit this false positive.
 */
/**
 * @def RELOCO_END_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE
 * @brief Closes a block opened by RELOCO_BEGIN_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE.
 */
#if defined(__GNUC__) && !defined(__clang__)
#define RELOCO_BEGIN_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE                                                                \
  RELOCO_PRAGMA(GCC diagnostic push)                                                                                   \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Warray-bounds")                                                               \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Wstringop-overread")                                                          \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Wstringop-overflow")                                                          \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Waggressive-loop-optimizations")
#define RELOCO_END_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE RELOCO_PRAGMA(GCC diagnostic pop)
#define RELOCO_BEGIN_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE                                                               \
  RELOCO_PRAGMA(GCC diagnostic push)                                                                                   \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Waddress")
#define RELOCO_END_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE RELOCO_PRAGMA(GCC diagnostic pop)
#else
#define RELOCO_BEGIN_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE
#define RELOCO_END_SUPPRESS_GCC_ADDRESS_FALSE_POSITIVE
#define RELOCO_BEGIN_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE
#define RELOCO_END_SUPPRESS_GCC_BOUNDS_FALSE_POSITIVE
#endif

#if defined(__GNUC__) && !defined(__clang__)
#define RELOCO_BEGIN_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE                                                         \
  RELOCO_PRAGMA(GCC diagnostic push)                                                                                   \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Wmaybe-uninitialized")                                                        \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Wuninitialized")
#define RELOCO_END_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE RELOCO_PRAGMA(GCC diagnostic pop)
#else
#define RELOCO_BEGIN_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE
#define RELOCO_END_SUPPRESS_GCC_UNINITIALIZED_FALSE_POSITIVE
#endif

/**
 * @def RELOCO_BEGIN_SUPPRESS_PEDANTIC_INT128
 * @brief Suppresses the `-Wpedantic` "ISO C++ does not support '__int128'"
 * warning around deliberate, feature-tested (`__SIZEOF_INT128__`) use of the
 * `__int128`/`unsigned __int128` GCC/Clang extension. No-op on MSVC, which
 * doesn't support the extension (and thus never reaches this code) in the
 * first place.
 */
/**
 * @def RELOCO_END_SUPPRESS_PEDANTIC_INT128
 * @brief Closes a block opened by RELOCO_BEGIN_SUPPRESS_PEDANTIC_INT128.
 */
#if defined(__GNUC__) || defined(__clang__)
#define RELOCO_BEGIN_SUPPRESS_PEDANTIC_INT128                                                                          \
  RELOCO_PRAGMA(GCC diagnostic push)                                                                                   \
  RELOCO_PRAGMA(GCC diagnostic ignored "-Wpedantic")
#define RELOCO_END_SUPPRESS_PEDANTIC_INT128 RELOCO_PRAGMA(GCC diagnostic pop)
#else
#define RELOCO_BEGIN_SUPPRESS_PEDANTIC_INT128
#define RELOCO_END_SUPPRESS_PEDANTIC_INT128
#endif

// ============================================================================
// Nullability Attributes (GCC / Clang Static Analyzer)
// ============================================================================

#if RELOCO_HAS_ATTRIBUTE(nonnull)
#define RELOCO_NONNULL(...) __attribute__((nonnull(__VA_ARGS__)))
#else
#define RELOCO_NONNULL(...)
#endif

// ============================================================================
// Function Purity & Constness (Optimizer & Side-Effect Safety)
// ============================================================================

#if RELOCO_HAS_ATTRIBUTE(pure)
#define RELOCO_ATTR_PURE __attribute__((pure))
#else
#define RELOCO_ATTR_PURE
#endif

#if RELOCO_HAS_ATTRIBUTE(const)
#define RELOCO_ATTR_CONST __attribute__((const))
#else
#define RELOCO_ATTR_CONST
#endif

// ============================================================================
// Compiler Buffer Access Attributes (GCC/Clang -Wstringop-overflow)
// ============================================================================

#if RELOCO_HAS_ATTRIBUTE(access)
#define RELOCO_ATTR_ACCESS(mode, ptr_idx) __attribute__((access(mode, ptr_idx)))
#define RELOCO_ATTR_ACCESS_SIZE(mode, ptr_idx, size_idx) __attribute__((access(mode, ptr_idx, size_idx)))
#else
#define RELOCO_ATTR_ACCESS(mode, ptr_idx)
#define RELOCO_ATTR_ACCESS_SIZE(mode, ptr_idx, size_idx)
#endif

// ============================================================================
// Modern Memory & String Safety
// ============================================================================

/**
 * Marks char arrays as explicitly NOT null-terminated. Prevents compiler warnings
 * when using string functions (like strncpy) on raw GDB payload buffers.
 */
#if RELOCO_HAS_ATTRIBUTE(nonstring)
#define RELOCO_NONSTRING __attribute__((nonstring))
#else
#define RELOCO_NONSTRING
#endif

/**
 * Pairs a GCC heap-like allocator with its specific deallocator for
 * `-Wmismatched-dealloc`.
 */
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 11 && RELOCO_HAS_ATTRIBUTE(malloc)
#define RELOCO_MALLOC_PAIR(deallocator) __attribute__((malloc(deallocator)))
#else
#define RELOCO_MALLOC_PAIR(deallocator)
#endif

/**
 * Informs the compiler that a returned pointer (e.g., from the scratch_allocator)
 * is guaranteed to have a specific byte alignment, allowing aggressive SIMD/vectorization optimizations.
 */
#if RELOCO_HAS_ATTRIBUTE(assume_aligned)
#define RELOCO_ASSUME_ALIGNED(alignment) __attribute__((assume_aligned(alignment)))
#else
#define RELOCO_ASSUME_ALIGNED(alignment)
#endif

// ============================================================================
// Compile-Time Diagnostics (Clang Specific)
// ============================================================================

/**
 * Triggers a custom compile-time error/warning if a condition is met.
 * Perfect for preventing invalid GDB packet sizes or unaligned scratch buffers at compile time.
 * Usage: RELOCO_DIAGNOSE_IF(size > 1024, "Packet size too large", "error")
 */
#if defined(__clang__) && RELOCO_HAS_ATTRIBUTE(diagnose_if)
#define RELOCO_DIAGNOSE_IF(cond, msg, type) __attribute__((diagnose_if(cond, msg, type)))
#else
#define RELOCO_DIAGNOSE_IF(cond, msg, type)
#endif

// ============================================================================
// Control Flow & State Machine Optimizations
// ============================================================================

/**
 * Requires a guaranteed tail call when placed on a return statement.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::musttail)
#define RELOCO_MUSTTAIL [[clang::musttail]]
#else
#define RELOCO_MUSTTAIL
#endif

/** Marks error-handling or fallback paths (like NAK generation) to be moved out of the hot instruction cache. */
#if RELOCO_HAS_ATTRIBUTE(cold)
#define RELOCO_COLD __attribute__((cold))
#else
#define RELOCO_COLD
#endif

#if RELOCO_HAS_ATTRIBUTE(hot)
#define RELOCO_HOT __attribute__((hot))
#else
#define RELOCO_HOT
#endif

// ============================================================================
// Consumed State / Typestate Annotations (Clang Static Analyzer)
// ============================================================================
// These let Clang's -Wconsumed analysis track monotonic object state.

/**
 * Marks a class as having a trackable lifetime state (e.g., "unconsumed", "consumed").
 * @example class RELOCO_CONSUMABLE(unconsumed) packet_writer { ...
 */
#if defined(__clang__) && RELOCO_HAS_ATTRIBUTE(consumable)
#define RELOCO_CONSUMABLE(state) __attribute__((consumable(state)))
#else
#define RELOCO_CONSUMABLE(state)
#endif

/**
 * Restricts a method so it can only be called in a specific state.
 * Clang requires the state names as quoted string literals here (unlike
 * @c RELOCO_CONSUMABLE, @c RELOCO_SET_TYPESTATE, and
 * @c RELOCO_RETURN_TYPESTATE, which take bare identifiers).
 * @example void write() RELOCO_CALLABLE_WHEN("unconsumed");
 */
#if defined(__clang__) && RELOCO_HAS_ATTRIBUTE(callable_when)
#define RELOCO_CALLABLE_WHEN(...) __attribute__((callable_when(__VA_ARGS__)))
#else
#define RELOCO_CALLABLE_WHEN(...)
#endif

/**
 * Transitions the lifetime state of the object upon calling this method.
 * @example string_view finalize() RELOCO_SET_TYPESTATE(consumed);
 */
#if defined(__clang__) && RELOCO_HAS_ATTRIBUTE(set_typestate)
#define RELOCO_SET_TYPESTATE(state) __attribute__((set_typestate(state)))
#else
#define RELOCO_SET_TYPESTATE(state)
#endif

/**
 * Indicates what state an object is in when returned from a function.
 */
#if defined(__clang__) && RELOCO_HAS_ATTRIBUTE(return_typestate)
#define RELOCO_RETURN_TYPESTATE(state) __attribute__((return_typestate(state)))
#else
#define RELOCO_RETURN_TYPESTATE(state)
#endif

/**
 * Informs the analyzer that if this method returns true, the object is in the given state.
 * @example bool has_value() const RELOCO_TEST_TYPESTATE(unconsumed);
 */
#if defined(__clang__) && RELOCO_HAS_ATTRIBUTE(test_typestate)
#define RELOCO_TEST_TYPESTATE(state) __attribute__((test_typestate(state)))
#else
#define RELOCO_TEST_TYPESTATE(state)
#endif

// ============================================================================
// Unsafe Pointer Utilities & Unwrapping Boundaries
// ============================================================================

namespace reloco::unsafe {

template <typename To, typename From> [[nodiscard]] constexpr To *ptr_cast(From *ptr) noexcept {
  return reinterpret_cast<To *>(ptr);
}

template <typename To, typename From> [[nodiscard]] constexpr const To *ptr_cast(const From *ptr) noexcept {
  return reinterpret_cast<const To *>(ptr);
}

template <typename T> [[nodiscard]] constexpr T *unchecked_address(T &obj) noexcept {
  return const_cast<T *>(std::addressof(obj));
}

} // namespace reloco::unsafe