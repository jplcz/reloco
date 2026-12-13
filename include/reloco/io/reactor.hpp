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
 * source, how the loop sleeps, how it is woken, and what time it is. The core names no file descriptor, system
 * call, thread library or global, so the same reactor runs on `epoll` in a process and on a kernel's own wait
 * queues, with timers and posted work behaving identically.
 *
 * @code
 * struct my_platform {
 *   using source_type = ...;   // what a watch watches: an fd; a kernel wait queue, sleep channel or condition
 *   struct backend_type {...}; // per-reactor state: an epoll fd; a kernel wait object to park on
 *   struct watch_data {...};   // per-watch state embedded in each watch: nothing for epoll; a Linux
 *                              // wait_queue_entry, a FreeBSD knote, a Haiku condition-variable entry
 *
 *   static result<void> open(backend_type &) noexcept;
 *   static void close(backend_type &) noexcept;
 *   static reloco::instant now(backend_type &) noexcept;
 *
 *   // Hook `w` to `source` / change what it asks for / unhook it. A source that is already ready gets reported
 *   // (level semantics): at once with w.notify() or w.deliver(), or by the next wait(), as poll() and epoll do.
 *   // detach is synchronous: once it returns, nothing reports `w` any more (a wake callback in flight on
 *   // another CPU has finished; readiness collected by a wait() has all been delivered).
 *   template <typename Watch> static result<void> attach(backend_type &, Watch &w, source_type, interest, trigger)
 * noexcept; template <typename Watch> static result<void> modify(backend_type &, Watch &w, interest, trigger) noexcept;
 *   template <typename Watch> static void detach(backend_type &, Watch &w) noexcept;
 *   // After a level-triggered watch's callback returned (and the watch is still armed): report the source
 *   // again if it is still ready. Kernel wait queues wake on changes only, so this is what makes `level`
 *   // level; a platform whose kernel already does it (epoll, kqueue) does nothing.
 *   template <typename Watch> static void repoll(backend_type &, Watch &w) noexcept;
 *
 *   // Sleep until interrupt(), readiness, or `deadline` (none: no limit; a time not after now(): do not sleep).
 *   // A platform that collects readiness here (epoll_wait, kevent) reports it with w.deliver().
 *   static result<void> wait(backend_type &, const optional<reloco::instant> &deadline) noexcept;
 *   // Make a sleeping wait() return. Safe from any context post() and notify() are (another thread, an
 *   // interrupt handler).
 *   static void interrupt(backend_type &) noexcept;
 * };
 * @endcode
 *
 * In a kernel, readiness arrives through the kernel's own low-level primitives: the wake function of a Linux
 * `wait_queue_entry`, a FreeBSD knote's event callback or a sleep channel, a Haiku condition-variable entry. That
 * callback calls `watch_base::notify(events)`, which is one atomic OR and a lock-free push, safe with a spinlock
 * held and in interrupt context. `watch_base` is not a template, so a C callback with only a pointer to the
 * watch's `watch_data` can reach it.
 *
 * ## Objects
 *
 * `watch`, `timer` and `completion` (nested in the reactor type: `my_reactor::timer`) are intrusive: the caller
 * owns them (statically, inside its own structures, inside a coroutine frame), the reactor links them and never
 * allocates or frees anything. They cannot be copied or moved. Callbacks are `reloco::inplace_function` with
 * room for `RELOCO_IO_HANDLER_CAPACITY` bytes of captures; a larger callable fails to compile.
 *
 * ## Threads and contexts
 *
 * With the `single_threaded` policy, one context runs the reactor (`run*`, `poll*`) and does everything else
 * too: arming, starting, cancelling, destroying objects. Three things are safe from anywhere, including another
 * thread or an interrupt handler: `watch_base::notify`, `completion::post` and `stop`.
 *
 * ## Lifetime
 *
 * A callback may re-arm, cancel or destroy its own object: the reactor touches nothing after a callback returns.
 * `cancel()` removes an object from the reactor, including readiness already noticed but not yet dispatched, and
 * returns whether a callback was still to come. Destroying an armed object cancels it. Destroying the reactor
 * while anything is still armed is a bug (asserted).
 */

#include "../detail/assert.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../intrusive_rbtree.hpp"
#include "../optional.hpp"
#include "../value_ptr.hpp"
#include "events.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

#ifndef RELOCO_IO_HANDLER_CAPACITY
/** @brief Bytes of captures a reactor callback can hold. */
#define RELOCO_IO_HANDLER_CAPACITY (4 * sizeof(void *))
#endif

namespace reloco::io {

/** @brief Threading policy: one context runs the reactor and manages its objects. */
struct single_threaded {};

template <typename Platform, typename Threading = single_threaded> class basic_reactor;

namespace detail {

class reactor_core;

// The reactor's queues link nodes through raw pointers: the nodes are caller-owned, and every link is made and
// broken by the reactor alone (or, for the lock-free incoming stack, by a single compare-exchange).
RELOCO_BEGIN_UNSAFE_CODE

/** @brief Something the reactor dispatches from its ready queue: a watch or a completion. */
class ready_node {
public:
  /** @brief Runs the node's callback for @p pending; returns whether a callback ran (a disarmed watch drops it). */
  using run_fn = bool (*)(ready_node &, std::uint32_t pending) noexcept;

  /** @brief In the state word: the low 8 bits hold pending `io_events`; this bit says the node is queued. */
  static constexpr std::uint32_t queued_bit = 1U << 8U;

  ready_node(const ready_node &) = delete;
  ready_node &operator=(const ready_node &) = delete;

protected:
  constexpr explicit ready_node(run_fn run) noexcept : run_(run) {}
  ~ready_node() = default;

private:
  friend class reactor_core;

  // NOLINTBEGIN(reloco-pointer-annotation)
  ready_node *incoming_next_{nullptr};
  ready_node *prev_{nullptr};
  ready_node *next_{nullptr};
  // NOLINTEND(reloco-pointer-annotation)
  bool in_local_{false};

protected:
  std::atomic<std::uint32_t> state_{0};
  run_fn run_;
};

/**
 * @brief The non-template part of a reactor: its ready queues, its work count, and how to wake it. Watches and
 * completions reach their reactor through this, so `notify` and `post` need no template.
 */
class reactor_core {
public:
  using interrupt_fn = void (*)(void *ctx) noexcept;

  constexpr reactor_core(interrupt_fn on_interrupt, void *ctx) noexcept : interrupt_(on_interrupt), ctx_(ctx) {}
  reactor_core(const reactor_core &) = delete;
  reactor_core &operator=(const reactor_core &) = delete;

  /** @brief Marks @p node ready with @p bits; queues it if it was not queued. Lock-free; any context. Returns
   * whether it queued the node. */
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
    outstanding_.fetch_sub(1, std::memory_order_relaxed);
  }
  [[nodiscard]] std::size_t outstanding() const noexcept { return outstanding_.load(std::memory_order_acquire); }

  /** @brief Moves everything pushed since the last call onto the local queue, oldest first. Reactor context. */
  void drain_incoming() noexcept {
    ready_node *stack = incoming_.exchange(nullptr, std::memory_order_acquire);
    // The stack is newest first: reverse it into a chain, then append.
    ready_node *chain = nullptr;
    while (stack != nullptr) {
      ready_node *next = stack->incoming_next_;
      stack->incoming_next_ = chain;
      chain = stack;
      stack = next;
    }
    while (chain != nullptr) {
      ready_node *next = chain->incoming_next_;
      chain->incoming_next_ = nullptr;
      chain->prev_ = tail_;
      chain->next_ = nullptr;
      chain->in_local_ = true;
      ++local_size_;
      if (tail_ != nullptr) {
        tail_->next_ = chain;
      } else {
        head_ = chain;
      }
      tail_ = chain;
      chain = next;
    }
  }

  [[nodiscard]] bool has_ready() const noexcept {
    return head_ != nullptr || incoming_.load(std::memory_order_acquire) != nullptr;
  }

  /** @brief Ready nodes on the local queue (drained, not yet dispatched). */
  [[nodiscard]] std::size_t local_size() const noexcept { return local_size_; }

  /** @brief Takes the oldest node off the local queue and runs it. Reactor context; the queue must not be
   * empty. Returns whether a callback ran (a disarmed watch's readiness is dropped). */
  bool run_front() noexcept {
    ready_node *node = head_;
    RELOCO_DEBUG_ASSERT(node != nullptr, "io: run_front on an empty queue");
    unlink(*node);
    // Clears the queued bit together with the pending events: readiness noticed from here on queues it again.
    const std::uint32_t pending = node->state_.exchange(0, std::memory_order_acq_rel);
    return node->run_(*node, pending); // may destroy *node
  }

  /** @brief Runs ready nodes, oldest first, until one runs a callback. Reactor context; false if none did. */
  bool dispatch_one() noexcept {
    while (head_ != nullptr) {
      if (run_front()) {
        return true;
      }
    }
    return false;
  }

  /** @brief Takes @p node out of the queues, including readiness pushed but not yet drained. Reactor context;
   * the caller guarantees nothing marks it ready concurrently. Returns whether it was queued. */
  bool remove(ready_node &node) noexcept {
    drain_incoming();
    const bool queued = node.in_local_;
    if (queued) {
      unlink(node);
    }
    node.state_.store(0, std::memory_order_relaxed);
    return queued;
  }

private:
  void unlink(ready_node &node) noexcept {
    if (node.prev_ != nullptr) {
      node.prev_->next_ = node.next_;
    } else {
      head_ = node.next_;
    }
    if (node.next_ != nullptr) {
      node.next_->prev_ = node.prev_;
    } else {
      tail_ = node.prev_;
    }
    node.prev_ = nullptr;
    node.next_ = nullptr;
    node.in_local_ = false;
    --local_size_;
  }

  // NOLINTBEGIN(reloco-pointer-annotation)
  std::atomic<ready_node *> incoming_{nullptr};
  ready_node *head_{nullptr};
  ready_node *tail_{nullptr};
  // NOLINTEND(reloco-pointer-annotation)
  std::size_t local_size_{0};
  std::atomic<std::size_t> outstanding_{0};
  interrupt_fn interrupt_;
  void *ctx_;
};

RELOCO_END_UNSAFE_CODE

} // namespace detail

/**
 * @brief The part of a watch that platform glue sees: `notify` (from a wake callback, any context) and `deliver`
 * (from inside the platform's `wait`, on the reactor's context). Not a template.
 */
class watch_base : public detail::ready_node {
public:
  /** @brief The source has @p events. Lock-free and safe from any context: another thread, a wake callback
   * running with a spinlock held, an interrupt handler. Wakes the reactor. */
  void notify(io_events events) noexcept {
    if (core_ && core_->mark_ready(*this, events.bits())) {
      core_->interrupt();
    }
  }

  /** @brief `notify` for a platform's `wait`, which runs on the reactor's own context: no wakeup needed. */
  void deliver(io_events events) noexcept {
    if (core_) {
      (void)core_->mark_ready(*this, events.bits());
    }
  }

protected:
  constexpr explicit watch_base(run_fn run) noexcept : ready_node(run) {}
  ~watch_base() = default;

  value_ptr<detail::reactor_core> core_{};
};

// ---- watch ------------------------------------------------------------------------------------------------------

/**
 * @brief Readiness of one source (see the file comment). Armed with `arm`, told through the `on_ready` callback.
 */
template <typename Reactor> class io_watch final : public watch_base {
public:
  using platform_type = typename Reactor::platform_type;
  using source_type = typename platform_type::source_type;
  using handler_type = inplace_function<void(io_events), RELOCO_IO_HANDLER_CAPACITY>;

  io_watch() noexcept : watch_base(&io_watch::run) {}
  ~io_watch() { (void)cancel(); }
  io_watch(io_watch &&) = delete;
  io_watch &operator=(io_watch &&) = delete;

  /** @brief The callback, run with the events that occurred (within the interest, plus `error` and `hangup`). */
  template <typename F> void on_ready(F &&f) noexcept { handler_ = std::forward<F>(f); }

  /**
   * @brief Starts watching @p source for @p what on @p reactor.
   * @return `busy` if already attached, `invalid_argument` without a callback, or the platform's error.
   */
  [[nodiscard]] result<void> arm(Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, source_type source, interest what,
                                 trigger how = trigger::level) noexcept {
    if (reactor_) {
      return reloco::unexpected(error::busy);
    }
    if (!handler_) {
      return reloco::unexpected(error::invalid_argument);
    }
    reactor_ = std::addressof(reactor);
    core_ = std::addressof(reactor.core_);
    interest_ = what;
    trigger_ = how;
    armed_ = true;
    reactor.core_.add_work();
    if (auto r = platform_type::attach(reactor.backend_, *this, source, what, how); !r) {
      reactor.core_.remove_work();
      (void)reactor.core_.remove(*this);
      armed_ = false;
      core_ = nullptr;
      reactor_ = nullptr;
      return r;
    }
    return {};
  }

  /** @brief Changes the interest, or re-enables a oneshot watch after it fired. */
  [[nodiscard]] result<void> rearm(interest what) noexcept { return rearm(what, trigger_); }
  [[nodiscard]] result<void> rearm(interest what, trigger how) noexcept {
    if (!reactor_) {
      return reloco::unexpected(error::invalid_state);
    }
    interest_ = what;
    trigger_ = how;
    if (!armed_) {
      armed_ = true;
      reactor_->core_.add_work();
    }
    return platform_type::modify(reactor_->backend_, *this, what, how);
  }

  /**
   * @brief Stops watching: unhooks the source and drops readiness not yet dispatched. Reactor context.
   * @return Whether the watch was armed (a callback could still have come).
   */
  bool cancel() noexcept {
    if (!reactor_) {
      return false;
    }
    platform_type::detach(reactor_->backend_, *this); // synchronous: no notify() after this
    (void)reactor_->core_.remove(*this);
    if (reactor_->dispatching_.get() == this) {
      reactor_->dispatching_ = nullptr; // cancelled from its own callback: nothing to repoll afterwards
    }
    const bool was_armed = armed_;
    if (armed_) {
      reactor_->core_.remove_work();
    }
    armed_ = false;
    core_ = nullptr;
    reactor_ = nullptr;
    return was_armed;
  }

  /** @brief Attached to a reactor (between `arm` and `cancel`), even if a oneshot fired. */
  [[nodiscard]] bool attached() const noexcept { return static_cast<bool>(reactor_); }
  /** @brief Will run its callback on readiness. */
  [[nodiscard]] bool armed() const noexcept { return armed_; }
  [[nodiscard]] interest wanted() const noexcept { return interest_; }
  [[nodiscard]] trigger how() const noexcept { return trigger_; }

  /** @brief The platform's per-watch state (a kernel wait-queue entry, a knote...). For platform glue. */
  [[nodiscard]] typename platform_type::watch_data &platform_data() noexcept RELOCO_LIFETIMEBOUND { return data_; }

private:
  static bool run(detail::ready_node &node, std::uint32_t pending) noexcept {
    auto &self = static_cast<io_watch &>(node);
    if (!self.armed_) {
      return false; // a oneshot that already fired: readiness waits for rearm
    }
    const io_events events =
        io_events::filter(io_events(static_cast<io_events::bits_type>(pending & 0xFFU)), self.interest_);
    if (events.empty()) {
      return false;
    }
    if (self.trigger_ == trigger::oneshot) {
      self.armed_ = false;
      self.reactor_->core_.remove_work();
    }
    Reactor &reactor = *self.reactor_;
    reactor.dispatching_ = std::addressof(self);
    self.handler_(events); // may cancel or destroy self, which clears `dispatching_`
    if (reactor.dispatching_.get() == std::addressof(self)) {
      reactor.dispatching_ = nullptr;
      if (self.armed_ && self.trigger_ == trigger::level) {
        platform_type::repoll(reactor.backend_, self);
      }
    }
    return true;
  }

  handler_type handler_{};
  value_ptr<Reactor> reactor_{};
  typename platform_type::watch_data data_{};
  interest interest_{};
  trigger trigger_{trigger::level};
  bool armed_{false};
};

// ---- completion -------------------------------------------------------------------------------------------------

/**
 * @brief Work posted to a reactor: `post` queues it from any context, and the reactor runs its callback once.
 * Posting it again before it ran does nothing, so a completion also works as a coalescing "something changed"
 * signal.
 */
template <typename Reactor> class io_completion final : public detail::ready_node {
public:
  using handler_type = inplace_function<void(), RELOCO_IO_HANDLER_CAPACITY>;

  explicit io_completion(Reactor &reactor RELOCO_LIFETIMEBOUND) noexcept
      : ready_node(&io_completion::run), reactor_(std::addressof(reactor)) {}
  ~io_completion() { (void)cancel(); }
  io_completion(io_completion &&) = delete;
  io_completion &operator=(io_completion &&) = delete;

  /** @brief The callback. Set it before the first `post`. */
  template <typename F> void on_run(F &&f) noexcept { handler_ = std::forward<F>(f); }

  /** @brief Queues the completion and wakes the reactor. Lock-free; any context, including interrupt handlers.
   * @return False if it was already queued. */
  bool post() noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(handler_), "io: completion posted without a callback");
    // Count the work before it becomes visible, so the reactor never sees it queued but uncounted.
    reactor_->core_.add_work();
    if (!reactor_->core_.mark_ready(*this, 0)) {
      reactor_->core_.remove_work();
      return false;
    }
    reactor_->core_.interrupt();
    return true;
  }

  /** @brief Takes back a post that has not run yet. Reactor context; a `post` racing with this (or with the
   * destructor) is a bug. @return Whether a post was taken back. */
  bool cancel() noexcept {
    if (reactor_->core_.remove(*this)) {
      reactor_->core_.remove_work();
      return true;
    }
    return false;
  }

private:
  static bool run(detail::ready_node &node, std::uint32_t) noexcept {
    auto &self = static_cast<io_completion &>(node);
    self.reactor_->core_.remove_work();
    self.handler_(); // may destroy or re-post self
    return true;
  }

  handler_type handler_{};
  value_ptr<Reactor> reactor_;
};

// ---- timer ------------------------------------------------------------------------------------------------------

/** @brief A one-shot or periodic timer on a reactor's clock. Reactor context throughout. */
template <typename Reactor> class io_timer {
public:
  using handler_type = inplace_function<void(), RELOCO_IO_HANDLER_CAPACITY>;

  io_timer() noexcept = default;
  ~io_timer() { (void)cancel(); }
  io_timer(const io_timer &) = delete;
  io_timer &operator=(const io_timer &) = delete;

  template <typename F> void on_expiry(F &&f) noexcept { handler_ = std::forward<F>(f); }

  /** @brief Runs the callback once at @p deadline (restarting the timer if it was pending). */
  void start_at(Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, reloco::instant deadline) noexcept {
    start(reactor, deadline, duration());
  }
  /** @brief Runs the callback once, @p delay from now. */
  void start_after(Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, duration delay) noexcept {
    start(reactor, reactor.now() + delay, duration());
  }
  /** @brief Runs the callback every @p period, the first time one period from now. Periods are counted from the
   * previous deadline, not from when the callback ran, so the timer does not drift. */
  void start_periodic(Reactor &reactor RELOCO_LIFETIME_CAPTURE_BY_THIS, duration period) noexcept {
    RELOCO_ASSERT(!period.is_zero(), "io: periodic timer with a zero period");
    start(reactor, reactor.now() + period, period);
  }

  /** @brief Stops the timer. @return Whether it was pending. */
  bool cancel() noexcept {
    if (!reactor_) {
      return false;
    }
    reactor_->timers_.erase(reactor_->timers_.iterator_to(*this));
    reactor_->core_.remove_work();
    reactor_ = nullptr;
    return true;
  }

  [[nodiscard]] bool pending() const noexcept { return static_cast<bool>(reactor_); }
  [[nodiscard]] reloco::instant deadline() const noexcept { return deadline_; }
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

  void start(Reactor &reactor, reloco::instant deadline, duration period) noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(handler_), "io: timer started without a callback");
    (void)cancel();
    reactor_ = std::addressof(reactor);
    deadline_ = deadline;
    period_ = period;
    overruns_ = 0;
    reactor.core_.add_work();
    reactor.insert_timer(*this);
  }

  intrusive_rbtree_hook<io_timer> hook_{};
  handler_type handler_{};
  value_ptr<Reactor> reactor_{};
  reloco::instant deadline_{};
  duration period_{};
  std::uint64_t sequence_{0};
  std::uint64_t overruns_{0};
};

// ---- reactor ----------------------------------------------------------------------------------------------------

/** @brief The event loop (see the file comment). Not copyable or movable: objects refer to it. */
template <typename Platform, typename Threading> class basic_reactor {
  static_assert(std::is_same_v<Threading, single_threaded>, "io: only the single_threaded policy exists so far");

public:
  using platform_type = Platform;
  using watch = io_watch<basic_reactor>;
  using completion = io_completion<basic_reactor>;
  using timer = io_timer<basic_reactor>;

  basic_reactor() noexcept = default;
  ~basic_reactor() {
    RELOCO_ASSERT(core_.outstanding() == 0 || !open_, "io: reactor destroyed with objects still armed");
    close();
  }
  basic_reactor(const basic_reactor &) = delete;
  basic_reactor &operator=(const basic_reactor &) = delete;

  /** @brief Sets up the platform's backend (an epoll instance, a kernel wait object). */
  [[nodiscard]] result<void> open() noexcept {
    if (open_) {
      return reloco::unexpected(error::busy);
    }
    RELOCO_TRY(Platform::open(backend_));
    open_ = true;
    return {};
  }
  void close() noexcept {
    if (open_) {
      Platform::close(backend_);
      open_ = false;
    }
  }
  [[nodiscard]] bool is_open() const noexcept { return open_; }

  [[nodiscard]] reloco::instant now() noexcept { return Platform::now(backend_); }

  // --- running ---

  /** @brief Runs callbacks until `stop` or until nothing is armed, pending or posted. @return Callbacks run. */
  [[nodiscard]] result<std::size_t> run() noexcept { return run_loop(nullopt); }
  /** @brief `run`, returning at @p deadline at the latest. */
  [[nodiscard]] result<std::size_t> run_until(reloco::instant deadline) noexcept {
    return run_loop(optional<reloco::instant>(deadline));
  }
  [[nodiscard]] result<std::size_t> run_for(duration d) noexcept { return run_until(now() + d); }
  /** @brief Runs at most one callback, waiting for one if needed. */
  [[nodiscard]] result<std::size_t> run_one() noexcept { return step(nullopt); }
  /**
   * @brief Runs the callbacks that are ready now, never sleeping: one pass, for a kernel's softirq or idle hook,
   * or for embedding in another loop. What becomes ready during the pass (a level-triggered source still ready, a
   * completion re-posted from its callback, a timer restarted with no delay) waits for the next pass, so `poll`
   * always returns.
   */
  [[nodiscard]] result<std::size_t> poll() noexcept { return poll_pass(false); }
  /** @brief Runs at most one ready callback, never sleeping. */
  [[nodiscard]] result<std::size_t> poll_one() noexcept { return poll_pass(true); }

  /** @brief Makes `run*` return as soon as the running callback does. Any context. */
  void stop() noexcept {
    stopped_.store(true, std::memory_order_release);
    if (open_) {
      Platform::interrupt(backend_);
    }
  }
  /** @brief Clears a `stop`. */
  void restart() noexcept { stopped_.store(false, std::memory_order_release); }
  [[nodiscard]] bool stopped() const noexcept { return stopped_.load(std::memory_order_acquire); }

  /** @brief Keeps `run` from returning for lack of work while it exists (work that will be posted later). */
  class work_guard {
  public:
    explicit work_guard(basic_reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)) {
      reactor_->core_.add_work();
    }
    ~work_guard() { reset(); }
    work_guard(const work_guard &) = delete;
    work_guard &operator=(const work_guard &) = delete;
    void reset() noexcept {
      if (reactor_) {
        reactor_->core_.remove_work();
        reactor_->core_.interrupt(); // a run() waiting only because of this guard re-checks
        reactor_ = nullptr;
      }
    }

  private:
    value_ptr<basic_reactor> reactor_;
  };

  /**
   * @brief The deadline of the earliest pending timer, if any. Reactor context.
   *
   * For a reactor driven from outside rather than by `run`: a kernel that calls `poll` from a task queue or a
   * deferred procedure call arms its own one-shot timer (a FreeBSD callout, a Haiku timer) for this instant after
   * each `poll`, and has it schedule the next one.
   */
  [[nodiscard]] optional<reloco::instant> next_expiry() const noexcept { return next_deadline(nullopt); }

  /** @brief Objects armed, pending or posted (and work guards). */
  [[nodiscard]] std::size_t outstanding_work() const noexcept { return core_.outstanding(); }

  /** @brief The platform's backend state. For platform glue. */
  [[nodiscard]] typename Platform::backend_type &backend() noexcept RELOCO_LIFETIMEBOUND { return backend_; }

private:
  friend watch;
  friend completion;
  friend timer;

  using timer_tree = intrusive_rbtree<timer, &timer::hook_, typename timer::key_of>;

  static void interrupt_thunk(void *ctx) noexcept {
    RELOCO_BEGIN_UNSAFE_CODE
    auto *self = static_cast<basic_reactor *>(ctx);
    RELOCO_END_UNSAFE_CODE
    if (self->open_) {
      Platform::interrupt(self->backend_);
    }
  }

  void insert_timer(timer &t) noexcept {
    t.sequence_ = timer_sequence_++;
    const auto inserted = timers_.try_insert(t);
    RELOCO_ASSERT(inserted.has_value(), "io: timer keys are unique");
    (void)inserted;
  }

  /** @brief Runs the earliest timer if it is due at @p at and was started (or rescheduled) before
   * @p sequence_limit. */
  bool fire_due_timer(reloco::instant at, std::uint64_t sequence_limit = ~std::uint64_t{0}) noexcept {
    if (timers_.empty()) {
      return false;
    }
    timer &t = *timers_.begin();
    if (at < t.deadline_ || t.sequence_ >= sequence_limit) {
      return false;
    }
    timers_.erase(timers_.iterator_to(t));
    if (!t.period_.is_zero()) {
      // Periodic: the next deadline after `at`, counted from the last one; the passed ones are overruns.
      const std::uint64_t late = (at - t.deadline_).as_nanos() / t.period_.as_nanos();
      t.overruns_ = late;
      t.deadline_ = t.deadline_ + duration::from_nanos(t.period_.as_nanos() * (late + 1U));
      insert_timer(t);
    } else {
      t.reactor_ = nullptr;
      core_.remove_work();
    }
    t.handler_(); // may destroy or restart t
    return true;
  }

  [[nodiscard]] optional<reloco::instant> next_deadline(const optional<reloco::instant> &limit) const noexcept {
    if (timers_.empty()) {
      return limit;
    }
    const reloco::instant first = timers_.begin()->deadline_;
    if (limit.has_value() && *limit < first) {
      return limit;
    }
    return optional<reloco::instant>(first);
  }

  /** @brief One callback, or none: ready nodes first, then due timers, then (if allowed) a wait. */
  [[nodiscard]] result<std::size_t> step(const optional<reloco::instant> &limit) noexcept {
    if (!open_) {
      return reloco::unexpected(error::not_initialized);
    }
    for (;;) {
      if (stopped()) {
        return std::size_t{0};
      }
      core_.drain_incoming();
      if (core_.dispatch_one()) {
        return std::size_t{1};
      }
      const reloco::instant at = now();
      if (fire_due_timer(at)) {
        return std::size_t{1};
      }
      if (limit.has_value() && !(at < *limit)) {
        return std::size_t{0};
      }
      if (core_.outstanding() == 0 && !core_.has_ready()) {
        return std::size_t{0}; // out of work
      }
      RELOCO_TRY(Platform::wait(backend_, next_deadline(limit)));
    }
  }

  [[nodiscard]] result<std::size_t> poll_pass(bool just_one) noexcept {
    if (!open_) {
      return reloco::unexpected(error::not_initialized);
    }
    if (stopped()) {
      return std::size_t{0};
    }
    core_.drain_incoming();
    reloco::instant at = now();
    if (core_.local_size() == 0 && !timer_due(at)) {
      // Let a platform that collects readiness in wait() (epoll, kevent, poll) do so, without sleeping.
      RELOCO_TRY(Platform::wait(backend_, optional<reloco::instant>(at)));
      core_.drain_incoming();
      at = now();
    }
    std::size_t total = 0;
    // Only what is ready now: nodes queued and timers started during the pass wait for the next one.
    for (std::size_t budget = core_.local_size(); budget != 0 && core_.local_size() != 0 && !stopped(); --budget) {
      if (core_.run_front()) {
        ++total;
        if (just_one) {
          return total;
        }
      }
    }
    const std::uint64_t sequence_limit = timer_sequence_;
    while (!stopped() && fire_due_timer(at, sequence_limit)) {
      ++total;
      if (just_one) {
        break;
      }
    }
    return total;
  }

  [[nodiscard]] bool timer_due(reloco::instant at) const noexcept {
    return !timers_.empty() && !(at < timers_.begin()->deadline_);
  }

  [[nodiscard]] result<std::size_t> run_loop(const optional<reloco::instant> &limit) noexcept {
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
    }
  }

  typename Platform::backend_type backend_{};
  detail::reactor_core core_{&basic_reactor::interrupt_thunk, this};
  timer_tree timers_;
  /** @brief The watch whose callback is running, until it returns, is cancelled or is destroyed. */
  value_ptr<watch> dispatching_{};
  std::uint64_t timer_sequence_{0};
  std::atomic<bool> stopped_{false};
  bool open_{false};
};

} // namespace reloco::io
