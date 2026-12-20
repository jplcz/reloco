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

/** Declares that both `this` and the named parameters capture a borrow (one attribute where the compiler takes only
 * one; `this` inside `lifetime_capture_by` is deprecated where `lifetime_capture_by_this` exists). */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::lifetime_capture_by_this) || RELOCO_HAS_ATTRIBUTE(lifetime_capture_by_this)
#define RELOCO_LIFETIME_CAPTURE_BY_THIS_AND(...) RELOCO_LIFETIME_CAPTURE_BY_THIS RELOCO_LIFETIME_CAPTURE_BY(__VA_ARGS__)
#else
#define RELOCO_LIFETIME_CAPTURE_BY_THIS_AND(...) RELOCO_LIFETIME_CAPTURE_BY(this, __VA_ARGS__)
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

#define RELOCO_PRAGMA(x) _Pragma(#x)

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
 * Use them as Rust uses explicit lifetimes, where elision would be wrong; everything elision says (the result
 * borrows the object or an argument) is said by RELOCO_LIFETIMEBOUND and RELOCO_LIFETIME_CAPTURE_BY_THIS, which
 * clang checks too. Where the body is seen (a header), reloco-tidy derives the borrow and needs no name; it
 * requires one on a declaration whose definition is in another file (a library's source) when the result borrows
 * only what the object borrows, unless RELOCO_LIFETIMEBOUND (the object, a stricter claim) is written instead.
 * A written name binds callers as a Rust signature does: it can only add a borrow. `reloco-annotation` checks
 * names against a body it sees and reports a name no `RELOCO_LT_RETURN` uses. Compiles to nothing for GCC/MSVC.
 */
/**
 * @def RELOCO_LT_RETURN
 * @brief Declares which named lifetime(s) the return value borrows from (see RELOCO_LT). Place it at the start of
 * the declaration; stack several to borrow from several lifetimes.
 */
/**
 * @def RELOCO_LT_INNER
 * @brief Tags what a parameter's referents borrow with lifetime `a`, so that RELOCO_LT_RETURN(a) makes the result
 * carry what an element of the argument borrows, not the argument itself: Rust's
 * `fn f<'t, 's>(ops: &'t [Op<'s>]) -> Error<'s>`. Place it after the parameter's name:
 * @code
 * RELOCO_LT_RETURN(ops) expected<value, parse_error> parse(span<const binary_op> ops RELOCO_LT_INNER(ops));
 * @endcode
 * Where the body is seen reloco-tidy derives this and needs no name; it requires one on a declaration whose
 * definition is in another file, and reports it where the body shows the result refers to the argument itself.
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
#define RELOCO_LT_INNER(name) [[clang::annotate("reloco_lt_inner:" #name)]]
#else
#define RELOCO_LT(name)
#define RELOCO_LT_RETURN(name)
#define RELOCO_LT_THIS(name)
#define RELOCO_LT_INNER(name)
#endif

/**
 * @def RELOCO_PHANTOM_BORROW
 * @brief Declares a class a phantom borrow, like Rust's `PhantomData<&'a T>`: it stores nothing, yet reloco-tidy
 * treats it as borrowing what its constructor takes by reference. A class that holds a non-memory resource it
 * borrows (a descriptor number, a handle) keeps one as a field to carry that lifetime. Use `phantom_borrow<T>`
 * (`phantom_borrow.hpp`) rather than marking classes directly. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_PHANTOM_BORROW [[clang::annotate("reloco_phantom_borrow")]]
#else
#define RELOCO_PHANTOM_BORROW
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
 * @def RELOCO_PIN_LINK
 * @brief Declares a class a pinned link, like the node of tokio's intrusive `LinkedList` with `Pin` and `Drop`: it
 * cannot move, and it unlinks itself as it goes, so its pointer members never outlive what they point at. Storing
 * into its links keeps no borrow of the node linked. reloco-tidy's `reloco-annotation` checks the shape behind the
 * promise: copy and move are deleted, and the destructor unlinks. `reloco::pin_list_hook` is the one reloco declares;
 * place it after the class key. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_PIN_LINK [[clang::annotate("reloco_pin_link")]]
#else
#define RELOCO_PIN_LINK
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
 * @def RELOCO_REQUIRE_SEND_IF
 * @brief RELOCO_REQUIRE_SEND where the constant @p cond holds, for a parameter of a template that crosses threads
 * only in some instantiations: a multi-threaded reactor's callbacks run on whichever thread drives it
 * (`void on_ready(F &&f RELOCO_REQUIRE_SEND_IF(Reactor::multi));`), as Rust bounds a generic impl with
 * `where F: Send`. `reloco-send-sync` reads @p cond in each instantiation. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_REQUIRE_SEND_IF(cond) [[clang::annotate("reloco_require_send", cond)]]
#else
#define RELOCO_REQUIRE_SEND_IF(cond)
#endif

/**
 * @def RELOCO_MAY_MIGRATE
 * @brief On a coroutine function: it may finish on another thread than the one that resumed it, so a coroutine that
 * awaits its task resumes there (rule T4). reloco-send-sync derives this from the body; a declaration whose body
 * callers cannot see must state it, and the definition is checked against what it says.
 * `RELOCO_MAY_MIGRATE_IF(cond)` states it where a constant holds (a coroutine over a multi-threaded reactor),
 * `RELOCO_STAYS_ON_THREAD` that it never does. Compile to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_MAY_MIGRATE [[clang::annotate("reloco_may_migrate", true)]]
#define RELOCO_MAY_MIGRATE_IF(cond) [[clang::annotate("reloco_may_migrate", cond)]]
#define RELOCO_STAYS_ON_THREAD [[clang::annotate("reloco_may_migrate", false)]]
#else
#define RELOCO_MAY_MIGRATE
#define RELOCO_MAY_MIGRATE_IF(cond)
#define RELOCO_STAYS_ON_THREAD
#endif

/**
 * @def RELOCO_STAYS_ON_THREAD_IF
 * @brief On a task class: where @p cond holds, every coroutine returning it stays on the thread that resumes it, as a
 * Rust future that is not Send runs on one thread (rule T4). reloco-tidy checks each such coroutine's body, and relies
 * on it where a coroutine awaits one it cannot see (through a function pointer or a vtable). `reloco::local_task` is
 * `task` with it set. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_STAYS_ON_THREAD_IF(cond) [[clang::annotate("reloco_stays_on_thread", cond)]]
#else
#define RELOCO_STAYS_ON_THREAD_IF(cond)
#endif

/**
 * @def RELOCO_KEEPS_BORROWS
 * @brief Marks a member function's parameter whose borrows the object keeps until it is destroyed, though the
 * argument itself is moved somewhere the analyzer cannot follow (a thread the object waits for): what the argument
 * borrows must outlive the object, as Rust's `Scope::spawn<F: 'scope>`. Unlike `lifetime_capture_by(this)` it says
 * nothing about the argument itself (a temporary closure may die at once). reloco-borrow honors it; it can only
 * make the analysis stricter. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_KEEPS_BORROWS [[clang::annotate("reloco_keeps_borrows")]]
#else
#define RELOCO_KEEPS_BORROWS
#endif

/**
 * @def RELOCO_REQUIRE_STATIC
 * @brief Marks a parameter whose argument may outlive every scope of the caller (handed to a thread that is not
 * joined before the caller returns, stored for the rest of the program): it must borrow nothing that dies before
 * the program ends (Rust's `'static` bound, as in `thread::spawn<F: Send + 'static>`). reloco-borrow reports a
 * borrow of a local or of what a parameter refers to flowing into it. Compiles to nothing for GCC/MSVC.
 */
#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)
#define RELOCO_REQUIRE_STATIC [[clang::annotate("reloco_require_static")]]
#else
#define RELOCO_REQUIRE_STATIC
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
 * @brief Declares that a `const char *` (or any pointer: `static_ref` marks its own) has static storage duration
 * (a string literal, or storage that lives for the whole program), so it can never dangle. `reloco-no-raw-pointer`
 * accepts such a pointer; any other `const char *` must be a `reloco::string_view`. `reloco-static-string` verifies
 * that every value returned or passed through a RELOCO_STATIC_STR declaration really is static. Place it after the `*`:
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

// ============================================================================
// reloco-tidy unsafe code
// ============================================================================

/**
 * @def RELOCO_UNSAFE
 * @brief Marks unsafe code, as Rust's `unsafe`: `RELOCO_UNSAFE("why this is sound") { ... }` on a block, or
 * `RELOCO_UNSAFE("what callers must ensure") void f();` on a function (whose calls are then unsafe code too).
 *
 * Inside, reloco-tidy allows what no check can prove sound: raw allocation and release, calls to unsafe
 * functions, dereferencing a raw pointer, pointer arithmetic, subscripts through a pointer, the C library's raw
 * memory functions and C functions taking raw pointers. It switches no check off: unsafe code is borrow-checked
 * like any other, as in Rust. The reason is required (reloco-tidy reports an empty one). Keep the block as small as
 * the operation it vouches for, and keep raw pointers behind safe wrappers (unique_ptr, rc, intrusive_ptr, span).
 */
#if defined(__clang__)
#define RELOCO_UNSAFE(reason) [[clang::annotate("reloco_unsafe", reason)]]
#else
#define RELOCO_UNSAFE(reason)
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
 * @def RELOCO_UNSAFE_ATTR
 * @brief The reason a promise attribute holds, as Rust 2024's unsafe attributes (`#[unsafe(no_mangle)]`). A
 * promise attribute tells the optimizer something about a function (its result is aligned, not null, the size of
 * an allocation) that it does not check: if it is false the behaviour is undefined. Each reloco macro for one takes
 * the reason, and reloco-tidy reports such an attribute without one. Compiles to nothing outside Clang.
 */
#if defined(__clang__)
#define RELOCO_UNSAFE_ATTR(reason) __attribute__((annotate("reloco_unsafe_attr", reason)))
#else
#define RELOCO_UNSAFE_ATTR(reason)
#endif

/**
 * Promises that the pointer a function returns has the given alignment, so the optimizer can vectorize loops over
 * it without an alignment check. Unsafe: give the reason it holds (see RELOCO_UNSAFE_ATTR).
 */
#if RELOCO_HAS_ATTRIBUTE(assume_aligned)
#define RELOCO_ASSUME_ALIGNED(alignment, reason) __attribute__((assume_aligned(alignment))) RELOCO_UNSAFE_ATTR(reason)
#else
#define RELOCO_ASSUME_ALIGNED(alignment, reason) RELOCO_UNSAFE_ATTR(reason)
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
  RELOCO_UNSAFE("the cast changes no constness: T is deduced from obj, so the pointer has obj's own type") {
    return const_cast<T *>(std::addressof(obj));
  }
}

} // namespace reloco::unsafe