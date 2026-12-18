// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule T3: nothing sleeps in atomic context, and what needs atomic context runs only in it. Atomic context is held
// while interrupts or preemption are off or a spinlock is held: a call that may block there deadlocks or stalls the
// CPU, and per-CPU data read outside it may belong to another CPU by the time it is used.
//
// Rust:      Rust for Linux's klint, which tracks the preemption count statically; the kernel's might_sleep() and
//            lockdep, which check it at run time.
// Prevents:  sleeping with a spinlock held or interrupts off (deadlock, scheduling while atomic); per-CPU data used
//            after the task migrated.
// Derived:   a function sleeps when it calls one that sleeps, through every body the analysis sees. The depth is
//            tracked over each path: an atomic scope object holds it until its destructor runs, a guard over an
//            atomic lock is such a scope, and a lock wrapping or deriving from an atomic lock is one.
// Declared:  RELOCO_MIGHT_SLEEP on what blocks and RELOCO_ATOMIC_ONLY on what needs atomic context, for the leaf
//            functions whose bodies cannot show it; RELOCO_ATOMIC_SCOPE, RELOCO_ATOMIC_LOCK, RELOCO_ATOMIC_GUARD,
//            RELOCO_ENTER_ATOMIC / RELOCO_LEAVE_ATOMIC, RELOCO_ATOMIC_TOKEN, RELOCO_ATOMIC_ENTRY and
//            RELOCO_ATOMIC_CALLBACK for where atomic context begins and ends. No marker exempts a call: one that
//            sleeps only in another configuration is silenced at the call with NOLINT and the reason.
// checks: reloco-atomic-context

#define MIGHT_SLEEP [[clang::annotate("reloco_might_sleep")]]
#define ATOMIC_ONLY [[clang::annotate("reloco_atomic_only")]]
#define ATOMIC_ENTRY [[clang::annotate("reloco_atomic_entry")]]
#define ATOMIC_SCOPE [[clang::annotate("reloco_atomic_scope")]]
#define ATOMIC_LOCK [[clang::annotate("reloco_atomic_lock")]]
#define ATOMIC_GUARD [[clang::annotate("reloco_atomic_guard")]]
#define ENTER_ATOMIC [[clang::annotate("reloco_enter_atomic")]]
#define LEAVE_ATOMIC [[clang::annotate("reloco_leave_atomic")]]
#define ATOMIC_CALLBACK [[clang::annotate("reloco_atomic_callback")]]
#define ATOMIC_TOKEN [[clang::annotate("reloco_atomic_token")]]

namespace t3 {

// Constructing one turns interrupts off until the end of the enclosing block.
class ATOMIC_SCOPE irq_guard {
public:
  irq_guard() noexcept;
  ~irq_guard() noexcept;
  irq_guard(const irq_guard &) = delete;
};
// A proof that the caller holds atomic context.
class ATOMIC_TOKEN irq_token {};

MIGHT_SLEEP void block_on_io() noexcept;
ATOMIC_ONLY int cpu_local() noexcept;
ENTER_ATOMIC void preempt_off() noexcept;
LEAVE_ATOMIC void preempt_on() noexcept;
template <typename F> void with_irq_disabled(F fn ATOMIC_CALLBACK) noexcept { fn(); }

// Every member of a class marked as sleeping sleeps.
class MIGHT_SLEEP mutex {
public:
  void lock() noexcept;
};

class ATOMIC_LOCK spin {
public:
  ENTER_ATOMIC void lock() noexcept;
  LEAVE_ATOMIC void unlock() noexcept;
};
class plain_mutex {
public:
  void lock() noexcept;
  void unlock() noexcept;
};
template <typename L> class ATOMIC_GUARD lock_guard {
public:
  explicit lock_guard(L &l) noexcept : l_(l) { l_.lock(); }
  ~lock_guard() noexcept { l_.unlock(); }
  lock_guard(const lock_guard &) = delete;

private:
  L &l_;
};
// A lock extended by derivation or composition stays an atomic lock.
class derived_spin : public spin {};
class wrapped_spin {
public:
  void lock() noexcept { m_.lock(); }
  void unlock() noexcept { m_.unlock(); }

private:
  spin m_;
};
class wrapped_mutex {
public:
  void lock() noexcept { m_.lock(); }
  void unlock() noexcept { m_.unlock(); }

private:
  plain_mutex m_;
};

void helper_sleeps() noexcept { block_on_io(); }
void middle() noexcept { helper_sleeps(); }
void helper_pure() noexcept {}

// case: good sleep_outside_scope
void good_sleep_outside_scope() noexcept { block_on_io(); }

// case: bad sleep_in_scope
void bad_sleep_in_scope() noexcept {
  irq_guard g;
  block_on_io(); // expect: reloco-atomic-context
}

// case: good scope_ended
void good_scope_ended() noexcept {
  {
    irq_guard g;
    (void)cpu_local();
  }
  block_on_io();
}

// case: bad member_of_sleeping_class
void bad_member_of_sleeping_class(mutex &m) noexcept {
  irq_guard g;
  m.lock(); // expect: reloco-atomic-context
}

// case: bad scope_on_one_path
void bad_scope_on_one_path(bool c) noexcept {
  if (c) {
    irq_guard g;
    (void)cpu_local();
  }
  (void)cpu_local(); // expect: reloco-atomic-context
}

// case: bad early_return_keeps_scope
void bad_early_return_keeps_scope(bool c) noexcept {
  irq_guard g;
  if (c)
    return;
  block_on_io(); // expect: reloco-atomic-context
}

// case: bad atomic_only_unprotected
void bad_atomic_only_unprotected() noexcept {
  (void)cpu_local(); // expect: reloco-atomic-context
}

// case: good atomic_only_guarded
void good_atomic_only_guarded() noexcept {
  irq_guard g;
  (void)cpu_local();
}

// case: good atomic_only_caller
ATOMIC_ONLY void good_atomic_only_caller() noexcept { (void)cpu_local(); }

// case: bad atomic_only_sleeps
ATOMIC_ONLY void bad_atomic_only_sleeps() noexcept {
  block_on_io(); // expect: reloco-atomic-context
}

// case: bad calls_atomic_only_function
void bad_calls_atomic_only_function() noexcept {
  good_atomic_only_caller(); // expect: reloco-atomic-context
}

// case: bad interrupt_handler_sleeps
ATOMIC_ENTRY void bad_interrupt_handler_sleeps() noexcept {
  (void)cpu_local();
  block_on_io(); // expect: reloco-atomic-context
}

// case: good enter_leave
void good_enter_leave() noexcept {
  preempt_off();
  (void)cpu_local();
  preempt_on();
  block_on_io();
}

// case: bad between_enter_and_leave
void bad_between_enter_and_leave() noexcept {
  preempt_off();
  block_on_io(); // expect: reloco-atomic-context
  preempt_on();
}

// case: good with_token
void good_with_token(irq_token) noexcept { (void)cpu_local(); }

// case: bad token_sleeps
void bad_token_sleeps(irq_token) noexcept {
  block_on_io(); // expect: reloco-atomic-context
}

// case: good atomic_callback
void good_atomic_callback() noexcept {
  with_irq_disabled([] { (void)cpu_local(); });
}

// case: bad atomic_callback_sleeps
void bad_atomic_callback_sleeps() noexcept {
  with_irq_disabled([] {
    block_on_io(); // expect: reloco-atomic-context
  });
}

// case: bad lambda_created_in_scope
// A lambda is judged in the state where it is created.
void bad_lambda_created_in_scope() noexcept {
  irq_guard g;
  auto f = [] { block_on_io(); }; // expect: reloco-atomic-context
  f();
}

// case: bad sleeps_transitively
void bad_sleeps_transitively() noexcept {
  irq_guard g;
  middle(); // expect: reloco-atomic-context
}

// case: good callee_does_not_sleep
void good_callee_does_not_sleep() noexcept {
  irq_guard g;
  helper_pure();
}

// case: bad contradictory_markers
MIGHT_SLEEP ATOMIC_ONLY void bad_contradictory_markers() noexcept; // expect: reloco-atomic-context

// case: bad guard_over_spin
void bad_guard_over_spin(spin &s) noexcept {
  lock_guard<spin> g(s);
  block_on_io(); // expect: reloco-atomic-context
}

// case: good guard_over_plain_mutex
void good_guard_over_plain_mutex(plain_mutex &m) noexcept {
  lock_guard<plain_mutex> g(m);
  block_on_io();
}

// case: bad direct_spin
void bad_direct_spin(spin &s) noexcept {
  s.lock();
  block_on_io(); // expect: reloco-atomic-context
  s.unlock();
}

// case: good after_spin_unlock
void good_after_spin_unlock(spin &s) noexcept {
  s.lock();
  (void)cpu_local();
  s.unlock();
  block_on_io();
}

// case: bad guard_over_derived_spin
void bad_guard_over_derived_spin(derived_spin &s) noexcept {
  lock_guard<derived_spin> g(s);
  block_on_io(); // expect: reloco-atomic-context
}

// case: bad guard_over_wrapped_spin
void bad_guard_over_wrapped_spin(wrapped_spin &s) noexcept {
  lock_guard<wrapped_spin> g(s);
  block_on_io(); // expect: reloco-atomic-context
}

// case: good guard_over_wrapped_mutex
void good_guard_over_wrapped_mutex(wrapped_mutex &s) noexcept {
  lock_guard<wrapped_mutex> g(s);
  block_on_io();
}

// case: good silenced_with_reason
void good_silenced_with_reason() noexcept {
  irq_guard g;
  block_on_io(); // NOLINT(reloco-atomic-context): wakes a waiter here and never blocks
}

// case: bad sleep_in_loop_after_scope_from_earlier_iteration
// A scope entered in one iteration and left in the next still holds on the loop's back edge.
void bad_sleep_in_loop_after_scope_from_earlier_iteration(int n) noexcept {
  for (int i = 0; i < n; ++i) {
    block_on_io(); // expect: reloco-atomic-context
    if (i % 2 == 0)
      preempt_off();
    else
      preempt_on();
  }
}

} // namespace t3
