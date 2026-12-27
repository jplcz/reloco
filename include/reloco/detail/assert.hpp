// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "../lifetime.hpp"
#include "compat.hpp"

#if defined(RELOCO_KERNEL) && !defined(RELOCO_KERNEL_PANIC)
#error                                                                                                                 \
    "RELOCO_KERNEL requires RELOCO_KERNEL_PANIC(expression, file, line, message) to be defined before the first inclusion of assert.hpp. Implement it against the target's panic/log facility, e.g. a printf-like kernel panic function, or, in the worst case, a sequence of raw string writes."
#endif

#if RELOCO_HAS_STDIO && !defined(RELOCO_DISABLE_ASSERT_STDIO)
#include <cstdio>
#endif

#if !defined(RELOCO_KERNEL)
#include <atomic>
#endif

namespace reloco {

#if !defined(RELOCO_KERNEL)

using assert_handler_t = void (*)(const char *expression, const char *file, int line, const char *message);

namespace detail {

inline void default_assert_handler(const char *expr, const char *file, int line, const char *msg) {
#if !RELOCO_HAS_STDIO || defined(RELOCO_DISABLE_ASSERT_STDIO)
  (void)expr;
  (void)file;
  (void)line;
  (void)msg;
#else

  RELOCO_UNSAFE("fprintf with a literal format and NUL-terminated strings from the assert macro") {
    std::fprintf(stderr, "[RELOCO ASSERT] Failure: %s\nAt: %s:%d\nMessage: %s\n", expr, file, line, msg);
  }

#endif
}

// The installed handler, shared by every thread: an atomic, so installing one while another thread's assert fails is
// no data race (Rust keeps its panic hook behind a lock for the same reason).
inline std::atomic<assert_handler_t> &handler_slot() noexcept {
  static std::atomic<assert_handler_t> handler{default_assert_handler};
  return handler;
}

inline assert_handler_t get_handler_ptr() noexcept { return handler_slot().load(std::memory_order_acquire); }

} // namespace detail

inline void set_assert_handler(assert_handler_t new_handler) {
  detail::handler_slot().store(new_handler, std::memory_order_release);
}

#endif // !RELOCO_KERNEL

} // namespace reloco

// In kernel/freestanding builds (RELOCO_KERNEL defined), assert failures
// call the port-supplied RELOCO_KERNEL_PANIC(expression, file, line,
// message) macro directly instead of going through the runtime,
// function-pointer-based assert_handler_t indirection used on hosted
// platforms. This keeps the failure path free of runtime dispatch and lets
// the port route straight into its own panic/log facility.
#if defined(RELOCO_KERNEL)
#define RELOCO_DETAIL_KERNEL_PANIC(expression, file, line, message)                                                    \
  RELOCO_UNSAFE("the port's panic function reads these NUL-terminated strings and keeps none of them") {               \
    RELOCO_KERNEL_PANIC(expression, file, line, message);                                                              \
  }
#define RELOCO_DETAIL_ASSERT_FAIL(cond, ...) RELOCO_DETAIL_KERNEL_PANIC(#cond, __FILE__, __LINE__, "" __VA_ARGS__)
#define RELOCO_DETAIL_ASSERT_FAIL_MSG(cond, msg_expr)                                                                  \
  const char *const reloco_assert_message = (msg_expr);                                                                \
  RELOCO_DETAIL_KERNEL_PANIC(#cond, __FILE__, __LINE__, reloco_assert_message)
#define RELOCO_DETAIL_ASSERT_FAIL_LOC(cond, file, line, ...)                                                           \
  RELOCO_DETAIL_KERNEL_PANIC(#cond, (file), (line), "" __VA_ARGS__)
#define RELOCO_DETAIL_ASSERT_FAIL_MSG_LOC(cond, file, line, msg_expr)                                                  \
  const char *const reloco_assert_message = (msg_expr);                                                                \
  RELOCO_DETAIL_KERNEL_PANIC(#cond, (file), (line), reloco_assert_message)
#else
#define RELOCO_DETAIL_ASSERT_FAIL(cond, ...)                                                                           \
  ::reloco::detail::get_handler_ptr()(#cond, __FILE__, __LINE__, "" __VA_ARGS__)
#define RELOCO_DETAIL_ASSERT_FAIL_MSG(cond, msg_expr)                                                                  \
  ::reloco::detail::get_handler_ptr()(#cond, __FILE__, __LINE__, (msg_expr))
#define RELOCO_DETAIL_ASSERT_FAIL_LOC(cond, file, line, ...)                                                           \
  ::reloco::detail::get_handler_ptr()(#cond, (file), (line), "" __VA_ARGS__)
#define RELOCO_DETAIL_ASSERT_FAIL_MSG_LOC(cond, file, line, msg_expr)                                                  \
  ::reloco::detail::get_handler_ptr()(#cond, (file), (line), (msg_expr))
#endif

// RELOCO_ASSERT always checks, as Rust's assert!: unsafe code cites it as the reason it is sound. Defining
// RELOCO_DISABLE_ASSERT only drops the message and the handler: a failed check traps. (It never turns into an
// optimizer promise: a false one would be undefined behaviour.) RELOCO_DEBUG_ASSERT is the one that compiles out.
#if defined(RELOCO_DISABLE_ASSERT)
#define RELOCO_ASSERT(cond, ...)                                                                                       \
  do {                                                                                                                 \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY { RELOCO_TRAP(); }                                                                               \
  } while (0)
#else
#define RELOCO_ASSERT(cond, ...)                                                                                       \
  do {                                                                                                                 \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY {                                                                                                \
        RELOCO_DETAIL_ASSERT_FAIL(cond, __VA_ARGS__);                                                                  \
        RELOCO_TRAP();                                                                                                 \
      }                                                                                                                \
  } while (0)
#endif

// Like `RELOCO_ASSERT`, but @p msg_expr is an arbitrary runtime
// `const char *` expression (e.g. a caller-supplied `expect(msg)`
// argument) rather than a string literal folded in at the call site via
// `""`-concatenation -- use this instead of `RELOCO_ASSERT(cond, msg)`
// whenever the message isn't known until runtime.
#if defined(RELOCO_DISABLE_ASSERT)
#define RELOCO_ASSERT_MSG(cond, msg_expr)                                                                              \
  do {                                                                                                                 \
    (void)(msg_expr);                                                                                                  \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY { RELOCO_TRAP(); }                                                                               \
  } while (0)
#else
#define RELOCO_ASSERT_MSG(cond, msg_expr)                                                                              \
  do {                                                                                                                 \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY {                                                                                                \
        RELOCO_DETAIL_ASSERT_FAIL_MSG(cond, msg_expr);                                                                 \
        RELOCO_TRAP();                                                                                                 \
      }                                                                                                                \
  } while (0)
#endif

// Like `RELOCO_ASSERT`, but @p file/@p line are supplied explicitly
// instead of being taken from `__FILE__`/`__LINE__` at the macro's own
// expansion site -- for a caller-location-aware wrapper (e.g.
// `unique_lock`/`shared_lock`, see `call_location.hpp`) that wants a
// failing precondition attributed to *its own caller's* site rather
// than a line inside the wrapper itself. Pass `nullptr` for @p file
// when no real location is available (e.g. a release-mode
// `release_call_location_ref` call site); the failure is then reported
// exactly like a plain `RELOCO_ASSERT` would, since every assert
// handler (`default_assert_handler`, `RELOCO_KERNEL_PANIC`) already
// treats a null `file` as "no location".
#if defined(RELOCO_DISABLE_ASSERT)
#define RELOCO_ASSERT_LOC(cond, file, line, ...)                                                                       \
  do {                                                                                                                 \
    (void)(file);                                                                                                      \
    (void)(line);                                                                                                      \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY { RELOCO_TRAP(); }                                                                               \
  } while (0)
#else
#define RELOCO_ASSERT_LOC(cond, file, line, ...)                                                                       \
  do {                                                                                                                 \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY {                                                                                                \
        RELOCO_DETAIL_ASSERT_FAIL_LOC(cond, (file), (line), __VA_ARGS__);                                              \
        RELOCO_TRAP();                                                                                                 \
      }                                                                                                                \
  } while (0)
#endif

// Like `RELOCO_ASSERT_MSG`, but with an explicit @p file/@p line pair --
// see `RELOCO_ASSERT_LOC` above for why/when to use this instead of
// `RELOCO_ASSERT_MSG`.
#if defined(RELOCO_DISABLE_ASSERT)
#define RELOCO_ASSERT_MSG_LOC(cond, file, line, msg_expr)                                                              \
  do {                                                                                                                 \
    (void)(file);                                                                                                      \
    (void)(line);                                                                                                      \
    (void)(msg_expr);                                                                                                  \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY { RELOCO_TRAP(); }                                                                               \
  } while (0)
#else
#define RELOCO_ASSERT_MSG_LOC(cond, file, line, msg_expr)                                                              \
  do {                                                                                                                 \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY {                                                                                                \
        RELOCO_DETAIL_ASSERT_FAIL_MSG_LOC(cond, (file), (line), msg_expr);                                             \
        RELOCO_TRAP();                                                                                                 \
      }                                                                                                                \
  } while (0)
#endif

// RELOCO_DEBUG_ASSERT compiles out in release builds (Rust's debug_assert!): it checks nothing there, so no unsafe
// code may cite it as the reason it is sound. It never becomes an optimizer promise.
#if defined(NDEBUG) && !defined(RELOCO_DEBUG)
#define RELOCO_DEBUG_ASSERT(cond, ...) (void)0
#else
#define RELOCO_DEBUG_ASSERT(cond, ...)                                                                                 \
  do {                                                                                                                 \
    if (!(cond))                                                                                                       \
      RELOCO_UNLIKELY {                                                                                                \
        RELOCO_DETAIL_ASSERT_FAIL(cond, __VA_ARGS__);                                                                  \
        RELOCO_TRAP();                                                                                                 \
      }                                                                                                                \
  } while (0)
#endif
