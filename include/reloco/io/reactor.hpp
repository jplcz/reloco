// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file reactor.hpp
 * @brief `reloco::io::basic_reactor`: an event loop over readiness watches, timers and posted completions that
 * runs the same way in a process and in a kernel, on top of a *platform* that supplies the environment.
 *
 * ## The platform
 *
 * Everything that differs between environments sits behind a platform traits class: how a watch is hooked to its
 * source, how the loop sleeps, how it is woken, what time it is, and (for `multi_threaded`) which locks to use.
 * The core names no file descriptor, system call, thread library or global, so the same reactor runs on `epoll`
 * in a process and on a kernel's own wait queues and locks.
 *
 * @code
 * struct my_platform {
 *   using source_type = ...;   // what a watch watches: an fd; a kernel wait object
 *   struct backend_type {...}; // per-reactor state: an epoll fd; a kernel wait object to park on
 *   struct watch_data {...};   // per-watch state embedded in each watch (a wait-queue entry, a knote...)
 *
 *   static result<void> open(backend_type &) noexcept;
 *   static void close(backend_type &) noexcept;
 *   static reloco::instant now(backend_type &) noexcept;
 *
 *   // Hook `w` to `source` / change what it asks for / unhook it. A source that is already ready gets reported
 *   // (level semantics): at once with w.notify() or w.deliver(), or by the next wait(), as poll() and epoll do.
 *   // detach is synchronous: once it returns, the source calls w.notify() no more (a wake callback in flight on
 *   // another CPU has finished).
 *   template <typename Watch> static result<void> attach(backend_type &, Watch &, source_type, interest, trigger)
 * noexcept; template <typename Watch> static result<void> modify(backend_type &, Watch &, interest, trigger) noexcept;
 *   template <typename Watch> static void detach(backend_type &, Watch &) noexcept;
 *   // After a level-triggered watch's callback returned (and the watch is still armed): report the source again
 *   // if it is still ready. Kernel wait queues wake on changes only; epoll, kqueue and poll do nothing here.
 *   template <typename Watch> static void repoll(backend_type &, Watch &) noexcept;
 *
 *   // Sleep until interrupt(), readiness, or `deadline` (none: no limit; a time not after now(): do not sleep).
 *   // A platform that collects readiness here (epoll_wait, kevent) reports it with w.deliver().
 *   static result<void> wait(backend_type &, const optional<reloco::instant> &deadline) noexcept;
 *   // Make a sleeping wait() return, or the next one return at once. Safe wherever post() and notify() are.
 *   static void interrupt(backend_type &) noexcept;
 *
 *   // Only for basic_reactor<my_platform, multi_threaded>:
 *   struct sync {
 *     class mutex;     // lock(), unlock(): the reactor's lock, never taken from interrupt context
 *     class condition; // wait(mutex &, const optional<instant> &deadline), notify_one(), notify_all()
 *     using thread_id = ...; // equality-comparable
 *     static thread_id current_thread() noexcept;
 *   };
 *   static constexpr bool delivers_in_wait = ...;   // wait() calls deliver(); default true
 *   static constexpr bool concurrent_control = ...; // attach/modify/detach may run during another thread's
 *                                                   // wait(); default false
 * };
 * @endcode
 *
 * In a kernel, readiness arrives through the kernel's own low-level primitives: the wake function of a Linux
 * `wait_queue_entry`, a FreeBSD sleep queue or knote, a Haiku condition-variable entry. That callback calls
 * `watch_base::notify(events)`: one atomic OR and a lock-free push, safe with a spinlock held and in interrupt
 * context. `watch_base` is not a template, so a C callback with only a pointer to the watch can reach it.
 *
 * ## Objects
 *
 * `watch`, `timer`, `completion` and `strand` (nested in the reactor type: `my_reactor::timer`) are intrusive: the
 * caller owns them, the reactor links them and never allocates. They cannot be copied or moved. Callbacks are
 * `reloco::inplace_function` with room for `RELOCO_IO_HANDLER_CAPACITY` bytes of captures. Set an object's
 * callback before arming, starting or posting it, never while it may run.
 *
 * ## Threads and contexts
 *
 * `single_threaded`: one context runs the reactor (`run*`, `poll*`) and does everything else too.
 *
 * `multi_threaded`: any number of threads run the reactor, and objects may be armed, started, cancelled, posted
 * and destroyed from any thread. One object's callbacks never run concurrently with each other; objects on the
 * same `strand` never run concurrently with each other either. Locks come from `Platform::sync`.
 *
 * With either policy three things are safe from anywhere, including interrupt handlers: `watch_base::notify`,
 * `completion::post` and `stop`.
 *
 * ## Lifetime
 *
 * A callback may re-arm, cancel or destroy its own object: the reactor touches nothing of it afterwards. The
 * callback's own captures live in the object, so a callback that destroys its object must copy what it still
 * needs into locals first.
 * `cancel()` removes an object from the reactor, including readiness noticed but not yet dispatched, and returns
 * whether a callback was still to come; it does not wait for a callback already running on another thread.
 * Destroying an object cancels it and, if its callback is running on another thread, waits for it to return.
 * Destroying the reactor while anything is still armed is a bug (asserted).
 */

#include "../detail/assert.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../fault_points.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../intrusive_rbtree.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "events.hpp"
#include "tracer.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#ifndef RELOCO_IO_HANDLER_CAPACITY
/** @brief Bytes of captures a reactor callback can hold. */
#define RELOCO_IO_HANDLER_CAPACITY (4 * sizeof(void *))
#endif

namespace reloco::io {

/** @brief Threading policy: one context runs the reactor and manages its objects. */
struct single_threaded {};
/** @brief Threading policy: any number of threads run the reactor; objects are usable from any thread. Needs
 * `Platform::sync`. */
struct multi_threaded {};

template <typename Platform, typename Threading = single_threaded> class basic_reactor;

namespace detail {
/**
 * @brief What the handlers of a pinned object hold to reach it: its address, Send where the object is. A raw pointer
 * is never Send (Rust: the `struct SendPtr(*mut T)` wrapper with its `unsafe impl Send`).
 */
template <typename T> class pinned_self {
public:
  RELOCO_UNSAFE("the object does not move, and outlives every copy: its own members hold them")
  explicit pinned_self(T *self) noexcept : self_(self) {}
  RELOCO_UNSAFE("self_ is the live object whose handler is running (see the constructor)")
  T *operator->() const noexcept { return self_; }

private:
  T *self_;
};
} // namespace detail

namespace detail {
// The threading of a reactor. For basic_reactor taken from its name, as asking for its member would need the whole
// class, which may just be the one being defined.
template <typename Reactor> struct threading_of {
  using type = typename Reactor::threading_type;
};
template <typename Platform, typename Threading> struct threading_of<basic_reactor<Platform, Threading>> {
  using type = Threading;
};
} // namespace detail

/** @brief Whether @p Reactor's callbacks may run on any of the threads that drive it, so they must be Send (checked
 * by reloco-send-sync through RELOCO_REQUIRE_SEND_IF), as Rust requires `F: Send` of what a multi-threaded runtime
 * runs. */
template <typename Reactor>
inline constexpr bool handlers_cross_threads =
    std::is_same_v<typename detail::threading_of<Reactor>::type, multi_threaded>;
template <typename Reactor> class io_watch;
template <typename Reactor> class io_timer;
template <typename Reactor> class io_poller;
template <typename Reactor> class io_event;
template <typename Reactor> class io_event_waiter;
template <typename Reactor> class io_completion;
template <typename Reactor> class io_poster;
template <typename Reactor> class io_stopper;
template <typename Reactor> class io_work_guard;
template <typename Reactor> class io_strand;
template <typename Reactor> class io_cancel_signal;
template <typename Reactor> class io_cancel_slot;
template <typename Reactor> class io_timeout_signal;

namespace detail {

/** @brief The `sync` of a single-threaded reactor: nothing to lock, one thread. */
struct null_sync {
  struct mutex {
    void lock() noexcept {}
    void unlock() noexcept {}
  };
  struct condition {
    void wait(mutex &, const optional<reloco::instant> &) noexcept {
      RELOCO_ASSERT(false, "io: a single-threaded reactor waited for another thread");
    }
    void notify_one() noexcept {}
    void notify_all() noexcept {}
  };
  struct thread_id {
    [[nodiscard]] friend constexpr bool operator==(thread_id, thread_id) noexcept { return true; }
    [[nodiscard]] friend constexpr bool operator!=(thread_id, thread_id) noexcept { return false; }
  };
  static thread_id current_thread() noexcept { return {}; }
};

template <typename Platform, typename Threading> struct sync_for {
  using type = null_sync;
};
template <typename Platform> struct sync_for<Platform, multi_threaded> {
  using type = typename Platform::sync;
};

/** @brief The descriptor of a platform's `watch_data`, for a tracer; -1 if it has none. */
template <typename Data> [[nodiscard]] auto descriptor_of(const Data &d, int) noexcept -> decltype(int{d.fd}) {
  return d.fd;
}
template <typename Data> [[nodiscard]] int descriptor_of(const Data &, long) noexcept { return -1; }

template <typename P, typename = void> struct delivers_in_wait : std::true_type {};
template <typename P>
struct delivers_in_wait<P, std::void_t<decltype(P::delivers_in_wait)>> : std::bool_constant<P::delivers_in_wait> {};
template <typename P, typename = void> struct concurrent_control : std::false_type {};
template <typename P>
struct concurrent_control<P, std::void_t<decltype(P::concurrent_control)>> : std::bool_constant<P::concurrent_control> {
};

/** @brief Holds a lock, with unlock/lock in between (around a callback, around a wait). */
template <typename Mutex> class RELOCO_POINTER lock_holder {
public:
  explicit lock_holder(Mutex &m RELOCO_LIFETIMEBOUND) noexcept : mutex_(std::addressof(m)) {
    RELOCO_UNSAFE(
        "mutex_ comes from the reference the holder borrows (RELOCO_LIFETIMEBOUND), so the mutex outlives the holder") {
      mutex_->lock();
    }
  }
  ~lock_holder() {
    if (held_) {
      RELOCO_UNSAFE("mutex_ comes from the reference the holder borrows (RELOCO_LIFETIMEBOUND), so the mutex outlives "
                    "the holder; held_ says it is locked") {
        mutex_->unlock();
      }
    }
  }
  lock_holder(const lock_holder &) = delete;
  lock_holder &operator=(const lock_holder &) = delete;
  void unlock() noexcept {
    held_ = false;
    RELOCO_UNSAFE("mutex_ comes from the reference the holder borrows (RELOCO_LIFETIMEBOUND), so the mutex outlives "
                  "the holder; the holder holds the lock here") {
      mutex_->unlock();
    }
  }
  void lock() noexcept {
    RELOCO_UNSAFE("mutex_ comes from the reference the holder borrows (RELOCO_LIFETIMEBOUND), so the mutex outlives "
                  "the holder; the holder released it in unlock()") {
      mutex_->lock();
    }
    held_ = true;
  }
  /** @brief The held mutex, lent through the holder (for a condition's wait, which releases and retakes it; Rust:
   * `Condvar::wait` takes the guard). */
  [[nodiscard]] Mutex &held() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("mutex_ comes from the reference the holder borrows (RELOCO_LIFETIMEBOUND), so the mutex outlives "
                  "the holder; lending it through the holder keeps the holder's borrow") {
      return *mutex_;
    }
  }

private:
  value_ptr<Mutex> mutex_;
  bool held_{true};
};

class reactor_core;
class ready_node;

/** @brief A running callback's record, on the dispatching thread's stack. */
struct frame_base {
  bool destroyed{false}; // the object was destroyed by its own callback: touch nothing of it afterwards
};

/** @brief What a strand needs: whether one of its objects is running, and the ones waiting their turn. */
class strand_base {
protected:
  strand_base() noexcept = default;
  ~strand_base() = default;

private:
  template <typename, typename> friend class reloco::io::basic_reactor;
  RELOCO_UNSAFE("the strand's queue: changed only under the reactor's lock (a no-op lock on a single-threaded reactor, "
                "which runs on one thread)")
  mutable ready_node *head_{nullptr};
  RELOCO_UNSAFE("the strand's queue: changed only under the reactor's lock (a no-op lock on a single-threaded reactor, "
                "which runs on one thread)")
  mutable ready_node *tail_{nullptr};
  RELOCO_UNSAFE("the strand's queue: changed only under the reactor's lock (a no-op lock on a single-threaded reactor, "
                "which runs on one thread)")
  mutable frame_base *running_{nullptr}; // the callback that runs now
  RELOCO_UNSAFE("changed only under the reactor's lock (a no-op lock on a single-threaded reactor, which runs on one "
                "thread)")
  mutable bool closed_{false};
};

/** @brief The strand a node runs on: a borrow, unlike the node's links (RELOCO_PIN_LINK), which end by themselves.
 * The strand must outlive the nodes on it. */
struct strand_borrow {
  optional<const strand_base &> to{};
};

/**
 * @brief Something the reactor dispatches: a watch, a timer or a completion. A pinned link (tokio's intrusive nodes
 * under `Pin` and `Drop`): it does not move, and every derived handle's destructor takes it out of the reactor's
 * queues, heap and lists before this one runs, so the reactor's pointers to it never dangle.
 */
class RELOCO_PIN_LINK ready_node {
public:
  static constexpr std::uint32_t events_mask = 0xFFU;
  /** @brief In the state word: the low 8 bits hold pending `io_events`; this bit says the node is queued (or held
   * back because its callback is running). */
  static constexpr std::uint32_t queued_bit = 1U << 8U;

  ready_node(const ready_node &) = delete;
  ready_node &operator=(const ready_node &) = delete;

protected:
  /** @brief Per-type behaviour. `prepare` and `finish` run under the reactor's lock, `invoke` without it. */
  struct node_ops {
    bool (*prepare)(ready_node &, std::uint32_t pending) noexcept; // false: nothing to run (a disarmed watch)
    void (*invoke)(ready_node &) noexcept;                         // the callback; may destroy the node
    void (*finish)(ready_node &) noexcept;                         // after the callback, if not destroyed
    traced_kind kind{traced_kind::other};                          // for a tracer
  };

  constexpr explicit ready_node(const node_ops &ops RELOCO_LIFETIMEBOUND) noexcept : ops_(&ops) {}
  ~ready_node() { RELOCO_ASSERT(place_ == place::none, "io: a node destroyed while the reactor still links it"); }

  /** @brief Its callback is running (on some thread). Under the reactor's lock. */
  [[nodiscard]] bool running() const noexcept { return running_; }
  [[nodiscard]] bool queued_or_held() const noexcept { return place_ != place::none || deferred_; }

  // Interior mutability, as Rust's `UnsafeCell::get`: the objects are shared (a callback reaches the others through
  // shared borrows, like `Rc<Watch>` with `&self` methods), so their operations are const, and the reactor links and
  // updates them through this. Sound because every member the reactor or an operation writes is `mutable`, and the
  // reactor's lock (or the atomic state word) serializes those writes.

  template <typename T> [[nodiscard]] T &mut_as() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("every field the reactor writes through this is mutable, and its lock or the atomic state word "
                  "serializes the writes; no node is created const-only (they are shared handles)") {
      return static_cast<T &>(const_cast<ready_node &>(*this));
    }
  }

  mutable std::atomic<std::uint32_t> state_{0};
  strand_borrow strand_{};

private:
  friend class reactor_core;
  template <typename, typename> friend class reloco::io::basic_reactor;

  enum class place : std::uint8_t { none, local, strand, held };

  const node_ops *ops_;
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable ready_node *incoming_next_{nullptr};
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable ready_node *prev_{nullptr};
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable ready_node *next_{nullptr};
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable frame_base *frame_{nullptr};
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable place place_{place::none};
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable bool running_{false};
  RELOCO_UNSAFE("the node's links and state in the reactor's queues: changed only under the reactor's lock (a no-op "
                "lock on a single-threaded reactor, which runs on one thread)")
  mutable bool deferred_{false}; // became ready again while running: queued again when the callback returns
};

/**
 * @brief The non-template part of a reactor reachable from any context: the lock-free incoming stack, the work
 * count, and how to wake the reactor. `notify` and `post` need nothing else.
 */
class reactor_core {
public:
  using interrupt_fn = void (*)(void *ctx) noexcept;

  constexpr reactor_core(interrupt_fn on_interrupt, void *ctx RELOCO_LIFETIMEBOUND) noexcept
      : interrupt_(on_interrupt), ctx_(ctx) {}
  reactor_core(const reactor_core &) = delete;
  reactor_core &operator=(const reactor_core &) = delete;

  /** @brief Marks @p node ready with @p bits; pushes it if it was not queued. Lock-free; any context. Returns
   * whether it pushed the node. */
  bool mark_ready(ready_node &node, std::uint32_t bits) noexcept {
    const std::uint32_t old = node.state_.fetch_or(bits | ready_node::queued_bit, std::memory_order_acq_rel);
    if ((old & ready_node::queued_bit) != 0) {
      return false;
    }
    ready_node *head = incoming_.load(std::memory_order_relaxed);
    do {
      node.incoming_next_ = head;
    } while (!incoming_.compare_exchange_weak(head, &node, std::memory_order_release, std::memory_order_relaxed));
    return true;
  }

  void interrupt() noexcept { interrupt_(ctx_); }

  void add_work() noexcept { outstanding_.fetch_add(1, std::memory_order_relaxed); }
  void remove_work() noexcept {
    RELOCO_DEBUG_ASSERT(outstanding_.load(std::memory_order_relaxed) != 0, "io: work count underflow");
    outstanding_.fetch_sub(1, std::memory_order_release);
  }
  [[nodiscard]] std::size_t outstanding() const noexcept { return outstanding_.load(std::memory_order_acquire); }

  /** @brief Takes everything pushed so far, oldest first, linked through `incoming_next_`. One taker at a time. */
  [[nodiscard]] ready_node *take_incoming() noexcept {
    ready_node *stack = incoming_.exchange(nullptr, std::memory_order_acquire);
    ready_node *chain = nullptr; // the stack is newest first: reverse it
    while (stack != nullptr) {
      RELOCO_UNSAFE("take_incoming is the one taker: the exchange gave it every pushed node, which stays alive until "
                    "removed from the queues (remove_node, under the lock)") {
        ready_node *next = stack->incoming_next_;
        stack->incoming_next_ = chain;
        chain = stack;
        stack = next;
      }
    }
    return chain;
  }
  [[nodiscard]] bool has_incoming() const noexcept { return incoming_.load(std::memory_order_acquire) != nullptr; }

private:
  std::atomic<ready_node *> incoming_{nullptr};
  std::atomic<std::size_t> outstanding_{0};
  interrupt_fn interrupt_;
  void *ctx_;
};

// A callback that does not take the object it is registered on (`f()`, or `f(events)` for a watch), called the way
// the object calls its handler. A named class rather than a lambda: MSVC cannot use a closure type declared inside
// a member function template in inplace_function's constexpr table.
template <typename G, typename Self> struct ignore_self {
  G g;
  void operator()(const Self &) noexcept { g(); }
};
template <typename G, typename Self> struct ignore_self_events {
  G g;
  void operator()(const Self &, io_events ev) noexcept { g(ev); }
};
} // namespace detail

/**
 * @brief The part of a watch that platform glue sees: `notify` (from a wake callback, any context) and `deliver`
 * (from inside the platform's `wait`). Not a template.
 */
class RELOCO_POINTER watch_base : public detail::ready_node {
public:
  /** @brief The source has @p events. Lock-free and safe from any context: another thread, a wake callback
   * running with a spinlock held, an interrupt handler. Wakes the reactor. */
  void notify(io_events events) const noexcept {
    // Read the core first: once mark_ready() publishes this watch, another thread may run it and destroy it.
    const value_ptr<detail::reactor_core> core = core_;
    RELOCO_UNSAFE("core_ is set by arm under the lock and kept while the watch is alive; mut_as as in ready_node: the "
                  "state word and incoming link are atomic or written by the one pusher") {
      if (core && core->mark_ready(mut_as<watch_base>(), events.bits())) {
        core->interrupt();
      }
    }
  }

  /** @brief `notify` for a platform's `wait`, which the reactor leaves by itself: no wakeup needed. */
  void deliver(io_events events) const noexcept {
    const value_ptr<detail::reactor_core> core = core_;
    if (core) {
      RELOCO_UNSAFE("as notify(): core_ points at the reactor this watch is armed on, which outlives it") {
        (void)core->mark_ready(mut_as<watch_base>(), events.bits());
      }
    }
  }

protected:
  constexpr explicit watch_base(const node_ops &ops RELOCO_LIFETIMEBOUND) noexcept : ready_node(ops) {}
  ~watch_base() = default;

  // Set when first armed and kept: notify() may race with nothing but its own source, which detach() quiesces.
  RELOCO_UNSAFE("bound at the first arm, under the reactor's lock; read under it afterwards")
  mutable value_ptr<detail::reactor_core> core_{};
};

// ---- strand -----------------------------------------------------------------------------------------------------

/**
 * @brief A group of objects whose callbacks never run concurrently with each other, in a multi-threaded reactor
 * (in a single-threaded one, nothing runs concurrently anyway). Put an object on a strand with its `set_strand`
 * before arming, starting or posting it. Ready objects of a busy strand wait their turn in readiness order.
 *
 * Destroy a strand only after the objects on it (or after taking them off it). What owns a strand together with several
 * objects whose callbacks use each other has a `strand_closer` as its last member.
 */
template <typename Reactor> class RELOCO_POINTER io_strand final : public detail::strand_base {
public:
  explicit io_strand(const Reactor &reactor RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(reactor)) {}
  ~io_strand() {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; destroy_strand only unlinks this strand under the lock") {
      reactor_->destroy_strand(*this);
    }
  }
  io_strand(const io_strand &) = delete;
  io_strand &operator=(const io_strand &) = delete;

  /** @brief No callback of the strand's objects runs from here on: waits for one that runs on another thread, and drops
   * what is or gets ready later. The objects can then be destroyed in any order. For good. */
  void close() const noexcept {
    RELOCO_UNSAFE("reactor_ was bound from the constructor's lifetimebound reactor, which outlives the strand; "
                  "close_strand changes it under the lock") {
      reactor_->close_strand(*this);
    }
  }

private:
  friend Reactor;
  template <typename> friend class io_watch;
  template <typename> friend class io_timer;
  template <typename> friend class io_completion;
  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_;
};

/** @brief Closes a strand when it is destroyed. */
template <typename Reactor> class RELOCO_POINTER io_strand_closer {
public:
  explicit io_strand_closer(const io_strand<Reactor> &s RELOCO_LIFETIMEBOUND) noexcept : strand_(std::addressof(s)) {}
  ~io_strand_closer() {
    RELOCO_UNSAFE("strand_ is the constructor's strand, which outlives this") { strand_->close(); }
  }
  io_strand_closer(const io_strand_closer &) = delete;
  io_strand_closer &operator=(const io_strand_closer &) = delete;

private:
  value_ptr<const io_strand<Reactor>> strand_;
};

// ---- watch ------------------------------------------------------------------------------------------------------

/**
 * @brief Readiness of one source (see the file comment). Armed with `arm`, told through the `on_ready` callback.
 */
template <typename Reactor> class io_watch final : public watch_base {
public:
  using platform_type = typename Reactor::platform_type;
  using source_type = typename platform_type::source_type;
  using handler_type = inplace_function<void(const io_watch &, io_events), RELOCO_IO_HANDLER_CAPACITY>;

  io_watch() noexcept : watch_base(ops) {}
  ~io_watch() {
    if (reactor_) {
      RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), "
                    "so the reactor outlives the handle; destroy_watch takes the watch out of every queue under the "
                    "lock before it dies") {
        reactor_->destroy_watch(*this);
      }
    }
  }
  io_watch(const io_watch &) = delete;
  io_watch &operator=(const io_watch &) = delete;
  io_watch(io_watch &&) = delete;
  io_watch &operator=(io_watch &&) = delete;

  /**
   * @brief The callback, run with the events that occurred (within the interest, plus `error` and `hangup`). It may
   * take the watch first (`f(const io_watch &self, io_events)`): a callback reaches its own watch through it, as it
   * cannot borrow the watch that holds it (Rust's borrow rules).
   */
  template <typename F> void on_ready(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    if constexpr (std::is_invocable_v<std::decay_t<F> &, const io_watch &, io_events>)
      handler_ = std::forward<F>(f);
    else
      handler_ = detail::ignore_self_events<std::decay_t<F>, io_watch>{std::forward<F>(f)};
  }

  /** @brief Runs the callback on @p s, serialized with the strand's other objects. Before arming. */
  void set_strand(const typename Reactor::strand &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSERT(!attached_, "io: set_strand on an armed watch");
    RELOCO_ASSERT(!reactor_ || reactor_.get() == s.reactor_.get(), "io: strand of another reactor");
    strand_.to = s;
  }

  /**
   * @brief Starts watching @p source for @p what on @p reactor.
   * @return `busy` if already attached, `invalid_argument` without a callback, or the platform's error.
   */
  [[nodiscard]] result<void> arm(const Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, source_type source,
                                 interest what, trigger how = trigger::level) const noexcept {
    return reactor.arm_watch(mut_as<io_watch>(), source, what, how);
  }

  /** @brief Changes the interest, or re-enables a oneshot watch after it fired. */
  [[nodiscard]] result<void> rearm(interest what) const noexcept {
    if (!reactor_) {
      return reloco::unexpected(error::invalid_state);
    }
    RELOCO_UNSAFE(
        "the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so the "
        "reactor outlives the handle; rearm_watch changes the watch's mutable registration under the lock") {
      return reactor_->rearm_watch(mut_as<io_watch>(), what, nullopt);
    }
  }
  [[nodiscard]] result<void> rearm(interest what, trigger how) const noexcept {
    if (!reactor_) {
      return reloco::unexpected(error::invalid_state);
    }
    RELOCO_UNSAFE(
        "the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so the "
        "reactor outlives the handle; rearm_watch changes the watch's mutable registration under the lock") {
      return reactor_->rearm_watch(mut_as<io_watch>(), what, optional<trigger>(how));
    }
  }

  /**
   * @brief Stops watching: unhooks the source and drops readiness not yet dispatched. Does not wait for a
   * callback running on another thread. @return Whether the watch was armed.
   */
  bool cancel() const noexcept {
    RELOCO_UNSAFE(
        "the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so the "
        "reactor outlives the handle; cancel_watch changes the watch's mutable registration under the lock") {
      return reactor_ ? reactor_->cancel_watch(mut_as<io_watch>()) : false;
    }
  }

  /** @brief Attached to a reactor (between `arm` and `cancel`), even if a oneshot fired. */
  [[nodiscard]] bool attached() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; the flag is read under the lock") {
      return reactor_ ? reactor_->read_locked(attached_) : false;
    }
  }
  /** @brief Will run its callback on readiness. */
  [[nodiscard]] bool armed() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; the flag is read under the lock") {
      return reactor_ ? reactor_->read_locked(armed_) : false;
    }
  }

  /** @brief The platform's per-watch state (a kernel wait-queue entry, a knote...). For platform glue. */
  [[nodiscard]] typename platform_type::watch_data &platform_data() & noexcept RELOCO_LIFETIMEBOUND { return data_; }

private:
  friend Reactor;

  static bool prepare(detail::ready_node &node, std::uint32_t pending) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type (io_watch::ops is "
                  "installed only by io_watch); prepare runs under the reactor's lock") {
      auto &self = static_cast<io_watch &>(node);
      if (!self.attached_ || !self.armed_) {
        return false; // cancelled, or a oneshot that fired: readiness waits for rearm
      }
      const io_events events = io_events::filter(io_events(pending & events_mask), self.interest_);
      if (events.empty()) {
        return false;
      }
      if (self.trigger_ == trigger::oneshot) {
        self.armed_ = false;
        self.core_->remove_work();
        self.reactor_->trace_wait_end(self);
      }
      self.events_ = events;
      return true;
    }
  }
  static void invoke(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; the reactor runs one "
                  "invocation of a node at a time") {
      auto &self = static_cast<io_watch &>(node);
      self.handler_(self, self.events_);
    }
  }
  static void finish(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; finish runs under the "
                  "reactor's lock, and reactor_ is set while the watch is attached") {
      auto &self = static_cast<io_watch &>(node);
      if (self.attached_ && self.armed_ && self.trigger_ == trigger::level) {
        platform_type::repoll(self.reactor_->backend_, self);
      }
    }
  }
  static constexpr node_ops ops{&io_watch::prepare, &io_watch::invoke, &io_watch::finish, traced_kind::watch};

  RELOCO_UNSAFE("replaced only by the non-const setters; the reactor runs it one invocation at a time, under its "
                "callback protocol")
  mutable handler_type handler_{};
  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_{}; // bound at the first arm
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable typename platform_type::watch_data data_{};
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable interest interest_{};
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable io_events events_{};
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable trigger trigger_{trigger::level};
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::uint32_t arms_{0}; // how often it was armed: tells one registration from the next
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool attached_{false};
  RELOCO_UNSAFE("the watch's registration: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool armed_{false};
};

// ---- completion -------------------------------------------------------------------------------------------------

/**
 * @brief Work posted to a reactor: `post` queues it from any context, and the reactor runs its callback once.
 * Posting it again before it ran does nothing, so a completion also works as a coalescing "something changed"
 * signal. Posting it while its callback runs queues it to run again afterwards.
 */
template <typename Reactor> class io_completion final : public detail::ready_node {
public:
  using handler_type = inplace_function<void(const io_completion &), RELOCO_IO_HANDLER_CAPACITY>;

  explicit io_completion(const Reactor &reactor RELOCO_LIFETIMEBOUND) noexcept
      : ready_node(ops), reactor_(std::addressof(reactor)) {}
  io_completion(const Reactor &reactor RELOCO_LIFETIMEBOUND,
                const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : io_completion(reactor) {
    RELOCO_ASSERT(s.reactor_.get() == reactor_.get(), "io: strand of another reactor");
    strand_.to = s;
  }
  ~io_completion() {
    RELOCO_UNSAFE(
        "the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so the "
        "reactor outlives the handle; destroy_completion takes it out of every queue under the lock before it dies") {
      reactor_->destroy_completion(*this);
    }
  }
  io_completion(const io_completion &) = delete;
  io_completion &operator=(const io_completion &) = delete;
  io_completion(io_completion &&) = delete;
  io_completion &operator=(io_completion &&) = delete;

  /**
   * @brief The callback. Set it before the first `post`. It may take the completion (`f(const io_completion &self)`)
   * to post itself again: it cannot borrow the completion that holds it (Rust's borrow rules).
   */
  template <typename F> void on_run(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    if constexpr (std::is_invocable_v<std::decay_t<F> &, const io_completion &>)
      handler_ = std::forward<F>(f);
    else
      handler_ = detail::ignore_self<std::decay_t<F>, io_completion>{std::forward<F>(f)};
  }

  /** @brief Queues the completion and wakes the reactor. Lock-free; any context, including interrupt handlers.
   * @return False if it was already queued. */
  bool post() const noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(handler_), "io: completion posted without a callback");
    // Nothing of *this is touched once mark_ready() publishes it: another thread may run it and destroy it.
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; mark_ready is lock-free, and nothing of *this is touched after it "
                  "publishes the node") {
      detail::reactor_core &core = reactor_->core_;
      // Count the work before it becomes visible, so the reactor never sees it queued but uncounted.
      core.add_work();
      if (!core.mark_ready(mut_as<io_completion>(), 0)) {
        core.remove_work();
        return false;
      }
      core.interrupt();
      return true;
    }
  }

  /** @brief A handle that can only post this completion (Rust's `mio::Waker`), for other threads: Send and Sync
   * under either threading policy, as `post()` is lock-free. It borrows the completion. */
  [[nodiscard]] io_poster<Reactor> poster() const & noexcept RELOCO_LIFETIMEBOUND { return io_poster<Reactor>(*this); }

  /** @brief Takes back a post that has not run yet. @return Whether a post was taken back. */
  bool cancel() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; cancel_completion unlinks it under the lock") {
      return reactor_->cancel_completion(mut_as<io_completion>());
    }
  }

private:
  friend Reactor;

  static bool prepare(detail::ready_node &node, std::uint32_t) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type (io_completion::ops); "
                  "reactor_ is bound before a completion can be posted") {
      static_cast<io_completion &>(node).reactor_->core_.remove_work();
    }
    return true;
  }
  static void invoke(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; the reactor runs one "
                  "invocation of a node at a time") {
      auto &self = static_cast<io_completion &>(node);
      self.handler_(self);
    }
  }
  static void finish(detail::ready_node &) noexcept {}
  static constexpr node_ops ops{&io_completion::prepare, &io_completion::invoke, &io_completion::finish,
                                traced_kind::completion};

  RELOCO_UNSAFE("replaced only by the non-const setters; the reactor runs it one invocation at a time, under its "
                "callback protocol")
  mutable handler_type handler_{};
  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_;
};

/** @brief Posts an `io_completion` from any thread (see `io_completion::poster()`). */
template <typename Reactor> class RELOCO_POINTER io_poster {
public:
  /** @brief Queues the completion and wakes the reactor (see `io_completion::post()`). */
  bool post() const noexcept {
    RELOCO_UNSAFE("completion_ is the completion poster() borrowed, which outlives this handle") {
      return completion_->post();
    }
  }

private:
  friend class io_completion<Reactor>;
  explicit io_poster(const io_completion<Reactor> &c RELOCO_LIFETIMEBOUND) noexcept : completion_(&c) {}
  const io_completion<Reactor> *completion_;
};

// ---- timer ------------------------------------------------------------------------------------------------------

/** @brief A one-shot or periodic timer on a reactor's clock. */
template <typename Reactor> class io_timer final : public detail::ready_node {
public:
  using handler_type = inplace_function<void(const io_timer &), RELOCO_IO_HANDLER_CAPACITY>;

  io_timer() noexcept : ready_node(ops) {}
  ~io_timer() {
    if (reactor_) {
      RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), "
                    "so the reactor outlives the handle; destroy_timer takes it out of the schedule and the queues "
                    "under the lock before it dies") {
        reactor_->destroy_timer(*this);
      }
    }
  }
  io_timer(const io_timer &) = delete;
  io_timer &operator=(const io_timer &) = delete;

  /**
   * @brief The callback. It may take the timer (`f(const io_timer &self)`) to cancel or restart it: it cannot borrow
   * the timer that holds it (Rust's borrow rules).
   */
  template <typename F> void on_expiry(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    if constexpr (std::is_invocable_v<std::decay_t<F> &, const io_timer &>)
      handler_ = std::forward<F>(f);
    else
      handler_ = detail::ignore_self<std::decay_t<F>, io_timer>{std::forward<F>(f)};
  }

  /** @brief Runs the callback on @p s, serialized with the strand's other objects. Before starting. */
  void set_strand(const typename Reactor::strand &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSERT(!reactor_ || reactor_.get() == s.reactor_.get(), "io: strand of another reactor");
    strand_.to = s;
  }

  /** @brief Runs the callback once at @p deadline (restarting the timer if it was pending). */
  void start_at(const Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, reloco::instant deadline) const noexcept {
    reactor.start_timer(mut_as<io_timer>(), deadline, duration());
  }
  /** @brief Runs the callback once, @p delay from now. */
  void start_after(const Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, duration delay) const noexcept {
    reactor.start_timer(mut_as<io_timer>(), reactor.now() + delay, duration());
  }
  /** @brief Runs the callback every @p period, the first time one period from now. Periods are counted from the
   * previous deadline, not from when the callback ran, so the timer does not drift. */
  void start_periodic(const Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, duration period) const noexcept {
    RELOCO_ASSERT(!period.is_zero(), "io: periodic timer with a zero period");
    reactor.start_timer(mut_as<io_timer>(), reactor.now() + period, period);
  }

  /** @brief Stops the timer, including an expiry not yet dispatched. Does not wait for a callback running on
   * another thread. @return Whether a callback was still to come. */
  bool cancel() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; cancel_timer unlinks it under the lock") {
      return reactor_ ? reactor_->cancel_timer(mut_as<io_timer>()) : false;
    }
  }

  /** @brief Started and not yet expired (a periodic timer stays pending until cancelled). */
  [[nodiscard]] bool pending() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; the flag is read under the lock") {
      return reactor_ ? reactor_->read_locked(pending_) : false;
    }
  }
  /** @brief The next deadline. */
  [[nodiscard]] reloco::instant deadline() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; the deadline is read under the lock") {
      return reactor_ ? reactor_->read_locked(deadline_) : deadline_;
    }
  }
  /** @brief For a periodic timer, inside its callback: deadlines that passed without a run (0 when on time). */
  [[nodiscard]] std::uint64_t overruns() const noexcept { return overruns_; }

private:
  friend Reactor;

  struct key_type {
    reloco::instant deadline;
    std::uint64_t sequence;
    [[nodiscard]] friend constexpr bool operator<(const key_type &a, const key_type &b) noexcept {
      return a.deadline < b.deadline || (a.deadline == b.deadline && a.sequence < b.sequence);
    }
  };
  struct key_of {
    [[nodiscard]] constexpr key_type operator()(const io_timer &t) const noexcept {
      return key_type{t.deadline_, t.sequence_};
    }
  };

  static bool prepare(detail::ready_node &node, std::uint32_t) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type (io_timer::ops); "
                  "prepare runs under the reactor's lock, which guards the overrun counts") {
      auto &self = static_cast<io_timer &>(node);
      self.overruns_ = self.queued_overruns_;
      self.queued_overruns_ = 0;
      return true;
    }
  }
  static void invoke(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; the reactor runs one "
                  "invocation of a node at a time") {
      auto &self = static_cast<io_timer &>(node);
      self.handler_(self);
    }
  }
  static void finish(detail::ready_node &) noexcept {}
  static constexpr node_ops ops{&io_timer::prepare, &io_timer::invoke, &io_timer::finish, traced_kind::timer};

  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable intrusive_rbtree_hook<io_timer> hook_{};
  RELOCO_UNSAFE("replaced only by the non-const setters; the reactor runs it one invocation at a time, under its "
                "callback protocol")
  mutable handler_type handler_{};
  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_{}; // bound at the first start
  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable reloco::instant deadline_{};
  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable duration period_{};
  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::uint64_t sequence_{0};
  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::uint64_t queued_overruns_{0}; // under the lock, for the expiry waiting to run
  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::uint64_t overruns_{0}; // for the running callback
  RELOCO_UNSAFE("the timer's schedule: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool pending_{false}; // in the timer tree
};

// ---- poller -----------------------------------------------------------------------------------------------------

/**
 * @brief A callback the reactor runs once every round while it is armed, for hardware it cannot wait on: a device
 * without an interrupt that must be polled (a NIC, a USB host controller, a UART), or a superloop step.
 *
 * While a poller is armed the reactor never sleeps: each round runs every armed poller once, interleaved with the
 * other ready callbacks (a poller goes back to the end of the queue after it runs), and lets the platform collect
 * readiness without waiting, so watches and timers keep firing. An armed poller counts as work: `run` does not
 * return for lack of it. Stop it (`stop`, or destroy it) to let the reactor sleep again.
 */
template <typename Reactor> class io_poller final : public detail::ready_node {
public:
  using handler_type = inplace_function<void(const io_poller &), RELOCO_IO_HANDLER_CAPACITY>;

  io_poller() noexcept : ready_node(ops) {}
  ~io_poller() {
    if (reactor_) {
      RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), "
                    "so the reactor outlives the handle; destroy_poller takes it out of the queues under the lock "
                    "before it dies") {
        reactor_->destroy_poller(*this);
      }
    }
  }
  io_poller(const io_poller &) = delete;
  io_poller &operator=(const io_poller &) = delete;

  /**
   * @brief The callback. It may take the poller (`f(const io_poller &self)`) to stop it: it cannot borrow the
   * poller that holds it (Rust's borrow rules).
   */
  template <typename F> void on_poll(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    if constexpr (std::is_invocable_v<std::decay_t<F> &, const io_poller &>)
      handler_ = std::forward<F>(f);
    else
      handler_ = detail::ignore_self<std::decay_t<F>, io_poller>{std::forward<F>(f)};
  }

  /** @brief Arms the poller on @p reactor: its callback runs from the next round on, every round. */
  void start(const Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    reactor.start_poller(mut_as<io_poller>());
  }

  /** @brief Disarms it, including a round queued but not yet run. Inside its own callback, it is not run again.
   * Does not wait for a callback running on another thread. @return Whether it was armed. */
  bool stop() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; stop_poller unlinks it under the lock") {
      return reactor_ ? reactor_->stop_poller(mut_as<io_poller>()) : false;
    }
  }

  /** @brief Armed: runs every round. */
  [[nodiscard]] bool armed() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; the flag is read under the lock") {
      return reactor_ ? reactor_->read_locked(armed_) : false;
    }
  }

private:
  friend Reactor;

  static bool prepare(detail::ready_node &node, std::uint32_t) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type (io_poller::ops)") {
      return static_cast<io_poller &>(node).armed_;
    }
  }
  static void invoke(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; the reactor runs one "
                  "invocation of a node at a time") {
      auto &self = static_cast<io_poller &>(node);
      self.handler_(self);
    }
  }
  static void finish(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; reactor_ is bound "
                  "before a poller is armed, and finish runs under its lock") {
      auto &self = static_cast<io_poller &>(node);
      if (self.armed_) {
        self.reactor_->requeue_poller(self);
      }
    }
  }
  static constexpr node_ops ops{&io_poller::prepare, &io_poller::invoke, &io_poller::finish, traced_kind::poller};

  RELOCO_UNSAFE("replaced only by the non-const setters; the reactor runs it one invocation at a time, under its "
                "callback protocol")
  mutable handler_type handler_{};
  RELOCO_UNSAFE("bound at the first start under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_;
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool armed_{false};
};

// ---- event ------------------------------------------------------------------------------------------------------

/**
 * @brief A manual-reset event: a flag that callbacks wait on. `set` runs every waiting callback (each posted to the
 * reactor as a completion) and leaves the flag set, so a later wait finishes at once, until `reset`. For a waiter
 * that also needs a time limit, combine it with a timer, or in a coroutine use `with_timeout(r, d, wait_event)`.
 */
template <typename Reactor> class RELOCO_POINTER io_event {
public:
  explicit io_event(const Reactor &reactor RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : reactor_(std::addressof(reactor)) {}
  ~io_event() {
    RELOCO_UNSAFE("reactor_ was bound from a reference the event captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so the "
                  "reactor outlives it; drop_event_waiters unlinks every waiter under the lock") {
      reactor_->drop_event_waiters(*this);
    }
  }
  io_event(const io_event &) = delete;
  io_event &operator=(const io_event &) = delete;

  /** @brief Sets the flag and posts every waiting callback. */
  void set() const noexcept {
    RELOCO_UNSAFE("reactor_ was bound from a reference the event captures, so the reactor outlives it") {
      reactor_->set_event(*this);
    }
  }
  /** @brief Clears the flag: waits from now on wait for the next `set`. */
  void reset() const noexcept {
    RELOCO_UNSAFE("reactor_ was bound from a reference the event captures, so the reactor outlives it") {
      reactor_->reset_event(*this);
    }
  }
  [[nodiscard]] bool is_set() const noexcept {
    RELOCO_UNSAFE("reactor_ was bound from a reference the event captures, so the reactor outlives it; the flag is "
                  "read under the lock") {
      return reactor_->read_locked(set_);
    }
  }

private:
  friend Reactor;
  friend class io_event_waiter<Reactor>;

  value_ptr<const Reactor> reactor_;
  RELOCO_UNSAFE("the event's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool set_{false};
  RELOCO_UNSAFE("the event's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable io_event_waiter<Reactor> *first_{nullptr};
  RELOCO_UNSAFE("the event's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable io_event_waiter<Reactor> *last_{nullptr};
};

/** @brief One wait on an `io_event`: its callback runs (on the reactor, as a completion) when the event is set.
 * A pinned link, as every object of the reactor: its destructor takes it off the event's list. */
template <typename Reactor> class RELOCO_PIN_LINK io_event_waiter {
public:
  explicit io_event_waiter(const Reactor &reactor RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(reactor)), done_(reactor) {}
  ~io_event_waiter() { (void)cancel(); }
  io_event_waiter(const io_event_waiter &) = delete;
  io_event_waiter &operator=(const io_event_waiter &) = delete;

  /** @brief The callback. Set it before `wait`. */
  template <typename F> void on_set(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    done_.on_run(std::forward<F>(f));
  }

  /** @brief Waits for @p ev: the callback is posted when it is set, at once if it already is. A waiter waits on one
   * event at a time, of the same reactor; waiting again first cancels the previous wait. */
  void wait(const io_event<Reactor> &ev RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RELOCO_ASSERT(ev.reactor_.get() == reactor_.get(), "io: event of another reactor");
    (void)cancel();
    RELOCO_UNSAFE("reactor_ was bound from the constructor's lifetimebound reactor, which outlives the waiter") {
      reactor_->wait_event(ev, const_cast<io_event_waiter &>(*this));
    }
  }

  /** @brief Ends the wait: unlinks it, and takes back a callback posted but not yet run. @return Whether a wait or
   * a posted callback was taken back. */
  bool cancel() const noexcept {
    bool was = false;
    // event_ is read under the lock only: a set() on another thread clears it.
    RELOCO_UNSAFE("reactor_ was bound from the constructor's lifetimebound reactor, which outlives the waiter") {
      was = reactor_->unlink_event_waiter(const_cast<io_event_waiter &>(*this));
    }
    return done_.cancel() || was;
  }

  /** @brief Linked into an event, its callback not yet posted. */
  [[nodiscard]] bool waiting() const noexcept {
    RELOCO_UNSAFE(
        "reactor_ was bound from the constructor's lifetimebound reactor, which outlives the waiter; the link "
        "is read under the lock") {
      return reactor_->read_locked(event_) != nullptr;
    }
  }

private:
  friend Reactor;

  value_ptr<const Reactor> reactor_;
  io_completion<Reactor> done_;
  RELOCO_UNSAFE("the waiter's links: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable const io_event<Reactor> *event_{nullptr};
  RELOCO_UNSAFE("the waiter's links: changed only under the reactor's lock")
  mutable io_event_waiter *prev_{nullptr};
  RELOCO_UNSAFE("the waiter's links: changed only under the reactor's lock")
  mutable io_event_waiter *next_{nullptr};
};

// ---- cancellation -----------------------------------------------------------------------------------------------

/**
 * @brief A request to stop, raised from anywhere and answered on the reactor. `emit()` is lock-free and safe from
 * any context, including interrupt handlers; every `cancel_slot` connected to the signal then runs its callback on
 * the reactor, like any other object (serialized, on its strand, safely destructible).
 *
 * The signal is sticky: once emitted it stays emitted until `reset()`, and a slot connected afterwards runs at
 * once. That makes it fit for "stop this connection" or "this request timed out": the code that starts an
 * operation connects a slot whose callback cancels it, whenever that happens to be.
 *
 * The signal must outlive the slots connected to it.
 */
template <typename Reactor> class RELOCO_POINTER io_cancel_signal final : public detail::ready_node {
public:
  explicit io_cancel_signal(const Reactor &reactor RELOCO_LIFETIMEBOUND) noexcept
      : ready_node(ops), reactor_(std::addressof(reactor)) {}
  ~io_cancel_signal() {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; destroy_signal unlinks it under the lock before it dies") {
      reactor_->destroy_signal(*this);
    }
  }
  io_cancel_signal(const io_cancel_signal &) = delete;
  io_cancel_signal &operator=(const io_cancel_signal &) = delete;

  /** @brief Requests cancellation: every connected slot's callback runs on the reactor. Any context. Returns
   * false if the signal was already emitted (nothing more happens). */
  bool emit() const noexcept {
    if (emitted_.exchange(true, std::memory_order_acq_rel)) {
      return false;
    }
    // As in post(): nothing of *this is touched once it is published.
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; mark_ready is lock-free, and nothing of *this is touched after it "
                  "publishes the node") {
      detail::reactor_core &core = reactor_->core_;
      if (core.mark_ready(mut_as<io_cancel_signal>(), 0)) {
        core.interrupt();
      }
      return true;
    }
  }

  [[nodiscard]] bool emitted() const noexcept { return emitted_.load(std::memory_order_acquire); }

  /** @brief Makes the signal usable again. Slots already queued by the last emit still run. Not concurrently
   * with `emit`. */
  void reset() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; reset_signal unlinks it under the lock") {
      reactor_->reset_signal(mut_as<io_cancel_signal>());
    }
  }

private:
  friend Reactor;
  template <typename> friend class io_cancel_slot;

  // Dispatching the signal itself runs no callback: it queues its slots (under the reactor's lock).
  static bool prepare(detail::ready_node &node, std::uint32_t) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type "
                  "(io_cancel_signal::ops); prepare runs under the reactor's lock, which fan_out needs") {
      auto &self = static_cast<io_cancel_signal &>(node);
      self.reactor_->fan_out(self);
    }
    return false;
  }
  static void invoke(detail::ready_node &) noexcept {}
  static void finish(detail::ready_node &) noexcept {}
  static constexpr node_ops ops{&io_cancel_signal::prepare, &io_cancel_signal::invoke, &io_cancel_signal::finish};

  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_;

  RELOCO_UNSAFE("the connected slots: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable io_cancel_slot<Reactor> *first_{nullptr}; // connected slots, under the reactor's lock

  mutable std::atomic<bool> emitted_{false};
};

/**
 * @brief A callback run when the `cancel_signal` it is connected to is emitted. Connect and disconnect from any
 * thread; destroying the slot disconnects it (and waits for its callback running on another thread, like every
 * object).
 */
template <typename Reactor> class io_cancel_slot final : public detail::ready_node {
public:
  using handler_type = inplace_function<void(const io_cancel_slot &), RELOCO_IO_HANDLER_CAPACITY>;

  io_cancel_slot() noexcept : ready_node(ops) {}
  ~io_cancel_slot() {
    if (reactor_) {
      RELOCO_UNSAFE(
          "the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so the "
          "reactor outlives the handle; destroy_slot disconnects and unlinks it under the lock before it dies") {
        reactor_->destroy_slot(*this);
      }
    }
  }
  io_cancel_slot(const io_cancel_slot &) = delete;
  io_cancel_slot &operator=(const io_cancel_slot &) = delete;

  /**
   * @brief The callback. Set it before connecting. It may take the slot (`f(const io_cancel_slot &self)`) to
   * disconnect it: it cannot borrow the slot that holds it (Rust's borrow rules).
   */
  template <typename F> void on_cancel(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    if constexpr (std::is_invocable_v<std::decay_t<F> &, const io_cancel_slot &>)
      handler_ = std::forward<F>(f);
    else
      handler_ = detail::ignore_self<std::decay_t<F>, io_cancel_slot>{std::forward<F>(f)};
  }

  /** @brief Runs the callback on @p s, serialized with the strand's other objects. Before connecting. */
  void set_strand(const typename Reactor::strand &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { strand_.to = s; }

  /** @brief Connects to @p signal (moving from another signal if connected). If @p signal was already emitted, the
   * callback runs soon. */
  void connect(const io_cancel_signal<Reactor> &signal RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RELOCO_UNSAFE("signal is a live reference, and its reactor_ was bound by its constructor from a reference it "
                  "captures; connect_slot links both under that reactor's lock") {
      signal.reactor_->connect_slot(mut_as<io_cancel_slot>(), signal.template mut_as<io_cancel_signal<Reactor>>());
    }
  }
  /** @brief Disconnects, dropping a callback queued but not yet run. Does not wait for a callback running on
   * another thread. @return Whether a callback was still to come. */
  bool disconnect() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; disconnect_slot unlinks it under the lock") {
      return reactor_ ? reactor_->disconnect_slot(mut_as<io_cancel_slot>()) : false;
    }
  }

  [[nodiscard]] bool connected() const noexcept {
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle; the flag is read under the lock") {
      return reactor_ ? reactor_->read_locked(connected_) : false;
    }
  }

private:
  friend Reactor;
  template <typename> friend class io_cancel_signal;

  static bool prepare(detail::ready_node &node, std::uint32_t) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type (io_cancel_slot::ops); "
                  "prepare runs under the reactor's lock, which guards connected_") {
      return static_cast<io_cancel_slot &>(node).connected_;
    }
  }
  static void invoke(detail::ready_node &node) noexcept {
    RELOCO_UNSAFE("ops_ is the table of the type that built this node, so the node is that type; the reactor runs one "
                  "invocation of a node at a time") {
      auto &self = static_cast<io_cancel_slot &>(node);
      self.handler_(self);
    }
  }
  static void finish(detail::ready_node &) noexcept {}
  static constexpr node_ops ops{&io_cancel_slot::prepare, &io_cancel_slot::invoke, &io_cancel_slot::finish,
                                traced_kind::cancel_slot};

  RELOCO_UNSAFE("replaced only by the non-const setters; the reactor runs it one invocation at a time, under its "
                "callback protocol")
  mutable handler_type handler_{};
  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<const Reactor> reactor_{}; // set at the first connect; kept for the destructor
  RELOCO_UNSAFE("bound at the first use under the reactor's lock, and kept until the handle is destroyed")
  mutable value_ptr<io_cancel_signal<Reactor>> signal_{}; // the signal connected to; used only while connected

  RELOCO_UNSAFE("the slot's connection: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable io_cancel_slot *slot_prev_{nullptr};
  RELOCO_UNSAFE("the slot's connection: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable io_cancel_slot *slot_next_{nullptr};

  RELOCO_UNSAFE("the slot's connection: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool connected_{false};
};

/**
 * @brief A `cancel_signal` that emits itself when its timer expires: a timeout for any operation that takes a cancel
 * signal (descriptor operations, signal waits, coroutine waits).
 *
 * @code
 * reactor::timeout_signal timeout(r);
 * timeout.start_after(reloco::duration::from_secs(5));
 * io::async_read_some(rd, fd, buf, [&timeout](reloco::result<std::size_t> n) noexcept {
 *   if (!n && timeout.expired()) { ... } // operation_canceled because time ran out
 *   timeout.stop();
 * }, timeout.signal());
 * @endcode
 *
 * `link(outer)` also emits it when @p outer is emitted, so one signal covers "time is up" and "stop everything".
 * Start, stop and link it from one thread at a time, and not while its timer may be firing on another thread: from
 * the reactor (a handler), or before the reactor runs. The operations it is passed to must end before it is
 * destroyed, like with any signal.
 */
template <typename Reactor> class io_timeout_signal {
public:
  explicit io_timeout_signal(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)), signal_(r) {
    // The handlers reach this signal through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an io_timeout_signal does not move (it is neither copyable nor movable), and its timer and slot "
                  "die with it, so their handlers never run on a dead signal") {
      const detail::pinned_self<io_timeout_signal> self(this);
      timer_.on_expiry([self]() noexcept {
        self->expired_.store(true, std::memory_order_release);
        (void)self->signal_.emit();
      });
      outer_slot_.on_cancel([self]() noexcept { (void)self->signal_.emit(); });
    }
  }
  io_timeout_signal(const io_timeout_signal &) = delete;
  io_timeout_signal &operator=(const io_timeout_signal &) = delete;
  io_timeout_signal(io_timeout_signal &&) = delete;
  io_timeout_signal &operator=(io_timeout_signal &&) = delete;
  ~io_timeout_signal() = default;

  /** @brief Emits the signal at @p deadline. Restarting re-arms it: the signal and `expired()` are cleared. */
  void start_at(reloco::instant deadline) const noexcept {
    reset();
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle (the timeout signal's constructor borrows it)") {
      timer_.start_at(*reactor_, deadline);
    }
  }
  /** @brief Emits the signal after @p d. */
  void start_after(duration d) const noexcept {
    reset();
    RELOCO_UNSAFE("the handle's reactor_ was bound from a reference it captures (RELOCO_LIFETIME_CAPTURE_BY_THIS), so "
                  "the reactor outlives the handle (the timeout signal's constructor borrows it)") {
      timer_.start_after(*reactor_, d);
    }
  }
  /** @brief Stops the timer. The signal stays as it is (emitted if time already ran out). */
  void stop() const noexcept { (void)timer_.cancel(); }

  /** @brief Also emits the signal when @p outer is emitted (at once if it already was). */
  void link(const typename Reactor::cancel_signal &outer RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    outer_slot_.connect(outer);
  }
  /** @brief Undoes `link`. */
  void unlink() const noexcept { (void)outer_slot_.disconnect(); }

  /** @brief The signal to pass to operations. */
  [[nodiscard]] const typename Reactor::cancel_signal &signal() const & noexcept RELOCO_LIFETIMEBOUND {
    return signal_;
  }
  const typename Reactor::cancel_signal &signal() const && = delete;

  /** @brief Whether the time ran out (rather than the signal being emitted through `link`). */
  [[nodiscard]] bool expired() const noexcept { return expired_.load(std::memory_order_acquire); }

private:
  void reset() const noexcept {
    (void)timer_.cancel();
    expired_.store(false, std::memory_order_relaxed);
    signal_.reset();
  }

  // Destroyed in reverse: the slot and the timer (which emit signal_) before signal_.
  value_ptr<const Reactor> reactor_;
  mutable std::atomic<bool> expired_{false};
  typename Reactor::cancel_signal signal_;
  typename Reactor::timer timer_{};
  typename Reactor::cancel_slot outer_slot_{};
};

// ---- reactor ----------------------------------------------------------------------------------------------------

/** @brief The event loop (see the file comment). Not copyable or movable: objects refer to it. */
template <typename Platform, typename Threading> class RELOCO_OWNER basic_reactor {
  static_assert(std::is_same_v<Threading, single_threaded> || std::is_same_v<Threading, multi_threaded>,
                "io: the threading policy is single_threaded or multi_threaded");

  static constexpr bool multi = std::is_same_v<Threading, multi_threaded>;
  using sync = typename detail::sync_for<Platform, Threading>::type;
  using mutex_type = typename sync::mutex;
  using condition_type = typename sync::condition;
  using thread_id = typename sync::thread_id;
  using guard = detail::lock_holder<mutex_type>;
  using node = detail::ready_node;

public:
  using platform_type = Platform;
  using threading_type = Threading;
  using watch = io_watch<basic_reactor>;
  using completion = io_completion<basic_reactor>;
  using timer = io_timer<basic_reactor>;
  using poller = io_poller<basic_reactor>;
  using event = io_event<basic_reactor>;
  using event_waiter = io_event_waiter<basic_reactor>;
  using strand = io_strand<basic_reactor>;
  using strand_closer = io_strand_closer<basic_reactor>;
  using cancel_signal = io_cancel_signal<basic_reactor>;
  using cancel_slot = io_cancel_slot<basic_reactor>;
  using timeout_signal = io_timeout_signal<basic_reactor>;
  using work_guard = io_work_guard<basic_reactor>;

  basic_reactor() noexcept = default;
  ~basic_reactor() {
    RELOCO_ASSERT(core_.outstanding() == 0 || !open_, "io: reactor destroyed with objects still armed");
    close();
  }
  basic_reactor(const basic_reactor &) = delete;
  basic_reactor &operator=(const basic_reactor &) = delete;

  /** @brief Sets up the platform's backend (an epoll instance, a kernel wait object). Before any thread runs
   * the reactor. */
  [[nodiscard]] result<void> open() noexcept {
    if (open_) {
      return reloco::unexpected(error::busy);
    }
    RELOCO_FAULT_FAIL(fault::reactor_open, error::too_many_open_files);
    RELOCO_RETURN_IF_ERROR(Platform::open(backend_));
    open_ = true;
    return {};
  }
  /** @brief Tears the backend down. After every thread left the reactor. */
  void close() noexcept {
    if (open_) {
      Platform::close(backend_);
      open_ = false;
    }
  }
  [[nodiscard]] bool is_open() const noexcept { return open_; }

  [[nodiscard]] reloco::instant now() const noexcept { return Platform::now(backend_); }

  /** @brief Tells @p tracer about handlers and waits from now on (`tracer.hpp`); it must outlive the reactor. Before
   * anything is armed, and before any thread runs the reactor. */
  void set_tracer(const reactor_tracer &tracer RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { tracer_ = tracer; }

  // --- running ---

  /** @brief Runs callbacks until `stop` or until nothing is armed, pending, posted or running. @return Callbacks
   * this call ran. */
  [[nodiscard]] result<std::size_t> run() const noexcept { return run_loop(nullopt); }
  /** @brief `run`, returning at @p deadline at the latest, after the callbacks that are ready then. */
  [[nodiscard]] result<std::size_t> run_until(reloco::instant deadline) const noexcept {
    return run_loop(optional<reloco::instant>(deadline));
  }
  [[nodiscard]] result<std::size_t> run_for(duration d) const noexcept { return run_until(now() + d); }
  /** @brief Runs at most one callback, waiting for one if needed. */
  [[nodiscard]] result<std::size_t> run_one() const noexcept { return step(nullopt); }
  /**
   * @brief Runs the callbacks that are ready now, never sleeping: one pass, for a kernel's softirq or idle hook,
   * or for embedding in another loop. What becomes ready during the pass (a level-triggered source still ready, a
   * completion re-posted from its callback, a timer restarted with no delay) waits for the next pass, so `poll`
   * always returns.
   */
  [[nodiscard]] result<std::size_t> poll() const noexcept { return poll_pass(false); }
  /** @brief Runs at most one ready callback, never sleeping. */
  [[nodiscard]] result<std::size_t> poll_one() const noexcept { return poll_pass(true); }

  /** @brief Makes every `run*` return as soon as its running callback does. Any context. */
  void stop() const noexcept {
    stopped_.store(true, std::memory_order_release);
    if (open_) {
      Platform::interrupt(backend_);
    }
  }
  /** @brief A handle that can only `stop()` this reactor, for other threads: Send and Sync under either threading
   * policy, as `stop()` works in any context. It borrows the reactor. */
  [[nodiscard]] io_stopper<basic_reactor> stopper() const & noexcept RELOCO_LIFETIMEBOUND {
    return io_stopper<basic_reactor>(*this);
  }
  /** @brief Clears a `stop`. */
  void restart() const noexcept { stopped_.store(false, std::memory_order_release); }
  [[nodiscard]] bool stopped() const noexcept { return stopped_.load(std::memory_order_acquire); }

  /**
   * @brief The deadline of the earliest pending timer, if any.
   *
   * For a reactor driven from outside rather than by `run`: a kernel that calls `poll` from a task queue or a
   * deferred procedure call arms its own one-shot timer (a FreeBSD callout, a Haiku timer) for this instant after
   * each `poll`, and has it schedule the next one.
   */
  [[nodiscard]] optional<reloco::instant> next_expiry() const noexcept {
    guard g(lock_);
    return next_deadline(nullopt);
  }

  /** @brief Objects armed, pending or posted (and work guards). */
  [[nodiscard]] std::size_t outstanding_work() const noexcept { return core_.outstanding(); }

  /** @brief The platform's backend state. For platform glue. */
  [[nodiscard]] const typename Platform::backend_type &backend() const & noexcept RELOCO_LIFETIMEBOUND {
    return backend_;
  }

private:
  friend watch;
  friend completion;
  friend timer;
  friend poller;
  friend event;
  friend event_waiter;
  friend strand;
  friend cancel_signal;
  friend cancel_slot;
  friend work_guard;

  struct frame : detail::frame_base {
    thread_id thread{};
  };

  using timer_tree = intrusive_rbtree<timer, &timer::hook_, typename timer::key_of>;

  static constexpr bool sync_detach_with_wait = multi && detail::delivers_in_wait<Platform>::value;
  static constexpr bool serialize_control = multi && !detail::concurrent_control<Platform>::value;

  // The C-style hook reactor_core calls: the context is this reactor.
  static void interrupt_thunk(void *ctx) noexcept {
    // reactor_core calls the hook with the context it was given: this reactor, alive while the hook is set

    RELOCO_UNSAFE(
        "ctx is the reactor that registered this thunk with its core_, and the core lives inside that reactor") {
      auto *self = static_cast<basic_reactor *>(ctx);

      if (self->open_) {
        Platform::interrupt(self->backend_);
      }
    }
  }

  template <typename T> [[nodiscard]] T read_locked(const T &field) const noexcept {
    guard g(lock_);
    return field;
  }

  // ---- queues (lock held) ----

  RELOCO_UNSAFE("callers pass a node not linked into any queue")
  void append_local(node &n) const noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any queue") {
      n.prev_ = tail_;
      n.next_ = nullptr;
      n.place_ = node::place::local;
      if (tail_ != nullptr) {
        tail_->next_ = &n;
      } else {
        head_ = &n;
      }
      tail_ = &n;
      ++local_size_;
    }
  }
  RELOCO_UNSAFE("callers pass a node linked into this reactor's local queue")
  void unlink_local(node &n) const noexcept {
    RELOCO_UNSAFE("callers pass a node linked into this reactor's local queue") {
      if (n.prev_ != nullptr) {
        n.prev_->next_ = n.next_;
      } else {
        head_ = n.next_;
      }
      if (n.next_ != nullptr) {
        n.next_->prev_ = n.prev_;
      } else {
        tail_ = n.prev_;
      }
      n.prev_ = nullptr;
      n.next_ = nullptr;
      n.place_ = node::place::none;
      --local_size_;
    }
  }
  // Readiness that remove_node() took off the incoming stack while looking for its node: held back until the next
  // drain_incoming(), so that what became ready during a poll() pass still waits for the next pass.
  RELOCO_UNSAFE("callers pass a node not linked into any queue")
  void append_held(node &n) const noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any queue") {
      n.prev_ = held_tail_;
      n.next_ = nullptr;
      n.place_ = node::place::held;
      if (held_tail_ != nullptr) {
        held_tail_->next_ = &n;
      } else {
        held_head_ = &n;
      }
      held_tail_ = &n;
    }
  }
  RELOCO_UNSAFE("callers pass a node linked into this reactor's held queue") void unlink_held(node &n) const noexcept {
    RELOCO_UNSAFE("callers pass a node linked into this reactor's held queue") {
      if (n.prev_ != nullptr) {
        n.prev_->next_ = n.next_;
      } else {
        held_head_ = n.next_;
      }
      if (n.next_ != nullptr) {
        n.next_->prev_ = n.prev_;
      } else {
        held_tail_ = n.prev_;
      }
      n.prev_ = nullptr;
      n.next_ = nullptr;
      n.place_ = node::place::none;
    }
  }
  RELOCO_UNSAFE("callers pass a node not linked into any queue")
  static void append_strand(const detail::strand_base &s, node &n) noexcept {
    RELOCO_UNSAFE("callers pass a node not linked into any queue") {
      n.prev_ = s.tail_;
      n.next_ = nullptr;
      n.place_ = node::place::strand;
      if (s.tail_ != nullptr) {
        s.tail_->next_ = &n;
      } else {
        s.head_ = &n;
      }
      s.tail_ = &n;
    }
  }
  RELOCO_UNSAFE("callers pass a node linked into s's queue")
  static void unlink_strand(const detail::strand_base &s, node &n) noexcept {
    RELOCO_UNSAFE("callers pass a node linked into s's queue") {
      if (n.prev_ != nullptr) {
        n.prev_->next_ = n.next_;
      } else {
        s.head_ = n.next_;
      }
      if (n.next_ != nullptr) {
        n.next_->prev_ = n.prev_;
      } else {
        s.tail_ = n.prev_;
      }
      n.prev_ = nullptr;
      n.next_ = nullptr;
      n.place_ = node::place::none;
    }
  }

  /** @brief Moves what was pushed so far, oldest first, to the end of the held list. */
  void hold_incoming() const noexcept {
    node *chain = core_.take_incoming();
    while (chain != nullptr) {
      RELOCO_UNSAFE("take_incoming handed over these live nodes, each linked once through incoming_next_; append_held "
                    "needs a node in no queue, which an incoming node is") {
        node *next = chain->incoming_next_;
        chain->incoming_next_ = nullptr;
        append_held(*chain);
        chain = next;
      }
    }
  }

  /** @brief Queues for dispatch, oldest first, the held readiness and then everything pushed since. */
  void drain_incoming() const noexcept {
    hold_incoming();
    while (held_head_ != nullptr) {
      RELOCO_UNSAFE("held_head_ is not null (the loop condition) and points at a live node in the held queue, under "
                    "the reactor's lock") {
        node &n = *held_head_;
        unlink_held(n);
        append_local(n);
      }
    }
  }

  /**
   * @brief Takes @p n out of every queue, including readiness pushed but not yet drained and readiness held back
   * while its callback runs. The caller guarantees that its source no longer reports it. Returns whether it was
   * queued or held.
   */
  RELOCO_UNSAFE("callers pass a node of this reactor") bool remove_node(node &n) const noexcept {
    RELOCO_UNSAFE("callers pass a node of this reactor") {
      hold_incoming(); // not drain_incoming(): during a poll() pass, the pass's queue must not grow
      bool removed = n.deferred_;
      n.deferred_ = false;
      if (n.place_ == node::place::local) {
        unlink_local(n);
        removed = true;
      } else if (n.place_ == node::place::held) {
        unlink_held(n);
        removed = true;
      } else if (n.place_ == node::place::strand) {
        unlink_strand(*n.strand_.to, n);
        removed = true;
      }
      if (removed) {
        // Only now that it is in no queue: a post() from here on queues it afresh.
        n.state_.store(0, std::memory_order_release);
      }
      return removed;
    }
  }

  // ---- tracing ----

  void invoke_traced(node &n) const noexcept {
    RELOCO_UNSAFE("the tracer is what set_tracer() captured, which outlives the reactor; n is the live node that "
                  "dispatch_one runs, and only its address is used after its handler, which may destroy it") {
      const reactor_tracer &to = *tracer_;
      const traced_kind kind = n.ops_->kind;
      const auto object = reinterpret_cast<std::uintptr_t>(std::addressof(n));
      const reloco::instant began = now();
      to.handler_begins(kind, object, began);
      n.ops_->invoke(n);
      const reloco::instant ended = now();
      to.handler_ends(traced_handler{kind, object, ended.duration_since(began)}, ended);
    }
  }
  void trace_wait_begin(const watch &w) const noexcept {
    if (tracer_.has_value()) {
      RELOCO_UNSAFE("only the address is used") {
        tracer_->wait_begins(reinterpret_cast<std::uintptr_t>(std::addressof(static_cast<const node &>(w))),
                             detail::descriptor_of(w.data_, 0), now());
      }
    }
  }
  void trace_wait_end(const watch &w) const noexcept {
    if (tracer_.has_value()) {
      RELOCO_UNSAFE("only the address is used") {
        tracer_->wait_ends(reinterpret_cast<std::uintptr_t>(std::addressof(static_cast<const node &>(w))));
      }
    }
  }

  /** @brief Runs the oldest dispatchable node. Returns whether a callback ran. Lock held on entry and exit. */
  bool dispatch_one(guard &g) const noexcept {
    while (head_ != nullptr) {
      RELOCO_UNSAFE("head_ is not null (the loop condition) and points at a live node in the local queue, under the "
                    "reactor's lock") {
        node &n = *head_;
        unlink_local(n);
        if (n.running_) {
          n.deferred_ = true; // its callback runs on another thread: once it returns
          continue;
        }
        const detail::strand_base *s = n.strand_.to ? &*n.strand_.to : nullptr;
        if (s != nullptr && s->closed_) {
          (void)n.ops_->prepare(n, n.state_.exchange(0, std::memory_order_acq_rel)); // it was taken, but does not run
          continue;
        }
        if (s != nullptr && s->running_ != nullptr) {

          append_strand(*s, n);
          // its strand is busy: once the strand's callback returns
          continue;
        }
        // Clears the queued bit with the pending events: readiness noticed from here on queues it again.
        const std::uint32_t pending = n.state_.exchange(0, std::memory_order_acq_rel);
        if (!n.ops_->prepare(n, pending)) {
          continue;
        }
        n.running_ = true;
        ++running_;
        frame f;
        f.thread = sync::current_thread();
        n.frame_ = &f;
        if (s != nullptr) {
          s->running_ = &f;
        }
        if constexpr (multi) {
          if (head_ != nullptr && idle_ != 0) {
            idle_cv_.notify_one(); // more to do: let another thread take it
          }
        }
        g.unlock();
        if (tracer_.has_value()) {
          invoke_traced(n);
        } else {
          n.ops_->invoke(n); // may destroy n
        }
        g.lock();
        --running_;
        if (!f.destroyed) {
          n.frame_ = nullptr;
          n.running_ = false;
          n.ops_->finish(n);
          if (n.deferred_) {
            n.deferred_ = false;
            append_local(n);
          }
        }
        if (s != nullptr) {

          s->running_ = nullptr;
          if (s->head_ != nullptr) {

            node &next = *s->head_;
            unlink_strand(*s, next);
            append_local(next);
          }
        }
        if constexpr (multi) {
          if (waiters_ != 0) {
            done_cv_.notify_all();
          }
        }
        return true;
      }
    }
    return false;
  }

  // ---- object lifetime (lock held) ----

  /** @brief If @p n's callback is running: from the destructor inside that very callback, mark the frame so
   * the dispatcher leaves @p n alone; from another thread, wait for the callback to return. */
  RELOCO_UNSAFE("callers pass a node of this reactor") void settle(guard &, node &n, bool destroying) const noexcept {
    RELOCO_UNSAFE("callers pass a node of this reactor") {
      if (!n.running_) {
        return;
      }
      // a node with a frame belongs to a running dispatch whose frame object outlives it

      auto &f = static_cast<frame &>(*n.frame_);

      if (f.thread == sync::current_thread()) {
        if (destroying) {
          f.destroyed = true;
        }
        return;
      }
      if (destroying) {
        ++waiters_;
        while (n.running_) {
          done_cv_.wait(lock_, nullopt);
        }
        --waiters_;
      }
    }
  }

  /**
   * @brief For a platform whose watch table may not change during a wait (poll, select): gets every thread out of
   * `wait` and keeps it out until the scope ends. While a scope is open no thread enters `wait` (they idle
   * instead): otherwise the waiting thread, woken, would go straight back in and the scope would never open.
   */
  class RELOCO_POINTER control_scope {
  public:
    control_scope(const basic_reactor &r RELOCO_LIFETIMEBOUND, guard &) noexcept : r_(std::addressof(r)) {
      if constexpr (serialize_control) {
        RELOCO_UNSAFE("r_ comes from the reactor reference the scope borrows (RELOCO_LIFETIMEBOUND); the guard "
                      "parameter proves the caller holds the lock these counters need") {
          ++r_->control_pending_;
          if (r_->polling_) {

            ++r_->waiters_;
            while (r_->polling_) {

              Platform::interrupt(r_->backend_);
              r_->done_cv_.wait(r_->lock_, nullopt);
            }
            --r_->waiters_;
          }
        }
      }
    }
    ~control_scope() {
      if constexpr (serialize_control) {
        RELOCO_UNSAFE(
            "r_ comes from the reactor reference the scope borrows, and the scope still holds the lock it was given") {
          if (--r_->control_pending_ == 0 && r_->idle_ != 0) {
            r_->idle_cv_.notify_one(); // someone waits in the platform again
          }
        }
      }
    }
    control_scope(const control_scope &) = delete;
    control_scope &operator=(const control_scope &) = delete;

  private:
    value_ptr<const basic_reactor> r_;
  };

  /** @brief After `detach`, for a platform that delivers from inside `wait`: let a wait in progress, which may
   * hold readiness for the detached watch, finish delivering it. */
  void await_wait_cycle(guard &) const noexcept {
    if constexpr (sync_detach_with_wait) {
      if (polling_) {
        const std::uint64_t cycle = wait_cycle_;
        ++waiters_;
        Platform::interrupt(backend_);
        while (polling_ && wait_cycle_ == cycle) {
          done_cv_.wait(lock_, nullopt);
        }
        --waiters_;
      }
    }
  }

  /** @brief `Platform::attach`, which a test may let fail. */
  result<void> attach_watch(watch &w, typename Platform::source_type source, interest what,
                            trigger how) const noexcept {
    RELOCO_FAULT_FAIL(fault::reactor_watch, error::resource_exhausted);
    return Platform::attach(backend_, w, source, what, how);
  }

  result<void> arm_watch(watch &w, typename Platform::source_type source, interest what, trigger how) const noexcept {
    guard g(lock_);
    if (w.attached_) {
      return reloco::unexpected(error::busy);
    }
    if (!w.handler_) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("strand_ was set from a strand reference the watch captures (set_strand), so it is alive, and every "
                  "strand is an io_strand of this reactor type") {
      RELOCO_ASSERT(!w.strand_.to || static_cast<const strand &>(*w.strand_.to).reactor_.get() == this,
                    "io: strand of another reactor");
    }
    RELOCO_ASSERT(!w.reactor_ || w.reactor_.get() == this, "io: watch armed on another reactor");
    control_scope scope(*this, g); // may let go of the lock
    if (w.attached_) {
      return reloco::unexpected(error::busy);
    }
    ++w.arms_;
    w.reactor_ = this;
    w.core_ = std::addressof(core_);
    w.interest_ = what;
    w.trigger_ = how;
    w.attached_ = true;
    w.armed_ = true;
    core_.add_work();
    if (auto r = attach_watch(w, source, what, how); !r) {
      RELOCO_UNSAFE("w is a watch of this reactor (bound just above), so remove_node may take it out of the queues") {
        (void)remove_node(w);
      }
      w.attached_ = false;
      w.armed_ = false;
      core_.remove_work();
      return r;
    }
    trace_wait_begin(w);
    return {};
  }

  result<void> rearm_watch(watch &w, interest what, const optional<trigger> &how) const noexcept {
    guard g(lock_);
    if (!w.attached_) {
      return reloco::unexpected(error::invalid_state);
    }
    control_scope scope(*this, g); // may let go of the lock
    if (!w.attached_) {
      return reloco::unexpected(error::invalid_state); // cancelled meanwhile
    }
    w.interest_ = what;
    if (how.has_value()) {
      w.trigger_ = *how;
    }
    if (!w.armed_) {
      w.armed_ = true;
      core_.add_work();
      trace_wait_begin(w);
    }
    RELOCO_FAULT_FAIL(fault::reactor_watch, error::resource_exhausted);
    return Platform::modify(backend_, w, what, w.trigger_);
  }

  bool cancel_watch_locked(guard &g, watch &w) const noexcept {
    if (!w.attached_) {
      return false;
    }
    // Both waits below let go of the lock. Another thread may then cancel the watch too, and even arm it again.
    const std::uint32_t arm = w.arms_;
    control_scope scope(*this, g);
    if (!w.attached_ || w.arms_ != arm) {
      return false;
    }
    Platform::detach(backend_, w); // synchronous: no notify() after this
    await_wait_cycle(g);           // nor a deliver() from a wait already in progress
    if (!w.attached_ || w.arms_ != arm) {
      return false;
    }
    RELOCO_UNSAFE("w is a watch of this reactor (its reactor_ is this), under the lock") { (void)remove_node(w); }
    const bool was_armed = w.armed_;
    if (w.armed_) {
      core_.remove_work();
      trace_wait_end(w);
    }
    w.armed_ = false;
    w.attached_ = false;
    return was_armed;
  }
  bool cancel_watch(watch &w) const noexcept {
    guard g(lock_);
    return cancel_watch_locked(g, w);
  }
  void destroy_watch(watch &w) const noexcept {
    guard g(lock_);
    (void)cancel_watch_locked(g, w);
    RELOCO_UNSAFE("w is a watch of this reactor (its destructor calls this through its reactor_), under the lock") {
      settle(g, w, true);
    }
  }

  bool cancel_completion(completion &c) const noexcept {
    guard g(lock_);
    RELOCO_UNSAFE("c is a completion of this reactor (its reactor_ is this), under the lock") {
      if (remove_node(c)) {
        core_.remove_work();
        return true;
      }
    }
    return false;
  }
  void destroy_completion(completion &c) const noexcept {
    guard g(lock_);
    RELOCO_UNSAFE(
        "c is a completion of this reactor (its destructor calls this through its reactor_), under the lock") {
      if (remove_node(c)) {
        core_.remove_work();
      }
      settle(g, c, true);
    }
  }

  void insert_timer(timer &t) const noexcept {
    t.sequence_ = timer_sequence_++;
    const auto inserted = timers_.try_insert(t);
    RELOCO_ASSERT(inserted.has_value(), "io: timer keys are unique");
    (void)inserted;
  }

  bool cancel_timer_locked(timer &t) const noexcept {
    bool was = false;
    if (t.pending_) {
      RELOCO_UNSAFE("t is pending, so it is linked into timers_, which remove requires") { timers_.remove(t); }
      t.pending_ = false;
      core_.remove_work();
      was = true;
    }
    RELOCO_UNSAFE("t is a timer of this reactor (its reactor_ is this), under the lock") {
      if (remove_node(t)) { // an expiry queued, not yet run
        t.queued_overruns_ = 0;
        was = true;
      }
    }
    return was;
  }
  void start_timer(timer &t, reloco::instant deadline, duration period) const noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(t.handler_), "io: timer started without a callback");
    guard g(lock_);
    RELOCO_ASSERT(!t.reactor_ || t.reactor_.get() == this, "io: timer started on another reactor");
    (void)cancel_timer_locked(t);
    t.reactor_ = this;
    t.deadline_ = deadline;
    t.period_ = period;
    t.pending_ = true;
    core_.add_work();
    insert_timer(t);
    if (polling_ && &*timers_.begin() == &t) {
      Platform::interrupt(backend_); // the thread in wait() sleeps until a later deadline
    }
  }
  bool cancel_timer(timer &t) const noexcept {
    guard g(lock_);
    return cancel_timer_locked(t);
  }
  void destroy_timer(timer &t) const noexcept {
    guard g(lock_);
    (void)cancel_timer_locked(t);
    RELOCO_UNSAFE("t is a timer of this reactor (its destructor calls this through its reactor_), under the lock") {
      settle(g, t, true);
    }
  }

  // ---- pollers ----

  void start_poller(poller &p) const noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(p.handler_), "io: poller started without a callback");
    guard g(lock_);
    RELOCO_ASSERT(!p.reactor_ || p.reactor_.get() == this, "io: poller started on another reactor");
    p.reactor_ = this;
    if (p.armed_) {
      return;
    }
    p.armed_ = true;
    core_.add_work();
    if (!p.running_ && !p.queued_or_held()) {
      p.state_.fetch_or(node::queued_bit, std::memory_order_acq_rel);
      RELOCO_UNSAFE("p is neither queued nor held nor running, so it is in no queue") { append_local(p); }
    }
    round_due_ = true;
    wake_everyone(); // a wait in progress would sleep through the poller's rounds
    if constexpr (!multi) {
      if (polling_) {
        Platform::interrupt(backend_);
      }
    }
  }
  bool stop_poller(poller &p) const noexcept {
    guard g(lock_);
    return stop_poller_locked(p);
  }
  bool stop_poller_locked(poller &p) const noexcept {
    if (!p.armed_) {
      return false;
    }
    p.armed_ = false;
    RELOCO_UNSAFE("p is a poller of this reactor (its reactor_ is this), under the lock") { (void)remove_node(p); }
    core_.remove_work();
    return true;
  }
  void destroy_poller(poller &p) const noexcept {
    guard g(lock_);
    (void)stop_poller_locked(p);
    RELOCO_UNSAFE("p is a poller of this reactor (its destructor calls this through its reactor_), under the lock") {
      settle(g, p, true);
    }
  }
  /** @brief Lock held, after an armed poller's callback returned: to the end of the queue, for the next round. */
  void requeue_poller(poller &p) const noexcept {
    if (p.queued_or_held()) {
      return;
    }
    p.state_.fetch_or(node::queued_bit, std::memory_order_acq_rel);
    RELOCO_UNSAFE("p's callback has returned and it is neither queued nor held, so it is in no queue") {
      append_local(p);
    }
    round_due_ = true;
  }
  /** @brief Lock held: once per poller round, lets the platform collect readiness without sleeping (a poller is
   * always queued, so the loop would otherwise never reach the platform's wait). */
  [[nodiscard]] result<void> collect_for_pollers(guard &g) const noexcept {
    if (!round_due_ || polling_ || control_pending_ != 0) {
      return {};
    }
    round_due_ = false;
    RELOCO_RETURN_IF_ERROR(platform_wait(g, optional<reloco::instant>(now())));
    drain_incoming();
    collect_due_timers(now());
    return {};
  }

  // ---- events ----

  void wait_event(const event &ev RELOCO_LIFETIME_CAPTURE_BY(w), event_waiter &w) const noexcept {
    bool now_set = false;
    {
      guard g(lock_);
      (void)unlink_waiter_if_linked(w); // linked by a wait on another thread since the caller's cancel
      now_set = ev.set_;
      if (!now_set) {
        w.event_ = &ev;
        w.prev_ = ev.last_;
        w.next_ = nullptr;
        RELOCO_UNSAFE("ev.last_ is null or a live waiter linked into ev, under the lock") {
          if (ev.last_ != nullptr) {
            ev.last_->next_ = &w;
          } else {
            ev.first_ = &w;
          }
        }
        ev.last_ = &w;
        core_.add_work(); // a waiter keeps run() going until it is woken or cancelled
      }
    }
    if (now_set) {
      (void)w.done_.post();
    }
  }
  /** @brief Lock held: takes @p w out of @p ev's list. */
  void unlink_waiter_locked(const event &ev, event_waiter &w) const noexcept {
    RELOCO_UNSAFE("w is linked into ev, so its neighbours are live waiters of ev, under the lock") {
      if (w.prev_ != nullptr) {
        w.prev_->next_ = w.next_;
      } else {
        ev.first_ = w.next_;
      }
      if (w.next_ != nullptr) {
        w.next_->prev_ = w.prev_;
      } else {
        ev.last_ = w.prev_;
      }
    }
    w.prev_ = nullptr;
    w.next_ = nullptr;
    w.event_ = nullptr;
    core_.remove_work();
  }
  bool unlink_event_waiter(event_waiter &w) const noexcept {
    guard g(lock_);
    return unlink_waiter_if_linked(w);
  }
  /** @brief Lock held: ends @p w's wait, if it has not been woken or cancelled meanwhile. */
  bool unlink_waiter_if_linked(event_waiter &w) const noexcept {
    if (w.event_ == nullptr) {
      return false;
    }
    RELOCO_UNSAFE("a linked waiter's event is live (an event unlinks its waiters under the lock before it dies)") {
      unlink_waiter_locked(*w.event_, w);
    }
    return true;
  }
  void set_event(const event &ev) const noexcept {
    guard g(lock_);
    ev.set_ = true;
    // Posted under the lock, so a waiter cancelled or destroyed on another thread is either still linked (and
    // posted here) or already gone from the list. post() itself takes no lock.
    while (ev.first_ != nullptr) {
      RELOCO_UNSAFE("ev.first_ is a live waiter linked into ev, under the lock") {
        event_waiter &w = *ev.first_;
        unlink_waiter_locked(ev, w);
        (void)w.done_.post();
      }
    }
  }
  void reset_event(const event &ev) const noexcept {
    guard g(lock_);
    ev.set_ = false;
  }
  void drop_event_waiters(const event &ev) const noexcept {
    guard g(lock_);
    while (ev.first_ != nullptr) {
      RELOCO_UNSAFE("ev.first_ is a live waiter linked into ev, under the lock") {
        unlink_waiter_locked(ev, *ev.first_);
      }
    }
  }

  // ---- cancellation (lock held where noted) ----

  /** @brief Lock held: queues every slot connected to @p sig that is not queued already. */
  void fan_out(cancel_signal &sig) const noexcept {
    RELOCO_UNSAFE("the signal's slots are live: a slot unlinks itself under the lock before it dies; first_ and "
                  "slot_next_ change only under the lock") {
      for (cancel_slot *s = sig.first_; s != nullptr; s = s->slot_next_) {

        if (queue_slot(*s)) {
          ++fanned_out_; // part of the emit being dispatched: poll() runs them in the same pass
        }
      }
    }
  }
  bool queue_slot(cancel_slot &s) const noexcept {
    const std::uint32_t old = s.state_.fetch_or(node::queued_bit, std::memory_order_acq_rel);
    if ((old & node::queued_bit) == 0) {
      RELOCO_UNSAFE(
          "the queued bit was clear before this fetch_or set it, so s is in no queue and append_local may link it") {
        append_local(s);
      }
      return true;
    }
    return false;
  }
  void unlink_slot(cancel_slot &s) const noexcept {
    RELOCO_UNSAFE("s is connected, so signal_ points at the live signal it is linked into; the links change only under "
                  "the lock") {
      cancel_signal &sig = *s.signal_;
      if (s.slot_prev_ != nullptr) {
        s.slot_prev_->slot_next_ = s.slot_next_;
      } else {
        sig.first_ = s.slot_next_;
      }
      if (s.slot_next_ != nullptr) {
        s.slot_next_->slot_prev_ = s.slot_prev_;
      }
      s.slot_prev_ = nullptr;
      s.slot_next_ = nullptr;
      s.connected_ = false;
    }
  }
  bool disconnect_slot_locked(cancel_slot &s) const noexcept {
    if (!s.connected_) {
      return false;
    }
    unlink_slot(s);
    RELOCO_UNSAFE("s is a slot of this reactor (its reactor_ is this), under the lock") { return remove_node(s); }
  }
  void connect_slot(cancel_slot &s, cancel_signal &sig) const noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(s.handler_), "io: cancel_slot connected without a callback");
    guard g(lock_);
    RELOCO_ASSERT(!s.reactor_ || s.reactor_.get() == this, "io: slot of another reactor");
    s.reactor_ = this;
    (void)disconnect_slot_locked(s);
    s.signal_ = &sig;
    s.slot_prev_ = nullptr;
    s.slot_next_ = sig.first_;
    if (sig.first_ != nullptr) {
      RELOCO_UNSAFE(
          "first_ is not null (checked above) and points at a live connected slot; links change only under the lock") {
        sig.first_->slot_prev_ = &s;
      }
    }
    sig.first_ = &s;
    s.connected_ = true;
    if (sig.emitted()) {
      (void)queue_slot(s); // already cancelled: run soon
      if constexpr (multi) {
        if (idle_ != 0) {
          idle_cv_.notify_one();
        }
      }
      if (polling_) {
        Platform::interrupt(backend_);
      }
    }
  }

  bool disconnect_slot(cancel_slot &s) const noexcept {
    guard g(lock_);
    return disconnect_slot_locked(s);
  }
  void destroy_slot(cancel_slot &s) const noexcept {
    guard g(lock_);
    (void)disconnect_slot_locked(s);
    RELOCO_UNSAFE("s is a slot of this reactor (its destructor calls this through its reactor_), under the lock") {
      settle(g, s, true);
    }
  }
  void reset_signal(cancel_signal &sig) const noexcept {
    guard g(lock_);
    RELOCO_UNSAFE("sig is a signal of this reactor (its reactor_ is this), under the lock") { (void)remove_node(sig); }
    sig.emitted_.store(false, std::memory_order_release);
  }
  void destroy_signal(cancel_signal &sig) const noexcept {
    guard g(lock_);
    RELOCO_ASSERT(sig.first_ == nullptr, "io: cancel_signal destroyed with slots connected");
    RELOCO_UNSAFE("sig is a signal of this reactor (its destructor calls this through its reactor_), under the lock") {
      (void)remove_node(sig);
    }
  }

  void close_strand(const strand &s) const noexcept {
    guard g(lock_);
    s.closed_ = true;
    await_strand(g, s);
  }
  /** @brief Waits for the callback that runs on @p s, unless it is the caller. */
  void await_strand(guard &, const strand &s) const noexcept {
    RELOCO_UNSAFE("running_ is the record of a callback in progress, on the stack of the thread that runs it, which "
                  "clears it under the lock") {
      if (s.running_ == nullptr || static_cast<const frame &>(*s.running_).thread == sync::current_thread()) {
        return;
      }
    }
    ++waiters_;
    while (s.running_ != nullptr) {
      done_cv_.wait(lock_, nullopt);
    }
    --waiters_;
  }
  void destroy_strand(strand &s) const noexcept {
    guard g(lock_);
    RELOCO_ASSERT(s.running_ == nullptr && s.head_ == nullptr, "io: strand destroyed while its objects are in use");
    (void)s;
  }

  /** @brief Queues due timers (started before @p sequence_limit) as ready nodes. */
  void collect_due_timers(reloco::instant at, std::uint64_t sequence_limit = ~std::uint64_t{0}) const noexcept {
    while (!timers_.empty()) {
      timer &t = *timers_.begin();
      if (at < t.deadline_ || t.sequence_ >= sequence_limit) {
        return;
      }
      RELOCO_UNSAFE("t is the earliest timer in timers_, so it is linked there, which remove requires") {
        timers_.remove(t);
      }
      std::uint64_t late = 0;
      if (!t.period_.is_zero()) {
        // Periodic: the next deadline after `at`, counted from the last one; the passed ones are overruns.
        late = (at - t.deadline_).as_nanos() / t.period_.as_nanos();
        t.deadline_ = t.deadline_ + duration::from_nanos(t.period_.as_nanos() * (late + 1U));
        insert_timer(t);
      } else {
        t.pending_ = false;
        core_.remove_work();
      }
      const std::uint32_t old = t.state_.fetch_or(node::queued_bit, std::memory_order_acq_rel);
      if ((old & node::queued_bit) != 0) {
        t.queued_overruns_ += late + 1U; // the previous expiry has not run yet: this one joins it
      } else {
        t.queued_overruns_ = late;
        RELOCO_UNSAFE(
            "the queued bit was clear before this fetch_or set it, so t is in no queue and append_local may link it") {
          append_local(t);
        }
      }
    }
  }

  [[nodiscard]] optional<reloco::instant> next_deadline(const optional<reloco::instant> &limit) const noexcept {
    if (timers_.empty()) {
      return optional<reloco::instant>(limit);
    }
    const reloco::instant first = timers_.begin()->deadline_;
    if (limit.has_value() && *limit < first) {
      return optional<reloco::instant>(limit);
    }
    return optional<reloco::instant>(first);
  }

  [[nodiscard]] bool out_of_work() const noexcept {
    return core_.outstanding() == 0 && running_ == 0 && head_ == nullptr && held_head_ == nullptr &&
           !core_.has_incoming();
  }

  /** @brief Everyone re-checks: idle threads wake, a sleeping wait() returns. */
  void wake_everyone() const noexcept {
    if constexpr (multi) {
      if (idle_ != 0) {
        idle_cv_.notify_all();
      }
      if (polling_) {
        Platform::interrupt(backend_);
      }
    }
  }

  /** @brief `Platform::wait`, which a test may let fail. */
  result<void> wait_for_events(const optional<reloco::instant> &deadline) const noexcept {
    RELOCO_FAULT_FAIL(fault::reactor_wait, error::io_error);
    return Platform::wait(backend_, deadline);
  }

  /** @brief Sleeps in the platform with the lock released; this thread is the one in `wait`. */
  [[nodiscard]] result<void> platform_wait(guard &g, const optional<reloco::instant> &deadline) const noexcept {
    polling_ = true;
    g.unlock();
    auto r = wait_for_events(deadline);
    g.lock();
    polling_ = false;
    ++wait_cycle_;
    if constexpr (multi) {
      if (waiters_ != 0) {
        done_cv_.notify_all();
      }
      if (idle_ != 0) {
        idle_cv_.notify_one(); // someone else takes over waiting while this thread dispatches
      }
    }
    return r;
  }

  /** @brief One callback, or none: dispatches what is ready, else waits (in the platform, or for the thread in
   * the platform). */
  [[nodiscard]] result<std::size_t> step(const optional<reloco::instant> &limit) const noexcept {
    guard g(lock_);
    if (!open_) {
      return reloco::unexpected(error::not_initialized);
    }
    for (;;) {
      if (stopped()) {
        wake_everyone();
        return std::size_t{0};
      }
      drain_incoming();
      const reloco::instant at = now();
      collect_due_timers(at);
      RELOCO_RETURN_IF_ERROR(collect_for_pollers(g));
      if (dispatch_one(g)) {
        return std::size_t{1};
      }
      if (limit.has_value() && !(at < *limit)) {
        return std::size_t{0};
      }
      if (out_of_work()) {
        wake_everyone();
        return std::size_t{0};
      }
      if (!polling_ && control_pending_ == 0) {
        RELOCO_RETURN_IF_ERROR(platform_wait(g, next_deadline(limit)));
        continue;
      }
      if constexpr (multi) {
        ++idle_;
        idle_cv_.wait(g.held(), limit); // through the guard, which holds lock_
        --idle_;
      }
    }
  }

  [[nodiscard]] result<std::size_t> poll_pass(bool just_one) const noexcept {
    guard g(lock_);
    if (!open_) {
      return reloco::unexpected(error::not_initialized);
    }
    if (stopped()) {
      return std::size_t{0};
    }
    drain_incoming();
    const std::uint64_t sequence_limit = timer_sequence_;
    reloco::instant at = now();
    collect_due_timers(at, sequence_limit);
    if (head_ == nullptr && !polling_ && control_pending_ == 0) {
      // Let a platform that collects readiness in wait() (epoll, kevent, poll) do so, without sleeping.
      RELOCO_RETURN_IF_ERROR(platform_wait(g, optional<reloco::instant>(at)));
      drain_incoming();
      at = now();
      collect_due_timers(at, sequence_limit);
    }
    std::size_t total = 0;
    // Only what is ready now: nodes queued and timers started during the pass wait for the next one.
    fanned_out_ = 0;
    for (std::size_t budget = local_size_; budget != 0 && head_ != nullptr && !stopped(); --budget) {
      const bool ran = dispatch_one(g);
      budget += fanned_out_; // slots queued by a signal in this pass belong to it
      fanned_out_ = 0;
      if (ran) {
        ++total;
        if (just_one) {
          break;
        }
      }
    }
    return total;
  }

  [[nodiscard]] result<std::size_t> run_loop(const optional<reloco::instant> &limit) const noexcept {
    std::size_t total = 0;
    for (;;) {
      auto n = step(limit);
      if (!n) {
        return n;
      }
      if (*n == 0) {
        return total;
      }
      total += *n;
      if (limit.has_value() && !(now() < *limit)) {
        // Callbacks that always have more to do would go on for ever: only what is ready now.
        const auto last = poll_pass(false);
        return last ? result<std::size_t>(total + *last) : last;
      }
    }
  }

  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable typename Platform::backend_type backend_{};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable detail::reactor_core core_{&basic_reactor::interrupt_thunk, this};
  RELOCO_UNSAFE(
      "the reactor's lock or condition: its own operations synchronize, and every const member function uses it")
  mutable mutex_type lock_{};
  RELOCO_UNSAFE(
      "the reactor's lock or condition: its own operations synchronize, and every const member function uses it")
  mutable condition_type idle_cv_{}; // threads with nothing to do while another is in the platform's wait
  RELOCO_UNSAFE(
      "the reactor's lock or condition: its own operations synchronize, and every const member function uses it")
  mutable condition_type done_cv_{}; // a callback returned, or a wait ended: for settle() and quiescing
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable timer_tree timers_;

  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable node *head_{nullptr};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable node *tail_{nullptr};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable node *held_head_{nullptr}; // see append_held()
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable node *held_tail_{nullptr};

  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::size_t local_size_{0};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::size_t fanned_out_{0}; // slots a signal queued during the current poll() pass
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::size_t running_{0}; // callbacks running now
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::size_t idle_{0}; // threads waiting on idle_cv_
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::size_t waiters_{0}; // threads waiting on done_cv_
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::size_t control_pending_{0}; // control_scope objects open: nobody enters Platform::wait
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::uint64_t timer_sequence_{0};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable std::uint64_t wait_cycle_{0};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool round_due_{false}; // a poller round began: let the platform collect readiness before it runs
  mutable std::atomic<bool> stopped_{false};
  RELOCO_UNSAFE("the reactor's state: changed only under the reactor's lock (a no-op lock on a single-threaded "
                "reactor, which runs on one thread)")
  mutable bool polling_{false}; // a thread is in Platform::wait
  bool open_{false};
  optional<const reactor_tracer &> tracer_{}; // set before the reactor runs
};

/** @brief Stops a reactor from any thread (see `basic_reactor::stopper()`). */
/** @brief Keeps `run` from returning for lack of work while it exists (work that will be posted later). The
 * reactor's `work_guard`. */
template <typename Reactor> class RELOCO_POINTER io_work_guard {
public:
  explicit io_work_guard(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)) {
    RELOCO_UNSAFE(
        "reactor_ comes from the reference the guard borrows (RELOCO_LIFETIMEBOUND); the work count is atomic") {
      reactor_->core_.add_work();
    }
  }
  ~io_work_guard() { reset(); }
  io_work_guard(const io_work_guard &) = delete;
  io_work_guard &operator=(const io_work_guard &) = delete;
  void reset() noexcept {
    if (reactor_) {
      RELOCO_UNSAFE(
          "reactor_ was bound from the reference the guard borrows, and reset runs once (it clears reactor_)") {
        reactor_->core_.remove_work();
        reactor_->core_.interrupt();
      } // a run() waiting only because of this guard re-checks
      reactor_ = nullptr;
    }
  }

private:
  value_ptr<const Reactor> reactor_;
};

template <typename Reactor> class RELOCO_POINTER io_stopper {
public:
  /** @brief Makes every `run*` of the reactor return (see `basic_reactor::stop()`). */
  void stop() const noexcept {
    RELOCO_UNSAFE("reactor_ is the reactor stopper() borrowed, which outlives this handle") { reactor_->stop(); }
  }

private:
  friend Reactor;
  explicit io_stopper(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(&r) {}
  const Reactor *reactor_;
};

} // namespace reloco::io

namespace reloco {

/** @brief A multi-threaded reactor and its objects are shared between the threads that run it; a single-threaded
 * one stays on its thread (neither Send nor Sync). */
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::basic_reactor<Platform, io::multi_threaded>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::basic_reactor<Platform, io::multi_threaded>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_watch<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_watch<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_timer<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_timer<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_completion<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_completion<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename T>
struct RELOCO_UNSAFE("only the pinned object's own handlers hold it, and they use the object where it is Send")
    is_send<io::detail::pinned_self<T>> : is_send<T> {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_event<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_event<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_event_waiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_event_waiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_strand<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_strand<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_cancel_signal<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_cancel_signal<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_cancel_slot<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_cancel_slot<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_send<io::io_timeout_signal<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor changes its state and its objects' only under its lock, and runs each "
    "callback one invocation at a time; the handlers are Send, as every entry point that sets one requires")
    is_sync<io::io_timeout_signal<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

template <typename Reactor>
struct RELOCO_UNSAFE("it only posts, and post() is lock-free and documented safe in any context")
    is_send<io::io_poster<Reactor>> : std::true_type {};
template <typename Reactor>
struct RELOCO_UNSAFE("it only posts, and post() is lock-free and documented safe in any context")
    is_sync<io::io_poster<Reactor>> : std::true_type {};

template <typename Reactor>
struct RELOCO_UNSAFE(
    "it only stops the reactor, which stop() does with an atomic store and an interrupt, in any context")
    is_send<io::io_stopper<Reactor>> : std::true_type {};
template <typename Reactor>
struct RELOCO_UNSAFE(
    "it only stops the reactor, which stop() does with an atomic store and an interrupt, in any context")
    is_sync<io::io_stopper<Reactor>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a guard only adds and removes work, atomically, on a multi-threaded reactor, which is Sync and "
                     "outlives it (the guard borrows it)")
    is_send<io::io_work_guard<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a guard's only const operation is none: shared access reads nothing")
    is_sync<io::io_work_guard<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco
