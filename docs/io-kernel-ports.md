<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar

SPDX-License-Identifier: BSD-2-Clause
-->

# I/O reactor in a kernel: FreeBSD and Haiku ports

This page shows how to run [`reloco::io`](io-reactor.md) inside an operating system kernel. There are two complete
example platforms: one for the FreeBSD kernel, built on `wakeup(9)`, sleep queues and `callout(9)`, and one for the
Haiku kernel, built on `ConditionVariable`, spinlocks and kernel timers.

> **Best effort, not compiled here.** This repository builds and tests only hosted user-space code. The code on
> this page is written against the kernels' documented interfaces, and it follows the same rules as the tested
> `manual_platform` (`include/reloco/io/manual_platform.hpp`). It has never been compiled inside either kernel.
> Review it, adapt it, and test it under `WITNESS`/`INVARIANTS` (FreeBSD) or a `KDEBUG` build (Haiku) before you
> rely on it. The places where the interface details are least certain are marked **check**.

## What a kernel needs to supply

The core of the reactor makes no system calls. A kernel port supplies three things:

1. **A source that drivers can signal.** In a kernel there is no file descriptor to wait on. The source is a small
   object owned by the driver, which plays the part of a wait queue head: a lock, a list of hooked watches and the
   current readiness. The driver calls `source.set(readable)` where it would otherwise call `wakeup()` or
   `NotifyAll()`, typically from its interrupt thread when data arrives. Each hooked watch's `notify` is called
   under the source lock.
2. **A way for the reactor to sleep and be woken.** The reactor sleeps in `wait(deadline)`. `interrupt()` wakes
   it, and `interrupt()` is called from `notify` and `post`, so it must work in every context those are used in.
3. **A clock.** `now()` returns a `reloco::instant` built from the kernel's monotonic uptime.

These ports deliberately use the kernels' low-level primitives, and not their `select`/`poll` support for
user-space descriptors (`selinfo` and `selrecord` on FreeBSD, `select_sync` and `notify_select_event` on Haiku).
Those exist to serve user processes; a reactor inside the kernel needs only a wakeup and a timeout.

### The lost-wakeup rule

Both ports use the same handshake between `interrupt` and `wait`. It is the same one the user-space
`posix_wakeup` uses.

- `interrupt`: `if (!pending.exchange(true)) wake the sleeper;`. Only the first interrupt since the reactor last
  looked pays for a wakeup.
- `wait`: register as a sleeper, *then* check `pending`, and sleep only if it is false. Afterwards clear it with
  `pending.exchange(false)`, which is a read-modify-write: it reads the store of any interrupt that skipped its
  wakeup, so the work that interrupt queued is visible when the reactor looks again.

An interrupt that comes after the sleeper registered finds it. An interrupt that came before is seen by the check.
Either way, nothing is lost.

## Several threads

Both ports also supply `sync` (mutex, condition variable, thread identity) from the kernel's own primitives, so
`basic_reactor<freebsd_platform, multi_threaded>` and `basic_reactor<haiku_platform, multi_threaded>` work with a
pool of kernel threads all calling `run()`: FreeBSD `mtx(9)` and `condvar(9)` with `curthread`, Haiku `mutex` and
`ConditionVariable` with `thread_get_current_thread_id()`. The reactor's mutex is never held around a callback or a
sleep, and never taken by `notify` or `post`, which stay lock-free. Both ports set `delivers_in_wait = false` and
`concurrent_control = true`: their sources report through `notify` under their own lock, so cancelling a watch
never has to interrupt a sleeping thread.

## Two ways to drive the reactor

- **A thread of its own.** A kernel thread calls `r.run()`, which sleeps in `wait` between events. This is the
  simplest option and gives the lowest latency.
- **Driven from outside**, with no thread of its own. A task queue (FreeBSD `taskqueue(9)`) or a deferred procedure
  call (Haiku `DPCQueue`) runs `r.poll()`. `interrupt` schedules that task. After each pass, a one-shot kernel timer
  is armed for `r.next_expiry()`, and when it fires it schedules the task again. Here the platform's `wait` is only
  ever called without sleeping (from `poll`), and `run()` must not be used.

Both platforms below support both modes. Which one you get depends on what `interrupt` does, so the example
`backend_type` has a `mode` field.

## Common setup

Both kernels build reloco with `RELOCO_KERNEL` and a `RELOCO_KERNEL_PANIC` (see `reloco_config.hpp`). The ports use
`std::atomic`, which a freestanding C++ toolchain provides, and nothing from the hosted standard library. Every
object is either static or embedded in a driver's own structures; nothing allocates.

Every callback runs on the reactor's context: the kernel thread in the first mode, the task queue or DPC thread in
the second. Callbacks may sleep only if that context may sleep. A task queue thread may; an interrupt handler never
runs callbacks.

---

## FreeBSD

### Primitives used

| Need | FreeBSD primitive |
| --- | --- |
| Reactor sleep with a timeout | `sleepq_add`, `sleepq_set_timeout_sbt` (backed by a callout), `sleepq_timedwait`, `sleepq_wait` |
| Waking the reactor | `wakeup_one(9)` on the reactor's wait channel |
| Source lock | `mtx(9)`, `MTX_DEF` (see [Contexts](#contexts)) |
| Source watch list | `TAILQ` from `<sys/queue.h>` |
| Clock | `sbinuptime()` |
| Thread-less mode | `taskqueue(9)` and `callout(9)` |
| Reactor thread | `kthread_add(9)` |

### The platform

```cpp
// freebsd_io_platform.hpp -- best effort, never compiled by this repository.
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/callout.h>
#include <sys/condvar.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/queue.h>
#include <sys/sleepqueue.h>
#include <sys/taskqueue.h>
#include <sys/time.h>

#include <reloco/io/reactor.hpp>

#include <atomic>

namespace kio {

using reloco::io::interest;
using reloco::io::io_events;
using reloco::io::trigger;

class event_source;

// ---- time ---------------------------------------------------------------------------------------------------

// The reactor's instants count nanoseconds of uptime. instant() is the zero point.
inline reloco::instant uptime_now() noexcept {
  return reloco::instant() + reloco::duration::from_nanos(static_cast<std::uint64_t>(sbttons(sbinuptime())));
}
inline sbintime_t to_sbt(reloco::instant t) noexcept {
  return nstosbt(static_cast<std::int64_t>((t - reloco::instant()).as_nanos()));
}

// ---- the platform -------------------------------------------------------------------------------------------

struct freebsd_platform {
  using source_type = reloco::value_ptr<event_source>;

  enum class drive { own_thread, taskqueue };

  struct backend_type {
    std::atomic<bool> pending{false}; // its address is the sleep channel
    drive mode{drive::own_thread};
    // drive::taskqueue only:
    struct taskqueue *tq{nullptr};    // e.g. taskqueue_thread, or your own
    struct task task{};               // runs reactor.poll(), see below
    struct callout timer{};           // schedules `task` at next_expiry()
  };

  // A watch's entry in its source's list: the counterpart of a Linux wait_queue_entry.
  // ---- for basic_reactor<freebsd_platform, multi_threaded> ----
  struct sync {
    class mutex {
    public:
      mutex() noexcept { mtx_init(&m_, "ioreact", nullptr, MTX_DEF); }
      ~mutex() { mtx_destroy(&m_); }
      void lock() noexcept { mtx_lock(&m_); }
      void unlock() noexcept { mtx_unlock(&m_); }
      struct mtx m_;
    };
    class condition {
    public:
      condition() noexcept { cv_init(&cv_, "ioreact"); }
      ~condition() { cv_destroy(&cv_); }
      void wait(mutex &m, const reloco::optional<reloco::instant> &deadline) noexcept {
        if (deadline.has_value()) {
          (void)cv_timedwait_sbt(&cv_, &m.m_, to_sbt(*deadline), 0, C_ABSOLUTE); // EWOULDBLOCK: fine
        } else {
          cv_wait(&cv_, &m.m_);
        }
      }
      void notify_one() noexcept { cv_signal(&cv_); }
      void notify_all() noexcept { cv_broadcast(&cv_); }

    private:
      struct cv cv_;
    };
    using thread_id = const struct thread *;
    static thread_id current_thread() noexcept { return curthread; }
  };
  static constexpr bool delivers_in_wait = false;  // sources call notify(); wait() only sleeps
  static constexpr bool concurrent_control = true; // the source lock makes attach/detach safe at any time

  struct watch_data {
    TAILQ_ENTRY(watch_data) link{};
    reloco::value_ptr<reloco::io::watch_base> watch{};
    reloco::value_ptr<event_source> source{};
    interest wanted{};
  };

  static reloco::result<void> open(backend_type &b) noexcept {
    b.pending.store(false, std::memory_order_relaxed);
    if (b.mode == drive::taskqueue) {
      callout_init(&b.timer, 1); // MP-safe: the handler takes no Giant
    }
    return {};
  }
  static void close(backend_type &b) noexcept {
    if (b.mode == drive::taskqueue) {
      callout_drain(&b.timer);
      taskqueue_drain(b.tq, &b.task);
    }
  }
  static reloco::instant now(backend_type &) noexcept { return uptime_now(); }

  template <typename Watch>
  static reloco::result<void> attach(backend_type &, Watch &w, source_type src, interest what, trigger) noexcept;
  template <typename Watch>
  static reloco::result<void> modify(backend_type &, Watch &w, interest what, trigger) noexcept;
  template <typename Watch> static void detach(backend_type &, Watch &w) noexcept;
  template <typename Watch> static void repoll(backend_type &, Watch &w) noexcept;

  static reloco::result<void> wait(backend_type &b, const reloco::optional<reloco::instant> &deadline) noexcept {
    if (b.pending.exchange(false, std::memory_order_acq_rel)) {
      return {}; // woken since we last looked
    }
    if (deadline.has_value() && !(uptime_now() < *deadline)) {
      return {}; // poll(): never sleep
    }
    if (b.mode == drive::taskqueue) {
      return reloco::unexpected(reloco::error::unsupported_operation); // driven by poll(), not run()
    }
    const void *chan = &b.pending;
    sleepq_lock(chan);
    // The sleep queue chain lock is the interlock here, in place of msleep()'s mutex. wakeup_one() takes the same
    // chain lock itself (sleepq_lock + sleepq_signal + release), so interrupt() needs no lock of its own. Either
    // its sleepq_lock came first, and its earlier store to `pending` is visible to this check, or it comes after
    // sleepq_add() below and finds us on the queue. (Calling sleepq_signal() directly would need the lock held.)
    if (b.pending.load(std::memory_order_acquire)) {
      sleepq_release(chan);
    } else {
      sleepq_add(chan, nullptr, "ioreact", SLEEPQ_SLEEP, 0);
      if (deadline.has_value()) {
        sleepq_set_timeout_sbt(chan, to_sbt(*deadline), 0, C_ABSOLUTE);
        (void)sleepq_timedwait(chan, 0); // EWOULDBLOCK on timeout: the reactor looks again either way
      } else {
        sleepq_wait(chan, 0);
      }
    }
    (void)b.pending.exchange(false, std::memory_order_acq_rel);
    return {};
  }

  static void interrupt(backend_type &b) noexcept {
    if (b.pending.exchange(true, std::memory_order_acq_rel)) {
      return; // already woken, not yet looked
    }
    if (b.mode == drive::own_thread) {
      wakeup_one(&b.pending);
    } else {
      (void)taskqueue_enqueue(b.tq, &b.task); // coalesces while the task is queued
    }
  }
};

// ---- the source drivers signal ------------------------------------------------------------------------------

/** A wait object for the reactor: level-triggered readiness plus the watches hooked onto it. */
class event_source {
public:
  explicit event_source(const char *name) noexcept {
    mtx_init(&lock_, name, nullptr, MTX_DEF);
    TAILQ_INIT(&watches_);
  }
  ~event_source() {
    KASSERT(TAILQ_EMPTY(&watches_), ("event_source destroyed with watches attached"));
    mtx_destroy(&lock_);
  }
  event_source(const event_source &) = delete;
  event_source &operator=(const event_source &) = delete;

  /** Readiness arrived: add it to the state and wake every watch that asked for it. */
  void set(io_events ev) noexcept {
    mtx_lock(&lock_);
    state_ |= ev;
    wake_locked(ev);
    mtx_unlock(&lock_);
  }
  /** Readiness went away (the driver's buffer was emptied). */
  void clear(io_events ev) noexcept {
    mtx_lock(&lock_);
    state_ = io_events(static_cast<io_events::bits_type>(state_.bits() & ~ev.bits()));
    mtx_unlock(&lock_);
  }
  /** A one-off event that leaves no state behind. */
  void pulse(io_events ev) noexcept {
    mtx_lock(&lock_);
    wake_locked(ev);
    mtx_unlock(&lock_);
  }

private:
  friend struct freebsd_platform;

  void wake_locked(io_events ev) noexcept {
    mtx_assert(&lock_, MA_OWNED);
    freebsd_platform::watch_data *d;
    TAILQ_FOREACH(d, &watches_, link) {
      if (!io_events::filter(ev, d->wanted).empty()) {
        d->watch->notify(ev); // atomic OR + lock-free push + interrupt()
      }
    }
  }

  struct mtx lock_;
  TAILQ_HEAD(, freebsd_platform::watch_data) watches_;
  io_events state_{};
};

template <typename Watch>
reloco::result<void> freebsd_platform::attach(backend_type &, Watch &w, source_type src, interest what,
                                              trigger) noexcept {
  if (!src) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  watch_data &d = w.platform_data();
  d.watch = std::addressof(static_cast<reloco::io::watch_base &>(w));
  d.source = src;
  mtx_lock(&src->lock_);
  d.wanted = what;
  TAILQ_INSERT_TAIL(&src->watches_, &d, link);
  const io_events ready = io_events::filter(src->state_, what);
  if (!ready.empty()) {
    w.notify(ready); // already ready: level semantics
  }
  mtx_unlock(&src->lock_);
  return {};
}

template <typename Watch>
reloco::result<void> freebsd_platform::modify(backend_type &, Watch &w, interest what, trigger) noexcept {
  watch_data &d = w.platform_data();
  mtx_lock(&d.source->lock_);
  d.wanted = what;
  const io_events ready = io_events::filter(d.source->state_, what);
  if (!ready.empty()) {
    w.notify(ready);
  }
  mtx_unlock(&d.source->lock_);
  return {};
}

template <typename Watch> void freebsd_platform::detach(backend_type &, Watch &w) noexcept {
  watch_data &d = w.platform_data();
  if (!d.source) {
    return;
  }
  // After the unlock no set() can be inside wake_locked() with this entry: detach is synchronous.
  mtx_lock(&d.source->lock_);
  TAILQ_REMOVE(&d.source->watches_, &d, link);
  mtx_unlock(&d.source->lock_);
  d.source = nullptr;
  d.watch = nullptr;
}

template <typename Watch> void freebsd_platform::repoll(backend_type &, Watch &w) noexcept {
  // Sources wake on changes only, so re-report a level that is still there. notify() rather than deliver(): in
  // taskqueue mode the next poll() must be scheduled.
  watch_data &d = w.platform_data();
  mtx_lock(&d.source->lock_);
  const io_events ready = io_events::filter(d.source->state_, d.wanted);
  mtx_unlock(&d.source->lock_);
  if (!ready.empty()) {
    w.notify(ready);
  }
}

using reactor = reloco::io::basic_reactor<freebsd_platform>;

} // namespace kio
```

### Mode 1: a reactor thread

```cpp
#include <reloco/error_errno.hpp> // reloco::to_errno

static kio::reactor g_reactor;
static reloco::optional<kio::reactor::work_guard> g_guard; // declared after the reactor: destroyed before it
static std::atomic<bool> g_reactor_done{false};

static void reactor_main(void *) {
  (void)g_reactor.run(); // until stop(); a work guard keeps it alive while idle
  g_reactor_done.store(true, std::memory_order_release);
  wakeup(&g_reactor_done);
  kthread_exit();
}

static int start(void) {
  if (auto r = g_reactor.open(); !r) {
    return reloco::to_errno(r.error());
  }
  g_guard.emplace(g_reactor); // run() stays up while idle
  return kthread_add(reactor_main, nullptr, nullptr, nullptr, 0, 0, "ioreactor");
}

static void stop(void) {
  g_reactor.stop(); // any context
  while (!g_reactor_done.load(std::memory_order_acquire)) {
    tsleep(&g_reactor_done, 0, "iostop", hz / 10);
  }
  g_guard.reset();
  // Cancel or destroy every watch, timer and completion here, on this thread, now that the reactor is stopped.
  g_reactor.close();
}
```

### Mode 2: taskqueue and callout, no thread of its own

```cpp
static kio::reactor g_reactor;

static void reactor_task(void *ctx, int /*pending*/) {
  auto &r = *static_cast<kio::reactor *>(ctx);
  (void)r.poll(); // one pass; anything that became ready meanwhile called interrupt() and re-queued us
  auto &b = r.backend();
  if (auto next = r.next_expiry()) {
    callout_reset_sbt(&b.timer, kio::to_sbt(*next), 0, [](void *c) {
      auto &rr = *static_cast<kio::reactor *>(c);
      (void)taskqueue_enqueue(rr.backend().tq, &rr.backend().task);
    }, ctx, C_ABSOLUTE);
  } else {
    callout_stop(&b.timer);
  }
}

static int start(void) {
  auto &b = g_reactor.backend();
  b.mode = kio::freebsd_platform::drive::taskqueue;
  b.tq = taskqueue_thread;
  TASK_INIT(&b.task, 0, reactor_task, &g_reactor);
  if (auto r = g_reactor.open(); !r) {
    return reloco::to_errno(r.error());
  }
  return 0;
}
// stop: cancel every object, then g_reactor.close() drains the callout and the task.
```

The task runs on a task queue thread, so callbacks may sleep there. Choose `taskqueue_fast` only if every callback
is short and never sleeps. A lambda without captures converts to the `callout_func_t` the callout wants.

### A driver using it

```cpp
struct mydev_softc {
  kio::event_source rx{"mydev rx"};
  // ...
};

static void mydev_intr(void *arg) {   // ithread handler (bus_setup_intr with a handler, not a filter)
  auto *sc = static_cast<mydev_softc *>(arg);
  // ... move data into the driver's ring ...
  sc->rx.set(reloco::io::io_events::readable());
}

// Reactor side:
kio::reactor::watch w;
w.on_ready([sc](reloco::io::io_events) noexcept {
  // drain the ring; when it is empty:
  sc->rx.clear(reloco::io::io_events::readable());
});
(void)w.arm(g_reactor, &sc->rx, reloco::io::interest::readable());
```

### Contexts

- **`event_source::set`, `completion::post`, `reactor::stop`** may be called wherever `wakeup(9)` and an `MTX_DEF`
  mutex may be: any thread, including interrupt threads (ithreads), and while holding default mutexes. In mode 2
  `interrupt` calls `taskqueue_enqueue`, which has the same requirements for `taskqueue_thread`.
- **Not from a filter (primary) interrupt handler, and not under a spin mutex.** From a filter, schedule a
  `taskqueue_fast` task or a software interrupt that calls `set`. Alternatively, make the source lock `MTX_SPIN`.
  **check**: `wakeup_one` takes the sleep queue's spin lock and the thread lock, so it may be safe under a spin
  mutex, but this port has not been verified under `WITNESS` that way. A `completion::post` from a filter has the
  same constraint, because it calls `interrupt`.
- **Reactor thread:** `sleepq_*` must be called from a thread that may sleep, not from an ithread and not inside a
  critical section.

### Where to check

- `sleepq_set_timeout_sbt(chan, sbt, pr, flags)` and `C_ABSOLUTE` against `sbinuptime()` are as in FreeBSD 11 and
  later. Older releases have `sleepq_set_timeout(chan, ticks)`.
- `nstosbt` and `sbttons` exist from FreeBSD 11.1. On older releases, convert with the 32.32 fixed-point arithmetic
  shown in `instant.hpp`.
- `kthread_add`'s argument list differs between releases; match it to `<sys/kthread.h>`.
- If you prefer `msleep_sbt` to raw sleep queues, `interrupt` must then take the same mutex as `wait`, which rules
  it out of every context where that mutex cannot be taken. The raw sleep queue avoids that.

---

## Haiku

### Primitives used

| Need | Haiku kernel primitive |
| --- | --- |
| Reactor sleep with a timeout | `ConditionVariable`, `ConditionVariableEntry::Wait(B_ABSOLUTE_TIMEOUT, t)` |
| Waking the reactor | `ConditionVariable::NotifyOne()` |
| Source lock | `spinlock` with interrupts disabled (`InterruptsSpinLocker`) |
| Source watch list | `DoublyLinkedList` from `<util/DoublyLinkedList.h>` |
| Clock | `system_time()` (microseconds of uptime) |
| Thread-less mode | `DPCQueue` and kernel `timer` (`add_timer`, `cancel_timer`) |
| Reactor thread | `spawn_kernel_thread`, `resume_thread`, `wait_for_thread` |

`ConditionVariable`, `DPCQueue` and the `util/` headers are kernel-private, so this is for in-tree kernel code and
add-ons built with the private headers.

### The platform

```cpp
// haiku_io_platform.hpp -- best effort, never compiled by this repository.
#include <KernelExport.h>
#include <OS.h>

#include <DPC.h>
#include <condition_variable.h>
#include <lock.h>
#include <timer.h>
#include <util/AutoLock.h>
#include <util/DoublyLinkedList.h>

#include <reloco/io/reactor.hpp>

#include <atomic>

namespace kio {

using reloco::io::interest;
using reloco::io::io_events;
using reloco::io::trigger;

class event_source;

// ---- time ---------------------------------------------------------------------------------------------------

inline reloco::instant uptime_now() noexcept {
  return reloco::instant() + reloco::duration::from_micros(static_cast<std::uint64_t>(system_time()));
}
inline bigtime_t to_bigtime(reloco::instant t) noexcept {
  const std::uint64_t ns = (t - reloco::instant()).as_nanos();
  return static_cast<bigtime_t>((ns + 999U) / 1000U); // round up: never wake before the deadline
}

// ---- the platform -------------------------------------------------------------------------------------------

struct haiku_platform {
  using source_type = reloco::value_ptr<event_source>;

  enum class drive { own_thread, dpc };

  // Runs reactor.poll() on a DPC thread (mode 2). Set `run` when you set the mode.
  struct poll_callback final : DPCCallback {
    void (*run)(void *ctx) = nullptr;
    void *ctx = nullptr;
    void DoDPC(DPCQueue *) override { run(ctx); }
  };

  struct backend_type {
    ConditionVariable cv;
    std::atomic<bool> pending{false};
    drive mode{drive::own_thread};
    // drive::dpc only:
    poll_callback poll{};
    struct timer timer{};
    std::atomic<bool> timer_armed{false};
  };

  // ---- for basic_reactor<haiku_platform, multi_threaded> ----
  struct sync {
    class mutex {
    public:
      mutex() noexcept { mutex_init(&m_, "io reactor"); }
      ~mutex() { mutex_destroy(&m_); }
      void lock() noexcept { mutex_lock(&m_); }
      void unlock() noexcept { mutex_unlock(&m_); }
      ::mutex m_;
    };
    class condition {
    public:
      condition() noexcept { cv_.Init(this, "io reactor idle"); }
      void wait(mutex &m, const reloco::optional<reloco::instant> &deadline) noexcept {
        // Wait(mutex*) releases the mutex once the entry is registered, so no notify is lost (**check** the
        // overload on your revision; older ones need Add() + mutex_unlock() + entry.Wait() + mutex_lock()).
        if (deadline.has_value()) {
          (void)cv_.Wait(&m.m_, B_ABSOLUTE_TIMEOUT, to_bigtime(*deadline));
        } else {
          (void)cv_.Wait(&m.m_);
        }
      }
      void notify_one() noexcept { cv_.NotifyOne(); }
      void notify_all() noexcept { cv_.NotifyAll(); }

    private:
      ConditionVariable cv_;
    };
    using thread_id = ::thread_id; // Haiku's own type, from <OS.h>
    static thread_id current_thread() noexcept { return thread_get_current_thread_id(); }
  };
  static constexpr bool delivers_in_wait = false;
  static constexpr bool concurrent_control = true;

  struct watch_data : DoublyLinkedListLinkImpl<watch_data> {
    reloco::value_ptr<reloco::io::watch_base> watch{};
    reloco::value_ptr<event_source> source{};
    interest wanted{};
  };

  static reloco::result<void> open(backend_type &b) noexcept {
    b.cv.Init(&b, "io reactor");
    b.pending.store(false, std::memory_order_relaxed);
    return {};
  }
  static void close(backend_type &b) noexcept {
    if (b.mode == drive::dpc && b.timer_armed.exchange(false)) {
      cancel_timer(&b.timer);
    }
    // DPCs already queued must have run before `b` goes away: **check** that your DPCQueue user waits for them
    // (for example by queueing a final DPC and waiting on a ConditionVariable it notifies).
  }
  static reloco::instant now(backend_type &) noexcept { return uptime_now(); }

  template <typename Watch>
  static reloco::result<void> attach(backend_type &, Watch &w, source_type src, interest what, trigger) noexcept;
  template <typename Watch>
  static reloco::result<void> modify(backend_type &, Watch &w, interest what, trigger) noexcept;
  template <typename Watch> static void detach(backend_type &, Watch &w) noexcept;
  template <typename Watch> static void repoll(backend_type &, Watch &w) noexcept;

  static reloco::result<void> wait(backend_type &b, const reloco::optional<reloco::instant> &deadline) noexcept {
    if (b.pending.exchange(false, std::memory_order_acq_rel)) {
      return {};
    }
    if (deadline.has_value() && !(uptime_now() < *deadline)) {
      return {}; // poll(): never sleep
    }
    if (b.mode == drive::dpc) {
      return reloco::unexpected(reloco::error::unsupported_operation); // driven by poll(), not run()
    }
    // Register first, then check: a NotifyOne() after Add() completes the entry, so Wait() returns at once.
    ConditionVariableEntry entry;
    b.cv.Add(&entry);
    if (!b.pending.load(std::memory_order_acquire)) {
      if (deadline.has_value()) {
        (void)entry.Wait(B_ABSOLUTE_TIMEOUT, to_bigtime(*deadline)); // B_TIMED_OUT: look again anyway
      } else {
        (void)entry.Wait();
      }
    } // otherwise the entry's destructor takes it off the variable
    (void)b.pending.exchange(false, std::memory_order_acq_rel);
    return {};
  }

  static void interrupt(backend_type &b) noexcept {
    if (b.pending.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    if (b.mode == drive::own_thread) {
      b.cv.NotifyOne();
    } else {
      DPCQueue::DefaultQueue(B_NORMAL_PRIORITY)->Add(&b.poll); // already queued: not added twice (**check**)
    }
  }
};

// ---- the source drivers signal ------------------------------------------------------------------------------

class event_source {
public:
  event_source() noexcept { B_INITIALIZE_SPINLOCK(&lock_); }
  ~event_source() { ASSERT(watches_.IsEmpty()); }
  event_source(const event_source &) = delete;
  event_source &operator=(const event_source &) = delete;

  /** Safe in an interrupt handler: a spinlock with interrupts disabled, and NotifyOne() inside. */
  void set(io_events ev) noexcept {
    InterruptsSpinLocker locker(lock_);
    state_ |= ev;
    wake_locked(ev);
  }
  void clear(io_events ev) noexcept {
    InterruptsSpinLocker locker(lock_);
    state_ = io_events(static_cast<io_events::bits_type>(state_.bits() & ~ev.bits()));
  }
  void pulse(io_events ev) noexcept {
    InterruptsSpinLocker locker(lock_);
    wake_locked(ev);
  }

private:
  friend struct haiku_platform;

  void wake_locked(io_events ev) noexcept {
    for (auto it = watches_.GetIterator(); haiku_platform::watch_data *d = it.Next();) {
      if (!io_events::filter(ev, d->wanted).empty()) {
        d->watch->notify(ev);
      }
    }
  }

  spinlock lock_;
  DoublyLinkedList<haiku_platform::watch_data> watches_;
  io_events state_{};
};

template <typename Watch>
reloco::result<void> haiku_platform::attach(backend_type &, Watch &w, source_type src, interest what,
                                            trigger) noexcept {
  if (!src) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  watch_data &d = w.platform_data();
  d.watch = std::addressof(static_cast<reloco::io::watch_base &>(w));
  d.source = src;
  InterruptsSpinLocker locker(src->lock_);
  d.wanted = what;
  src->watches_.Add(&d);
  const io_events ready = io_events::filter(src->state_, what);
  if (!ready.empty()) {
    w.notify(ready);
  }
  return {};
}

template <typename Watch>
reloco::result<void> haiku_platform::modify(backend_type &, Watch &w, interest what, trigger) noexcept {
  watch_data &d = w.platform_data();
  InterruptsSpinLocker locker(d.source->lock_);
  d.wanted = what;
  const io_events ready = io_events::filter(d.source->state_, what);
  if (!ready.empty()) {
    w.notify(ready);
  }
  return {};
}

template <typename Watch> void haiku_platform::detach(backend_type &, Watch &w) noexcept {
  watch_data &d = w.platform_data();
  if (!d.source) {
    return;
  }
  {
    InterruptsSpinLocker locker(d.source->lock_); // synchronous: no set() is inside wake_locked() afterwards
    d.source->watches_.Remove(&d);
  }
  d.source = nullptr;
  d.watch = nullptr;
}

template <typename Watch> void haiku_platform::repoll(backend_type &, Watch &w) noexcept {
  watch_data &d = w.platform_data();
  io_events ready;
  {
    InterruptsSpinLocker locker(d.source->lock_);
    ready = io_events::filter(d.source->state_, d.wanted);
  }
  if (!ready.empty()) {
    w.notify(ready); // notify, not deliver: in DPC mode the next poll() must be scheduled
  }
}

using reactor = reloco::io::basic_reactor<haiku_platform>;

} // namespace kio
```

### Mode 1: a reactor thread

```cpp
static kio::reactor g_reactor;
static reloco::optional<kio::reactor::work_guard> g_guard;
static thread_id g_thread = -1;

static status_t reactor_main(void *) {
  (void)g_reactor.run();
  return B_OK;
}

static status_t start() {
  if (auto r = g_reactor.open(); !r) {
    return B_ERROR; // map r.error() as you prefer
  }
  g_guard.emplace(g_reactor);
  g_thread = spawn_kernel_thread(reactor_main, "io reactor", B_NORMAL_PRIORITY, nullptr);
  if (g_thread < 0) {
    return g_thread;
  }
  return resume_thread(g_thread);
}

static void stop() {
  g_reactor.stop(); // any context, including interrupt handlers
  status_t ret;
  wait_for_thread(g_thread, &ret);
  g_guard.reset();
  // Cancel or destroy every object here, then:
  g_reactor.close();
}
```

### Mode 2: DPC and kernel timer, no thread of its own

```cpp
static kio::reactor g_reactor;

static int32 reactor_timer_hook(timer *t) {
  // Interrupt context: only schedule the DPC.
  auto &b = *static_cast<kio::haiku_platform::backend_type *>(t->user_data);
  b.timer_armed.store(false);
  DPCQueue::DefaultQueue(B_NORMAL_PRIORITY)->Add(&b.poll);
  return B_HANDLED_INTERRUPT;
}

static void reactor_poll(void *ctx) {
  auto &r = *static_cast<kio::reactor *>(ctx);
  auto &b = r.backend();
  (void)r.poll();
  if (b.timer_armed.exchange(false)) {
    cancel_timer(&b.timer);
  }
  if (auto next = r.next_expiry()) {
    b.timer.user_data = &b;
    b.timer_armed.store(true);
    add_timer(&b.timer, &reactor_timer_hook, kio::to_bigtime(*next), B_ONE_SHOT_ABSOLUTE_TIMER);
  }
}

static status_t start() {
  auto &b = g_reactor.backend();
  b.mode = kio::haiku_platform::drive::dpc;
  b.poll.run = &reactor_poll;
  b.poll.ctx = &g_reactor;
  if (auto r = g_reactor.open(); !r) {
    return B_ERROR;
  }
  return B_OK;
}
```

DPCs run on a kernel thread, so callbacks may block there. They share that thread with every other DPC user at the
same priority, though, so keep callbacks short or give the reactor its own `DPCQueue`.

### A driver using it

```cpp
struct mydev {
  kio::event_source rx;
  // ...
};

static int32 mydev_interrupt(void *data) {     // install_io_interrupt_handler
  auto *dev = static_cast<mydev *>(data);
  // ... acknowledge the device, move data into the ring ...
  dev->rx.set(reloco::io::io_events::readable());
  return B_INVOKE_SCHEDULER; // a reactor thread may have become ready
}
```

### Contexts

- **`event_source::set`, `completion::post`, `reactor::stop`** may be called from interrupt handlers and with
  interrupts disabled. The source takes a spinlock with interrupts disabled, `notify` and `post` are lock-free, and
  `interrupt` calls `ConditionVariable::NotifyOne()` or `DPCQueue::Add()`. **check**: both are meant to be usable
  with interrupts disabled. Confirm this against the `condition_variable.cpp` and `DPC.cpp` of your Haiku revision.
- **Reactor thread:** `ConditionVariableEntry::Wait` must run in a thread that may block.
- **Return `B_INVOKE_SCHEDULER`** from an interrupt handler that called `set`, so a reactor thread made ready gets
  scheduled promptly.

### Where to check

- `ConditionVariable::Add(ConditionVariableEntry*)` and `ConditionVariableEntry::Wait(uint32 flags, bigtime_t
  timeout)` are the shapes in current Haiku. Older revisions used `entry.Add(object)` and looked the variable up by
  its object, which works the same way here (`b.cv.Publish(&b, ...)` instead of `Init`).
- `DPCQueue::Add` and whether it skips a callback that is already queued: if it does not, guard it with an atomic
  "queued" flag that the callback clears first thing.
- The `timer` structure's `user_data` field and the hook's `int32 (*)(timer *)` signature come from
  `<timer.h>`/`KernelExport.h`.

---

## Testing a port

`manual_platform` (`include/reloco/io/manual_platform.hpp`) is built from the same parts as these ports: a source
object with a list of hooked watches, `notify` under the source lock, a synchronous `detach`, and a level `repoll`.
It differs only in using simulated time and no lock. `tests/test_io_reactor.cpp` exercises it. Running those same
tests against a port, from a kernel test harness (FreeBSD `kern_testfrwk` or a test module; Haiku's kernel debugger
add-ons), is the quickest way to find mistakes in the glue.
