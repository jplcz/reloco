// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file async_sync.hpp
 * @brief A semaphore and a mutex whose waiters are callbacks or coroutines on a reactor, not blocked threads (tokio's
 * `sync::Semaphore` and `sync::Mutex`).
 *
 * @code
 * io::semaphore<reactor> slots(r, 8);               // at most 8 requests at a time
 * auto permit = co_await io::acquire(slots);        // result<semaphore_permit>: given back when it dies
 *
 * io::async_mutex<reactor, state> shared(r, state{});
 * auto held = co_await io::lock(shared, stop);      // may be held across a co_await
 * @endcode
 *
 * In C++17, `semaphore_waiter` and `async_mutex_waiter` call a handler with the permit or guard instead.
 *
 * Waiters are served in order. One that wants many permits is not overtaken by later ones that want few. A waiter
 * is a link inside the awaiter or the waiter object: waiting allocates nothing. The handler always runs from the
 * reactor, never inside `release`, so passing a lock along a queue does not recurse.
 *
 * Every wait can be cancelled. A permit granted at the same moment goes to the next waiter, so none is lost. Nothing
 * else unlocks a mutex: a task that locks one it already holds waits for itself.
 *
 * Use `guarded_mutex` for short critical sections without a `co_await` inside; it is cheaper.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../unsafe_cell.hpp"
#include "../value_ptr.hpp"
#include "reactor.hpp"

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

template <typename Reactor> class semaphore;
template <typename Reactor> class semaphore_waiter;
template <typename Reactor, typename T> class async_mutex;

/** @brief Permits taken from a semaphore, given back when this is destroyed. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER semaphore_permit {
public:
  semaphore_permit(semaphore_permit &&other) noexcept : from_(other.from_), count_(std::exchange(other.count_, 0)) {}
  semaphore_permit &operator=(semaphore_permit &&other) noexcept {
    if (this != &other) {
      release();
      from_ = other.from_;
      count_ = std::exchange(other.count_, 0);
    }
    return *this;
  }
  semaphore_permit(const semaphore_permit &) = delete;
  semaphore_permit &operator=(const semaphore_permit &) = delete;
  ~semaphore_permit() { release(); }

  [[nodiscard]] std::size_t count() const noexcept { return count_; }

  /** @brief Gives the permits back now. */
  void release() noexcept {
    if (const std::size_t n = std::exchange(count_, 0); n != 0) {
      RELOCO_UNSAFE("from_ is the semaphore the permits were taken from, which the permit borrows") {
        from_->add_permits(n);
      }
    }
  }
  /** @brief Keeps the permits for good: the semaphore has that many fewer (tokio's `forget`). */
  void forget() noexcept { count_ = 0; }

private:
  friend class semaphore<Reactor>;
  friend class semaphore_waiter<Reactor>;
  semaphore_permit(const semaphore<Reactor> &from RELOCO_LIFETIMEBOUND, std::size_t count) noexcept
      : from_(std::addressof(from)), count_(count) {}

  value_ptr<const semaphore<Reactor>> from_;
  std::size_t count_;
};

/** @brief A counter of permits that callbacks and coroutines wait for. Must outlive its waiters and permits. */
template <typename Reactor> class RELOCO_POINTER semaphore {
public:
  explicit semaphore(const Reactor &r RELOCO_LIFETIMEBOUND, std::size_t permits) noexcept
      : reactor_(std::addressof(r)), available_(permits) {}
  ~semaphore() { RELOCO_ASSERT(first_ == nullptr, "io: semaphore destroyed while something waits for it"); }
  semaphore(const semaphore &) = delete;
  semaphore &operator=(const semaphore &) = delete;

  /** @brief Takes @p count permits if they are free and nobody waits. */
  [[nodiscard]] optional<semaphore_permit<Reactor>>
  try_acquire(std::size_t count = 1) const noexcept RELOCO_LIFETIMEBOUND {
    const guard g(lock_);
    if (first_ != nullptr || available_ < count) {
      return nullopt;
    }
    available_ -= count;
    return optional<semaphore_permit<Reactor>>(semaphore_permit<Reactor>(*this, count));
  }

  /** @brief Adds permits, serving waiters in order. */
  void add_permits(std::size_t count) const noexcept {
    const guard g(lock_);
    RELOCO_ASSERT(count <= ~std::size_t{0} - available_, "io: too many semaphore permits");
    available_ += count;
    serve();
  }

  /** @brief Free permits, which may have changed by the time this returns. */
  [[nodiscard]] std::size_t available() const noexcept {
    const guard g(lock_);
    return available_;
  }

  [[nodiscard]] const Reactor &get_reactor() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the semaphore") {
      return *reactor_;
    }
  }

private:
  friend class semaphore_waiter<Reactor>;
  using mutex_type =
      typename detail::sync_for<typename Reactor::platform_type, typename Reactor::threading_type>::type::mutex;
  using guard = detail::lock_holder<mutex_type>;

  /** @brief Lock held. Grants what the first waiters want while there is enough. */
  void serve() const noexcept {
    RELOCO_UNSAFE("a linked waiter is alive: its destructor unlinks it under lock_, which is held here; once posted, "
                  "it is no longer linked and not touched again") {
      while (first_ != nullptr && first_->count_ <= available_) {
        semaphore_waiter<Reactor> &w = *first_;
        available_ -= w.count_;
        unlink(w);
        (void)w.granted_.post();
      }
    }
  }
  RELOCO_UNSAFE("w is linked into this semaphore, and the caller holds lock_")
  void unlink(semaphore_waiter<Reactor> &w) const noexcept {
    (w.prev_ != nullptr ? w.prev_->next_ : first_) = w.next_;
    (w.next_ != nullptr ? w.next_->prev_ : last_) = w.prev_;
    w.prev_ = nullptr;
    w.next_ = nullptr;
    w.linked_ = false;
  }

  void enqueue(semaphore_waiter<Reactor> &w) const noexcept {
    const guard g(lock_);
    RELOCO_UNSAFE("w is not linked (wait() cancelled it first); it does not move, and unlinks itself before it dies") {
      w.prev_ = last_;
      (last_ != nullptr ? last_->next_ : first_) = &w;
      last_ = &w;
      w.linked_ = true;
    }
    serve();
  }
  bool withdraw(semaphore_waiter<Reactor> &w) const noexcept {
    const guard g(lock_);
    if (!w.linked_) {
      return false;
    }
    RELOCO_UNSAFE("w is linked (checked above), and lock_ is held") { unlink(w); }
    serve(); // the next one may want fewer
    return true;
  }

  value_ptr<const Reactor> reactor_;
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable mutex_type lock_{};
  RELOCO_UNSAFE("the semaphore's state: changed only under lock_") mutable std::size_t available_;
  RELOCO_UNSAFE("the semaphore's state: changed only under lock_")
  mutable semaphore_waiter<Reactor> *first_{nullptr};
  RELOCO_UNSAFE("the semaphore's state: changed only under lock_")
  mutable semaphore_waiter<Reactor> *last_{nullptr};
};

/** @brief One wait for permits: its handler gets them, as a `semaphore_permit`, on the reactor. */
template <typename Reactor> class RELOCO_PIN_LINK semaphore_waiter {
public:
  using handler_type = inplace_function<void(semaphore_permit<Reactor>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit semaphore_waiter(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : granted_(r) {
    // The handler reaches this waiter through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("a waiter does not move, and granted_ dies with it, so its handler never runs on a dead waiter") {
      const detail::pinned_self<semaphore_waiter> self(this);
      granted_.on_run([self]() noexcept { self->hand_over(); });
    }
  }
  ~semaphore_waiter() { (void)cancel(); }
  semaphore_waiter(const semaphore_waiter &) = delete;
  semaphore_waiter &operator=(const semaphore_waiter &) = delete;

  /** @brief The handler, `void(semaphore_permit<Reactor>) noexcept`. Set it before `wait`. */
  template <typename F> void on_acquired(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, semaphore_permit<Reactor>>,
                  "io: the handler must be callable noexcept with semaphore_permit<Reactor>");
    handler_ = std::forward<F>(f);
  }

  /** @brief Waits for @p count permits of @p from, on the same reactor. Waiting again first cancels the previous
   * wait. */
  void wait(const semaphore<Reactor> &from RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t count = 1) noexcept {
    RELOCO_DEBUG_ASSERT(static_cast<bool>(handler_), "io: semaphore_waiter without a handler");
    (void)cancel();
    from_ = std::addressof(from);
    count_ = count;
    from.enqueue(*this);
  }

  /** @brief Ends the wait. @return Whether the handler was still to come, and now never runs; permits already
   * granted to it go back. */
  bool cancel() noexcept {
    if (!from_) {
      return false;
    }
    RELOCO_UNSAFE("from_ is the semaphore wait() captured, which outlives this waiter") {
      if (from_->withdraw(*this)) {
        return true;
      }
      if (granted_.cancel()) {
        from_->add_permits(count_);
        return true;
      }
    }
    return false;
  }

private:
  friend class semaphore<Reactor>;

  void hand_over() noexcept {
    RELOCO_UNSAFE("from_ is the semaphore wait() captured, which granted count_ permits before it posted granted_") {
      semaphore_permit<Reactor> permit(*from_, count_);
      handler_(std::move(permit));
    }
  }

  handler_type handler_{};
  value_ptr<const semaphore<Reactor>> from_{};
  std::size_t count_{0};
  semaphore_waiter *prev_{nullptr}; // these three under the semaphore's lock
  semaphore_waiter *next_{nullptr};
  bool linked_{false};
  typename Reactor::completion granted_;
};

/** @brief A locked `async_mutex`: unlocks it when destroyed. */
template <typename Reactor, typename T> class [[nodiscard]] RELOCO_POINTER async_mutex_guard {
public:
  async_mutex_guard(async_mutex_guard &&) noexcept = default;
  async_mutex_guard &operator=(async_mutex_guard &&) noexcept = default;
  async_mutex_guard(const async_mutex_guard &) = delete;
  async_mutex_guard &operator=(const async_mutex_guard &) = delete;
  ~async_mutex_guard() = default;

  [[nodiscard]] T &operator*() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(permit_.count() != 0, "async_mutex_guard used after being moved from");
    RELOCO_UNSAFE("the guard holds the mutex's only permit (asserted above), so no other guard reaches the value") {
      return of_->value_.get();
    }
  }
  [[nodiscard]] T *operator->() const & noexcept RELOCO_LIFETIMEBOUND { return std::addressof(**this); }
  T &operator*() const && = delete;
  T *operator->() const && = delete;

private:
  friend class async_mutex<Reactor, T>;
  async_mutex_guard(const async_mutex<Reactor, T> &of RELOCO_LIFETIMEBOUND,
                    semaphore_permit<Reactor> permit RELOCO_LIFETIMEBOUND) noexcept
      : of_(std::addressof(of)), permit_(std::move(permit)) {}

  value_ptr<const async_mutex<Reactor, T>> of_;
  semaphore_permit<Reactor> permit_;
};

/** @brief A value one callback chain or coroutine at a time may use, for as long as it needs, across waits. */
template <typename Reactor, typename T> class RELOCO_POINTER async_mutex {
public:
  using guard = async_mutex_guard<Reactor, T>;

  explicit async_mutex(const Reactor &r RELOCO_LIFETIMEBOUND, T value = T()) noexcept
      : free_(r, 1), value_(std::move(value)) {}
  async_mutex(const async_mutex &) = delete;
  async_mutex &operator=(const async_mutex &) = delete;
  ~async_mutex() = default;

  /** @brief Locks it if it is free and nobody waits. */
  [[nodiscard]] optional<guard> try_lock() const noexcept RELOCO_LIFETIMEBOUND {
    auto permit = free_.try_acquire();
    if (!permit.has_value()) {
      return nullopt;
    }
    return optional<guard>(adopt(std::move(*permit)));
  }
  /** @brief The value, without locking: exclusive access to the mutex is enough. */
  [[nodiscard]] T &get_mut() & noexcept RELOCO_LIFETIMEBOUND { return value_.get_mut(); }

  /** @brief For waiters: the semaphore that is free while the mutex is, and the guard its permit makes. */
  [[nodiscard]] const semaphore<Reactor> &turn() const & noexcept RELOCO_LIFETIMEBOUND { return free_; }
  [[nodiscard]] guard adopt(semaphore_permit<Reactor> permit RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(permit.count() == 1, "io: not a permit of this mutex");
    return guard(*this, std::move(permit));
  }

private:
  friend class async_mutex_guard<Reactor, T>;
  semaphore<Reactor> free_;
  unsafe_cell<T> value_;
};

/** @brief One wait for an `async_mutex`: its handler gets the guard, on the reactor. */
template <typename Reactor, typename T> class async_mutex_waiter {
public:
  using guard = async_mutex_guard<Reactor, T>;
  using handler_type = inplace_function<void(guard), RELOCO_IO_HANDLER_CAPACITY>;

  explicit async_mutex_waiter(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : waiter_(r) {
    // The handler reaches this waiter through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("a waiter does not move, and waiter_ dies with it, so its handler never runs on a dead waiter; of_ "
                  "is the mutex wait() captured") {
      const detail::pinned_self<async_mutex_waiter> self(this);
      waiter_.on_acquired(
          [self](semaphore_permit<Reactor> p) noexcept { self->handler_(self->of_->adopt(std::move(p))); });
    }
  }
  async_mutex_waiter(const async_mutex_waiter &) = delete;
  async_mutex_waiter &operator=(const async_mutex_waiter &) = delete;
  ~async_mutex_waiter() = default;

  /** @brief The handler, `void(async_mutex_guard<Reactor, T>) noexcept`. Set it before `wait`. */
  template <typename F> void on_locked(F &&f RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, guard>, "io: the handler must be callable noexcept with the guard");
    handler_ = std::forward<F>(f);
  }
  void wait(const async_mutex<Reactor, T> &of RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    (void)waiter_.cancel();
    of_ = std::addressof(of);
    waiter_.wait(of.turn());
  }
  /** @brief Ends the wait. @return Whether the handler was still to come, and now never runs. */
  bool cancel() noexcept { return waiter_.cancel(); }

private:
  handler_type handler_{};
  value_ptr<const async_mutex<Reactor, T>> of_{};
  semaphore_waiter<Reactor> waiter_;
};

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("a multi-threaded reactor's semaphore guards its count and its list of waiters with its own lock")
    is_send<io::semaphore<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a multi-threaded reactor's semaphore guards its count and its list of waiters with its own lock")
    is_sync<io::semaphore<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a permit is a count and a borrow of a Sync semaphore, which takes permits back on any thread")
    is_send<io::semaphore_permit<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a permit is a count and a borrow of a Sync semaphore; shared access only reads the count")
    is_sync<io::semaphore_permit<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a waiter's links are changed only under the semaphore's lock, its handler is Send (on_acquired "
                     "requires it), and its completion orders the grant before the handler")
    is_send<io::semaphore_waiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("as Rust's `unsafe impl<T: Send> Send for Mutex<T>`: the value moves with the mutex")
    is_send<io::async_mutex<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("as Rust's `unsafe impl<T: Send> Sync for Mutex<T>`: one guard at a time reaches the value")
    is_sync<io::async_mutex<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("the guard is exclusive access to a T, unlocked by giving back a permit, which any thread may do")
    is_send<io::async_mutex_guard<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a shared guard gives access to the T, so T must be both Send and Sync")
    is_sync<io::async_mutex_guard<io::basic_reactor<Platform, io::multi_threaded>, T>>
    : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a semaphore_waiter with a Send handler (on_locked requires it) and a borrow of the mutex")
    is_send<io::async_mutex_waiter<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};

} // namespace reloco

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief Awaitable of `acquire`: one semaphore waiter. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER acquire_awaiter {
public:
  acquire_awaiter(const semaphore<Reactor> &from RELOCO_LIFETIMEBOUND, std::size_t count,
                  value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : from_(std::addressof(from)), count_(count), cancel_(cancel), waiter_(from.get_reactor()) {}
  acquire_awaiter(const acquire_awaiter &) = delete;
  acquire_awaiter &operator=(const acquire_awaiter &) = delete;

  [[nodiscard]] bool await_ready() noexcept {
    RELOCO_UNSAFE("from_ was taken from acquire's lifetimebound semaphore, which outlives this awaiter") {
      permit_ = from_->try_acquire(count_);
    }
    return permit_.has_value();
  }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handlers reach this awaiter through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "this awaiter does not move while suspended (its coroutine frame holds it), and what holds its handlers dies "
        "with it, so they never run on a dead awaiter") {
      const detail::pinned_self<acquire_awaiter> self(this);
      waiter_.on_acquired([self](semaphore_permit<Reactor> p) noexcept { self->on_acquired(std::move(p)); });
      if (cancel_) {
        slot_.on_cancel([self]() noexcept { self->on_cancel(); });
      }
    }
    RELOCO_UNSAFE("from_ was taken from acquire's lifetimebound semaphore, which outlives this awaiter") {
      waiter_.wait(*from_, count_);
    }
    if (cancel_) {
      // After waiting, so that a cancellation finds something to cancel.
      RELOCO_UNSAFE("cancel_ is not null (checked above) and is the signal acquire took by lifetimebound reference, "
                    "which outlives this awaiter; the slot disconnects when the awaiter dies") {
        slot_.connect(*cancel_);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<semaphore_permit<Reactor>> await_resume() noexcept {
    (void)slot_.disconnect();
    (void)waiter_.cancel(); // cancelled: leaves the queue, or gives back what was granted meanwhile
    auto permit = std::exchange(permit_, nullopt);
    if (!permit.has_value()) {
      return reloco::unexpected(error::operation_canceled);
    }
    return std::move(*permit);
  }

private:
  void on_acquired(semaphore_permit<Reactor> p RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (!sync_.claim()) {
      return; // cancelled first: p goes back
    }
    permit_.emplace(std::move(p));
    sync_.complete();
  }
  void on_cancel() noexcept {
    if (sync_.claim()) {
      sync_.complete();
    }
  }

  value_ptr<const semaphore<Reactor>> from_;
  std::size_t count_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<semaphore_permit<Reactor>> permit_{};
  detail::wait_sync sync_{};
  semaphore_waiter<Reactor> waiter_;
  typename Reactor::cancel_slot slot_{};
};

/** @brief `co_await`: waits for @p count permits. Yields a `semaphore_permit`. */
template <typename Reactor>
acquire_awaiter<Reactor> acquire(const semaphore<Reactor> &from RELOCO_LIFETIMEBOUND, std::size_t count = 1) noexcept {
  return acquire_awaiter<Reactor>(from, count, nullptr);
}
/** @brief `acquire` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor>
acquire_awaiter<Reactor> acquire(const semaphore<Reactor> &from RELOCO_LIFETIMEBOUND, std::size_t count,
                                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return acquire_awaiter<Reactor>(from, count, std::addressof(cancel));
}

/** @brief Awaitable of `lock`: `acquire` of the mutex's one permit. */
template <typename Reactor, typename T> class [[nodiscard]] RELOCO_POINTER lock_awaiter {
public:
  lock_awaiter(const async_mutex<Reactor, T> &of RELOCO_LIFETIMEBOUND,
               value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : of_(std::addressof(of)), inner_(of.turn(), 1, cancel) {}
  lock_awaiter(const lock_awaiter &) = delete;
  lock_awaiter &operator=(const lock_awaiter &) = delete;

  [[nodiscard]] bool await_ready() noexcept { return inner_.await_ready(); }
  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    return inner_.await_suspend(h);
  }
  [[nodiscard]] result<async_mutex_guard<Reactor, T>> await_resume() noexcept {
    auto permit = inner_.await_resume();
    if (!permit) {
      return reloco::unexpected(permit.error());
    }
    RELOCO_UNSAFE("of_ was taken from lock's lifetimebound mutex, which outlives this awaiter") {
      return of_->adopt(std::move(*permit));
    }
  }

private:
  value_ptr<const async_mutex<Reactor, T>> of_;
  acquire_awaiter<Reactor> inner_;
};

/** @brief `co_await`: locks @p of. Yields an `async_mutex_guard`. */
template <typename Reactor, typename T>
lock_awaiter<Reactor, T> lock(const async_mutex<Reactor, T> &of RELOCO_LIFETIMEBOUND) noexcept {
  return lock_awaiter<Reactor, T>(of, nullptr);
}
/** @brief `lock` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor, typename T>
lock_awaiter<Reactor, T> lock(const async_mutex<Reactor, T> &of RELOCO_LIFETIMEBOUND,
                              const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return lock_awaiter<Reactor, T>(of, std::addressof(cancel));
}

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the awaiter's callbacks run on whichever thread drives it, one at "
                     "a time: wait_sync's countdown orders the setup and the one event that ends the wait; the "
                     "borrowed semaphore and cancel signal are Sync and outlive the awaiter; the coroutine it resumes "
                     "was checked Send where it suspended (await_suspend requires it, rule T4)")
    is_send<io::acquire_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("an acquire_awaiter, which is Send, and a borrow of the mutex, which is Sync where T is Send")
    is_send<io::lock_awaiter<io::basic_reactor<Platform, io::multi_threaded>, T>> : is_send<T> {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
