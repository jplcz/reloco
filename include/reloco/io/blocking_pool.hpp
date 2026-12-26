// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file blocking_pool.hpp
 * @brief Runs code that blocks (name lookup, file system calls, long computations) on threads of its own, and gives
 * the result back on the reactor, as tokio's `spawn_blocking`: `blocking_op` with a handler (C++17), `run_blocking` in
 * a coroutine (C++20).
 *
 * @code
 * io::blocking_pool pool;
 * (void)pool.start(4);                                     // 4 threads, for the life of the pool
 *
 * io::blocking_op<reactor, std::uint64_t> op(r, pool);
 * op.start([&path]() noexcept { return file_size(path); }, // on a thread of the pool
 *          [](reloco::result<std::uint64_t> n) noexcept { ... }); // on the reactor
 *
 * auto n = co_await io::run_blocking(r, pool, [&path]() noexcept { return file_size(path); });
 * @endcode
 *
 * The number of threads is fixed. Work waits its turn in a queue linked through the operations themselves, so starting
 * and waiting allocate nothing. The work must be Send and `noexcept`. It returns a value, a `result` or nothing, and
 * the handler gets a `result` of that.
 *
 * Unlike tokio's, the work may borrow from the caller. That is sound because destroying the operation, or the suspended
 * coroutine, takes back work that has not begun and *waits* for work that has. Cancelling only stops work that has not
 * begun, which ends with `operation_canceled`; running work reports its real result. Work that can take long should
 * look at a flag of yours.
 *
 * A pool may serve any number of reactors, and must outlive the operations that use it.
 */

#include "../allocator.hpp"
#include "../condvar.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../guarded_mutex.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../thread.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

class blocking_pool;

namespace detail {

/** @brief One piece of work in a pool's queue. A pinned link: whoever derives from it calls `blocking_pool::retire`
 * in its destructor, which takes it out of the queue or waits until it has run. */
class RELOCO_PIN_LINK blocking_job {
public:
  blocking_job(const blocking_job &) = delete;
  blocking_job &operator=(const blocking_job &) = delete;

protected:
  using run_fn = void (*)(blocking_job &) noexcept;
  explicit blocking_job(run_fn run) noexcept : run_(run) {}
  ~blocking_job() { RELOCO_ASSERT(at_ == place::out, "io: blocking work destroyed while its pool still has it"); }

private:
  friend class reloco::io::blocking_pool;
  enum class place : unsigned char { out, queued, running };

  run_fn run_;
  blocking_job *prev_{nullptr}; // these three under the pool's lock
  blocking_job *next_{nullptr};
  place at_{place::out};
};

/** @brief What `F` returns, as the `T` of the `result<T>` its operation ends with. */
template <typename R> struct work_result {
  using type = R;
};
template <typename U> struct work_result<result<U>> {
  using type = U;
};
template <typename F> using work_result_t = typename work_result<std::invoke_result_t<std::decay_t<F> &>>::type;

template <typename T, typename F> [[nodiscard]] result<T> run_work(F &f) noexcept {
  if constexpr (std::is_void_v<std::invoke_result_t<F &>>) {
    f();
    return {};
  } else {
    return f();
  }
}

} // namespace detail

/** @brief A fixed set of threads that run blocking work. See the file comment. */
class blocking_pool {
public:
  blocking_pool() noexcept = default;
  /** @brief Runs what is queued, then ends the threads and waits for them. */
  ~blocking_pool() { stop(); }
  blocking_pool(const blocking_pool &) = delete;
  blocking_pool &operator=(const blocking_pool &) = delete;

  /**
   * @brief Starts @p threads more threads; the only allocation. If one cannot be started, that error; the ones already
   * running stay. Not while another thread calls `start` or `stop`.
   */
  [[nodiscard]] result<void> start(std::size_t threads, allocator_ref alloc = default_allocator()) noexcept {
    for (std::size_t i = 0; i < threads; ++i) {
      if (auto room = threads_.try_reserve(threads_.size() + 1U); !room) {
        return reloco::unexpected(room.error());
      }
      result<thread> started = spawn_server(alloc);
      if (!started) {
        return reloco::unexpected(started.error());
      }
      auto kept = threads_.try_push_back(std::move(*started));
      RELOCO_ASSERT(kept.has_value(), "io: no room for a thread after reserving it");
    }
    return {};
  }

  /** @brief Lends the calling thread to the pool until `stop`, for programs that make their threads themselves. */
  void serve() const noexcept {
    auto g = state_.lock();
    for (;;) {
      if (g->first == nullptr) {
        if (g->stopping) {
          return;
        }
        g = work_.wait(std::move(g));
        continue;
      }
      RELOCO_UNSAFE("a queued job is alive: retire(), which its owner's destructor calls, takes it out of the queue "
                    "under the lock, or waits while it is running. Once it is marked out it is not touched again") {
        detail::blocking_job &job = *g->first;
        unlink(*g, job);
        job.at_ = detail::blocking_job::place::running;
        drop(std::move(g));
        job.run_(job);
        g = state_.lock();
        job.at_ = detail::blocking_job::place::out;
      }
      if (g->retiring != 0) {
        ran_.notify_all(g);
      }
    }
  }

  /** @brief Takes no more work, runs what is queued, then ends the threads and waits for them. Work started later ends
   * with `invalid_state`. Not from work of the pool. */
  void stop() noexcept {
    {
      const auto g = state_.lock();
      g->stopping = true;
      work_.notify_all(g);
    }
    for (thread &t : threads_) {
      (void)t.join();
    }
    threads_.clear();
  }

  /** @brief Threads started with `start`. */
  [[nodiscard]] std::size_t thread_count() const noexcept { return threads_.size(); }

  // ---- for operations ----

  /** @brief Queues @p job unless the pool has stopped (`invalid_state`) or @p cancelled says so
   * (`operation_canceled`). Once this succeeds @p job may already have run. */
  template <typename Cancelled>
  [[nodiscard]] result<void> submit(detail::blocking_job &job, Cancelled &&cancelled) const noexcept {
    const auto g = state_.lock();
    if (g->stopping) {
      return reloco::unexpected(error::invalid_state);
    }
    if (cancelled()) {
      return reloco::unexpected(error::operation_canceled);
    }
    RELOCO_ASSERT(job.at_ == detail::blocking_job::place::out, "io: blocking work submitted twice");
    RELOCO_UNSAFE("job is in no queue (asserted above) and does not move; its owner's destructor calls retire(), which "
                  "takes it out before it dies") {
      job.prev_ = g->last;
      job.next_ = nullptr;
      (g->last != nullptr ? g->last->next_ : g->first) = &job;
      g->last = &job;
      job.at_ = detail::blocking_job::place::queued;
    }
    work_.notify_one(g);
    return {};
  }

  /** @brief Takes @p job back if it has not begun. @return Whether it did. */
  bool withdraw(detail::blocking_job &job) const noexcept {
    const auto g = state_.lock();
    return withdraw_locked(*g, job);
  }

  /** @brief Takes @p job back, or waits until it has run. The pool does not use it afterwards. */
  void retire(detail::blocking_job &job) const noexcept {
    auto g = state_.lock();
    (void)withdraw_locked(*g, job);
    if (job.at_ == detail::blocking_job::place::running) {
      ++g->retiring;
      while (job.at_ == detail::blocking_job::place::running) {
        g = ran_.wait(std::move(g));
      }
      --g->retiring;
    }
  }

private:
  struct queue_state {
    detail::blocking_job *first{nullptr};
    detail::blocking_job *last{nullptr};
    std::size_t retiring{0}; // threads in retire()
    bool stopping{false};
  };
  using guard = typename guarded_mutex<queue_state>::guard;

  static void drop(guard) noexcept {} // unlocks

  [[nodiscard]] result<thread> spawn_server(allocator_ref alloc) const noexcept {
    RELOCO_UNSAFE("the pool does not move, and stop(), which its destructor calls, joins the thread, so the thread "
                  "never uses a dead pool; what the pool shares with it is behind its lock") {
      const detail::pinned_self<const blocking_pool> self(this);
      auto entry = function<void()>::try_allocate(alloc, [self]() noexcept { self->serve(); });
      if (!entry) {
        return reloco::unexpected(entry.error());
      }
      return thread::try_spawn(std::move(*entry), alloc);
    }
  }

  RELOCO_UNSAFE("job is in the queue, and the caller holds the lock")
  static void unlink(queue_state &q, detail::blocking_job &job) noexcept {
    RELOCO_UNSAFE("job is in the queue, so its neighbours are live queued jobs") {
      (job.prev_ != nullptr ? job.prev_->next_ : q.first) = job.next_;
      (job.next_ != nullptr ? job.next_->prev_ : q.last) = job.prev_;
      job.prev_ = nullptr;
      job.next_ = nullptr;
    }
  }
  static bool withdraw_locked(queue_state &q, detail::blocking_job &job) noexcept {
    if (job.at_ != detail::blocking_job::place::queued) {
      return false;
    }
    RELOCO_UNSAFE("job is in the queue (checked above), and the callers hold the lock") { unlink(q, job); }
    job.at_ = detail::blocking_job::place::out;
    return true;
  }

  guarded_mutex<queue_state> state_{};
  condvar work_{};
  condvar ran_{};
  vector<thread> threads_{};
};

/**
 * @brief Runs one piece of work at a time on a pool and hands its `result<T>` to a handler. The handler runs exactly
 * once per `start`, always from the reactor, and may start the next work or destroy the operation.
 */
template <typename Reactor, typename T> class blocking_op final : private detail::blocking_job {
public:
  using work_type = inplace_function<result<T>(), RELOCO_IO_HANDLER_CAPACITY>;
  using handler_type = inplace_function<void(result<T>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  blocking_op(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND) noexcept
      : blocking_job(&blocking_op::run), reactor_(std::addressof(r)), pool_(std::addressof(pool)), done_(r) {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("an operation does not move, and its completion and slot die with it, so their handlers never run on "
                  "a dead operation") {
      const detail::pinned_self<blocking_op> self(this);
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { (void)self->cancel(); });
    }
  }
  /** @brief Takes back work that has not begun, and waits for work that has. The handler does not run. */
  ~blocking_op() { settle(); }
  blocking_op(const blocking_op &) = delete;
  blocking_op &operator=(const blocking_op &) = delete;

  /** @brief Runs @p work on the pool, then @p handler with its result on the reactor. Not while `busy()`. */
  template <typename Work, typename Handler>
  void start(Work &&work RELOCO_REQUIRE_SEND,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    begin(std::forward<Work>(work), std::forward<Handler>(handler), nullptr);
  }
  /** @brief `start`, taken back when @p cancel is emitted before the work begins. */
  template <typename Work, typename Handler>
  void start(Work &&work RELOCO_REQUIRE_SEND, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    begin(std::forward<Work>(work), std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Takes the work back if it has not begun: the handler then gets `operation_canceled`. @return Whether it
   * had not begun. */
  bool cancel() noexcept {
    bool taken = false;
    RELOCO_UNSAFE("pool_ is the constructor's pool, which outlives this operation") { taken = pool_->withdraw(*this); }
    if (taken) {
      outcome_.emplace(reloco::unexpected(error::operation_canceled));
      (void)done_.post();
    }
    return taken;
  }

  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  template <typename F> struct adapter {
    F f;
    result<T> operator()() noexcept { return detail::run_work<T>(f); }
  };

  template <typename Work, typename Handler>
  void begin(Work &&work RELOCO_REQUIRE_SEND, Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    using work_fn = std::decay_t<Work>;
    static_assert(std::is_nothrow_invocable_v<work_fn &>, "io: blocking work must be callable noexcept");
    static_assert(std::is_same_v<detail::work_result_t<work_fn>, T>, "io: the work must return T or result<T>");
    static_assert(std::is_nothrow_invocable_v<Handler &, result<T>>,
                  "io: the handler must be callable noexcept with result<T>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    busy_.store(true, std::memory_order_release);
    work_ = adapter<work_fn>{std::forward<Work>(work)};
    handler_ = std::forward<Handler>(handler);
    result<void> queued{};
    RELOCO_UNSAFE("reactor_ and pool_ are the constructor's, which outlive this operation; cancel is null or the "
                  "signal start() captured, and the slot disconnects when the operation ends or dies") {
      keep_running_.emplace(*reactor_);
      if (cancel) {
        slot_.connect(*cancel);
      }
      // Looked at under the pool's lock: a signal emitted before is seen here, one emitted later finds the work queued.
      queued = pool_->submit(*this, [cancel]() noexcept {
        RELOCO_UNSAFE("as above") { return cancel && cancel->emitted(); }
      });
    }
    if (!queued) {
      outcome_.emplace(reloco::unexpected(queued.error()));
      (void)done_.post();
    }
    // Nothing of *this here: the handler may have destroyed it.
  }

  /** @brief On a thread of the pool. */
  static void run(detail::blocking_job &job) noexcept {
    RELOCO_UNSAFE("only blocking_op's constructor gives this function to a job, so job is a blocking_op") {
      auto &self = static_cast<blocking_op &>(job);
      self.outcome_.emplace(self.work_());
      (void)self.done_.post();
    }
  }

  void settle() noexcept {
    RELOCO_UNSAFE("pool_ is the constructor's pool, which outlives this operation") { pool_->retire(*this); }
  }

  /** @brief Nothing of *this is touched after the handler is called. */
  void deliver() noexcept {
    settle(); // the pool's thread may not have let go of the job yet
    (void)slot_.disconnect();
    RELOCO_ASSERT(outcome_.has_value(), "io: blocking work ended without an outcome");
    optional<result<T>> outcome = std::exchange(outcome_, nullopt);
    handler_type handler = std::exchange(handler_, handler_type{});
    work_ = work_type{};
    keep_running_ = nullopt;
    busy_.store(false, std::memory_order_release);
    handler(std::move(*outcome));
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const blocking_pool> pool_;
  optional<typename Reactor::work_guard> keep_running_{};
  work_type work_{};
  handler_type handler_{};
  optional<result<T>> outcome_{}; // written by whoever ends the work, before it posts done_
  std::atomic<bool> busy_{false};
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
};

} // namespace reloco::io

namespace reloco {

template <>
struct RELOCO_UNSAFE("the queue and the jobs' links are changed only under the pool's lock; start and stop, which "
                     "change the list of threads, are not const") is_sync<io::blocking_pool> : std::true_type {};

template <typename Platform, typename T>
struct RELOCO_UNSAFE("the work and the handler are Send (start requires it) and run one after the other, ordered by "
                     "the completion; the pool and the multi-threaded reactor are Sync and outlive the operation")
    is_send<io::blocking_op<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::blocking_op<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};

} // namespace reloco

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
/** @brief The work in a suspended awaiter, for the pool's thread. */
template <typename Work> struct awaited_work {
  value_ptr<Work> work;
  result<work_result_t<Work>> operator()() const noexcept {
    RELOCO_UNSAFE("work is a member of the awaiter, whose operation takes this back, or waits for it, before the "
                  "awaiter dies; nothing else uses it meanwhile") {
      return run_work<work_result_t<Work>>(*work);
    }
  }
};
} // namespace detail

/** @brief Awaitable of `run_blocking`: the work, and the operation that runs it. */
template <typename Reactor, typename Work> class [[nodiscard]] RELOCO_POINTER blocking_awaiter {
public:
  using value_type = detail::work_result_t<Work>;

  blocking_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                   Work work RELOCO_LIFETIMEBOUND,
                   value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : cancel_(cancel), work_(std::move(work)), op_(r, pool) {}
  blocking_awaiter(const blocking_awaiter &) = delete;
  blocking_awaiter &operator=(const blocking_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The work and the handler reach this awaiter through a raw pointer, as op_ holds them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and op_, destroyed "
        "first, takes the work back or waits for it, so neither runs on a dead awaiter; cancel_ outlives it") {
      const detail::awaited_work<Work> on_pool{std::addressof(work_)};
      const detail::pinned_self<blocking_awaiter> self(this);
      auto handler = [self](result<value_type> v) noexcept { self->finish(std::move(v)); };
      if (cancel_) {
        op_.start(on_pool, handler, *cancel_);
      } else {
        op_.start(on_pool, handler);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<value_type> await_resume() noexcept {
    optional<result<value_type>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  void finish(result<value_type> &&v) noexcept {
    outcome_.emplace(std::move(v));
    sync_.complete(); // may resume, and so destroy, *this
  }

  value_ptr<const typename Reactor::cancel_signal> cancel_;
  Work work_;
  optional<result<value_type>> outcome_{};
  detail::wait_sync sync_{};
  blocking_op<Reactor, value_type> op_; // destroyed first
};

/**
 * @brief `co_await`: runs @p work on a thread of @p pool. Yields its result; a `result<T>` is not nested. What the work
 * borrows must outlive the `co_await`, no more.
 */
template <typename Reactor, typename Work>
blocking_awaiter<Reactor, std::decay_t<Work>>
run_blocking(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
             Work &&work RELOCO_REQUIRE_SEND RELOCO_LIFETIMEBOUND) noexcept {
  return blocking_awaiter<Reactor, std::decay_t<Work>>(r, pool, std::forward<Work>(work), nullptr);
}
/** @brief `run_blocking`, ending with `operation_canceled` if @p cancel is emitted before the work begins. */
template <typename Reactor, typename Work>
blocking_awaiter<Reactor, std::decay_t<Work>>
run_blocking(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
             Work &&work RELOCO_REQUIRE_SEND RELOCO_LIFETIMEBOUND,
             const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return blocking_awaiter<Reactor, std::decay_t<Work>>(r, pool, std::forward<Work>(work), std::addressof(cancel));
}

} // namespace reloco::io

namespace reloco {

template <typename Work>
struct RELOCO_UNSAFE("exclusive use of the work, as a &mut is")
    is_send<io::detail::awaited_work<Work>> : is_send<Work> {};

template <typename Platform, typename Work>
struct RELOCO_UNSAFE(
    "the work is Send (run_blocking requires it) and has ended before the coroutine resumes; the pool, "
    "the multi-threaded reactor and the cancel signal are Sync and outlive the awaiter; the coroutine "
    "it resumes was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::blocking_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Work>> : is_send<Work> {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
