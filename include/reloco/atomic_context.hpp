// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file atomic_context.hpp
 * @brief Annotations for reloco-tidy's `reloco-atomic-context` check: "might sleep" functions, "atomic only"
 * functions (per-CPU data), and the scopes that establish atomic context (interrupts or preemption disabled, a
 * spinlock held).
 *
 * All macros compile to nothing outside Clang. They only feed the static checker; they change no behaviour.
 * See docs/atomic-context.md for the full rule set and examples.
 */

#include "detail/compat.hpp"

#if RELOCO_HAS_CPP_ATTRIBUTE(clang::annotate)

/**
 * @def RELOCO_MIGHT_SLEEP
 * @brief The function (or, on a class, every member function and constructor of the class) may block or
 * reschedule: mutexes, condition variables, allocation that may wait, waiting for I/O. Calling it inside an atomic
 * scope is a violation. A function that only calls such functions is inferred to sleep too, so it needs no marker.
 */
#define RELOCO_MIGHT_SLEEP [[clang::annotate("reloco_might_sleep")]]

/**
 * @def RELOCO_ATOMIC_ONLY
 * @brief The function (or class) may only be called in atomic context, for example per-CPU data accessors that are
 * only meaningful while the thread cannot migrate. The body is itself analysed as atomic, so it must not sleep.
 */
#define RELOCO_ATOMIC_ONLY [[clang::annotate("reloco_atomic_only")]]

/**
 * @def RELOCO_ATOMIC_ENTRY
 * @brief The function is entered by hardware or by foreign code in atomic context (interrupt handler, IPI
 * handler, spinlock-held callback). Its body is analysed as atomic, but callers need not be atomic.
 */
#define RELOCO_ATOMIC_ENTRY [[clang::annotate("reloco_atomic_entry")]]

/**
 * @def RELOCO_ATOMIC_SCOPE
 * @brief On a class: a local object of this type holds an atomic scope from its construction to the end of its
 * enclosing block (RAII guards such as an IRQ guard, a preemption guard or a spinlock guard). Early `return`,
 * `break` and `continue` end the scope exactly where the destructor runs.
 */
#define RELOCO_ATOMIC_SCOPE [[clang::annotate("reloco_atomic_scope")]]

/**
 * @def RELOCO_ATOMIC_LOCK
 * @brief On a class: a lock whose holder runs in atomic context (a spinlock). Together with RELOCO_ATOMIC_GUARD it
 * makes `unique_lock<spin>`-style guards atomic scopes.
 */
#define RELOCO_ATOMIC_LOCK [[clang::annotate("reloco_atomic_lock")]]

/**
 * @def RELOCO_ATOMIC_GUARD
 * @brief On a class template (`lock_guard`, `unique_lock`): a specialisation over a RELOCO_ATOMIC_LOCK type is an
 * atomic scope for the lifetime of the guard object; over any other lock type it is not.
 */
#define RELOCO_ATOMIC_GUARD [[clang::annotate("reloco_atomic_guard")]]

/**
 * @def RELOCO_ENTER_ATOMIC
 * @brief On a function: calling it starts an atomic scope that lasts until a matching RELOCO_LEAVE_ATOMIC call
 * (`disable_preemption()`, `spin_lock()`). Prefer an RAII class with RELOCO_ATOMIC_SCOPE.
 */
#define RELOCO_ENTER_ATOMIC [[clang::annotate("reloco_enter_atomic")]]

/** @def RELOCO_LEAVE_ATOMIC @brief On a function: calling it ends one scope started by RELOCO_ENTER_ATOMIC. */
#define RELOCO_LEAVE_ATOMIC [[clang::annotate("reloco_leave_atomic")]]

/**
 * @def RELOCO_ATOMIC_CALLBACK
 * @brief On a parameter (after its name): a lambda passed for it runs in atomic context, e.g. the body handed to
 * `with_irq_disabled(F fn RELOCO_ATOMIC_CALLBACK)`. The lambda body is analysed with one extra atomic scope.
 */
#define RELOCO_ATOMIC_CALLBACK [[clang::annotate("reloco_atomic_callback")]]

/**
 * @def RELOCO_ATOMIC_TOKEN
 * @brief On a class: a proof-of-atomic-context token (`critical_section_token`, `preemption_disabled_token`). A
 * function that takes one by value or reference is analysed as atomic, and passing it on is accepted anywhere.
 */
#define RELOCO_ATOMIC_TOKEN [[clang::annotate("reloco_atomic_token")]]

#else

#define RELOCO_MIGHT_SLEEP
#define RELOCO_ATOMIC_ONLY
#define RELOCO_ATOMIC_ENTRY
#define RELOCO_ATOMIC_SCOPE
#define RELOCO_ATOMIC_LOCK
#define RELOCO_ATOMIC_GUARD
#define RELOCO_ENTER_ATOMIC
#define RELOCO_LEAVE_ATOMIC
#define RELOCO_ATOMIC_CALLBACK
#define RELOCO_ATOMIC_TOKEN

#endif
