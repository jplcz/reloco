// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file async_channel.hpp
 * @brief Channels whose ends wait as callbacks or coroutines on a reactor, not as blocked threads (tokio's `mpsc`,
 * `watch` and `broadcast`): `async_channel`, `async_watch` and `async_broadcast`.
 *
 * @code
 * io::async_channel<reactor, job> jobs(r);
 * RELOCO_TRY(jobs.open(16));                               // room for 16; the only allocation
 *
 * auto sent = co_await io::send(jobs, job{...});           // waits while it is full; result<void>
 * jobs.close();                                            // no more
 *
 * for (;;) {
 *   auto j = co_await io::receive(jobs);                   // result<job>
 *   if (!j) break;                                         // container_empty: closed, and everything received
 *   run(*j);
 * }
 * @endcode
 *
 * In C++17, `async_send` and `async_receive` run a handler instead, through an operation object the caller owns:
 *
 * @code
 * io::receive_operation<reactor, job> rx(r);
 * io::async_receive(rx, jobs, [](reloco::result<job> j) noexcept { ... });
 * @endcode
 *
 * - `async_channel<Reactor, T>`: every value goes to one receiver. Any number may send and receive. A channel of
 *   capacity 1, closed after the first value, is a oneshot.
 * - `async_watch<Reactor, T>`: keeps the latest value; `changed` waits for one newer than its receiver last saw.
 * - `async_broadcast<Reactor, T>`: every receiver gets every value, unless it falls more than the capacity behind.
 *
 * The channel is an object of its own that both ends borrow. It must outlive them, and is closed by calling `close`,
 * not by dropping an end. Waiting allocates nothing. Senders and receivers of an `async_channel` are served in the
 * order in which the reactor began their waits, and the `try_` functions do not overtake them.
 *
 * Every wait can be cancelled without losing a value: a receiver takes its value only at the moment its handler runs
 * or its coroutine goes on, and a value not sent stays in the operation (`take_unsent`). A wait does not keep
 * `reactor::run` from returning when there is nothing else to do.
 *
 * On a `multi_threaded` reactor any thread may use a channel, also threads that do not run the reactor: they send
 * and receive with the `try_` functions, or wait with `blocking_send` and `blocking_receive`
 * (`<reloco/io/blocking_channel.hpp>`).
 */

#include "../allocator.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../value_ptr.hpp"
#include "../vec_deque.hpp"
#include "detail/item_wait.hpp"
#include "reactor.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {

class channel_queue;

/** @brief One wait in a channel's queue. A pinned link: whoever derives from it leaves the queue in its destructor. */
class RELOCO_PIN_LINK channel_waiter {
public:
  channel_waiter(const channel_waiter &) = delete;
  channel_waiter &operator=(const channel_waiter &) = delete;

protected:
  using wake_fn = void (*)(const channel_waiter &) noexcept;
  explicit channel_waiter(wake_fn wake) noexcept : wake_(wake) {}
  ~channel_waiter() { RELOCO_ASSERT(!linked_, "io: a channel's waiter destroyed while the channel still has it"); }

private:
  friend class channel_queue;
  wake_fn wake_;
  channel_waiter *prev_{nullptr}; // these three under the channel's lock
  channel_waiter *next_{nullptr};
  bool linked_{false};
};

/** @brief The waits for one thing, oldest first. Everything under the channel's lock. */
class channel_queue {
public:
  channel_queue() noexcept = default;
  channel_queue(const channel_queue &) = delete;
  channel_queue &operator=(const channel_queue &) = delete;
  ~channel_queue() { RELOCO_ASSERT(first_ == nullptr, "io: channel destroyed while something waits for it"); }

  /** @brief Whether it is @p w's turn, or anybody's who is not waiting (@p w null). */
  [[nodiscard]] bool may_go(const channel_waiter *w) const noexcept { return first_ == nullptr || first_ == w; }

  void join(channel_waiter &w) noexcept {
    if (w.linked_) {
      return;
    }
    RELOCO_UNSAFE("w does not move, and leaves the queue under the lock before it dies, so the links stay valid") {
      w.prev_ = last_;
      w.next_ = nullptr;
      (last_ != nullptr ? last_->next_ : first_) = &w;
      last_ = &w;
      w.linked_ = true;
    }
  }
  void leave(channel_waiter &w) noexcept {
    if (!w.linked_) {
      return;
    }
    RELOCO_UNSAFE("w is in this queue, so its neighbours are live waiters") {
      (w.prev_ != nullptr ? w.prev_->next_ : first_) = w.next_;
      (w.next_ != nullptr ? w.next_->prev_ : last_) = w.prev_;
      w.prev_ = nullptr;
      w.next_ = nullptr;
      w.linked_ = false;
    }
  }
  /** @brief Has the oldest wait look again. Waking it twice does no harm. */
  void wake_first() const noexcept {
    if (first_ != nullptr) {
      RELOCO_UNSAFE("a waiter in the queue is alive") { first_->wake_(*first_); }
    }
  }
  void wake_all() const noexcept {
    RELOCO_UNSAFE("the waiters in the queue are alive, and none leaves it while the caller holds the lock") {
      for (const channel_waiter *w = first_; w != nullptr; w = w->next_) {
        w->wake_(*w);
      }
    }
  }

private:
  channel_waiter *first_{nullptr};
  channel_waiter *last_{nullptr};
};

template <typename Reactor>
using channel_mutex = typename sync_for<typename Reactor::platform_type, typename Reactor::threading_type>::type::mutex;

template <typename Reactor, typename T> class send_step;
template <typename Reactor, typename T> class receive_step;
template <typename Reactor, typename T> class changed_step;
template <typename Reactor, typename T> class broadcast_step;

/** @brief Whether a channel may hold a T: values are moved with the channel locked. */
template <typename T>
constexpr bool is_channel_value =
    std::is_object_v<T> && std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>;

} // namespace detail

/** @brief A queue of at most `capacity()` values; each goes to one receiver. See the file comment. */
template <typename Reactor, typename T> class RELOCO_OWNER async_channel {
  static_assert(detail::is_channel_value<T>, "io: a channel's values must be nothrow movable objects");

public:
  using reactor_type = Reactor;
  using value_type = T;

  explicit async_channel(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)) {}
  async_channel(const async_channel &) = delete;
  async_channel &operator=(const async_channel &) = delete;
  /** @brief Nothing may wait for it any more. */
  ~async_channel() = default;

  /** @brief Makes room for @p capacity values, at least one, before anything else is done with the channel. Until
   * then it is as if it were closed. */
  [[nodiscard]] result<void> open(std::size_t capacity,
                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (capacity_ != 0) {
      return reloco::unexpected(error::busy);
    }
    vec_deque<T> values(alloc);
    if (auto room = values.try_reserve(capacity); !room) {
      return room;
    }
    values_ = std::move(values);
    capacity_ = capacity;
    closed_ = false;
    return {};
  }

  /**
   * @brief Sends @p value if there is room and no sender waits. `try_again` if not, and `invalid_state` once the
   * channel is closed; @p value is then not moved from.
   */
  [[nodiscard]] result<void> try_send(T &&value) const noexcept {
    const guard g(lock_);
    if (auto r = may_send(nullptr); !r) {
      return r;
    }
    push(std::move(value));
    return {};
  }
  /** @brief Takes the oldest value if no receiver waits. `try_again` if there is none yet, `container_empty` if
   * there never will be because the channel is closed. */
  [[nodiscard]] result<T> try_receive() const noexcept {
    const guard g(lock_);
    return pop(nullptr);
  }

  /** @brief Ends the sending: waiting and later sends fail with `invalid_state`. What is in the channel can still be
   * received. */
  void close() const noexcept {
    const guard g(lock_);
    closed_ = true;
    look_again();
  }
  [[nodiscard]] bool is_closed() const noexcept {
    const guard g(lock_);
    return closed_;
  }
  /** @brief How many values are in it now. */
  [[nodiscard]] std::size_t size() const noexcept {
    const guard g(lock_);
    return values_.size();
  }
  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  [[nodiscard]] const Reactor &get_reactor() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the channel") { return *reactor_; }
  }

private:
  template <typename, typename> friend class detail::send_step;
  template <typename, typename> friend class detail::receive_step;
  using guard = detail::lock_holder<detail::channel_mutex<Reactor>>;

  /** @brief Lock held. Whoever can go on now looks again; when it leaves, the next one does. */
  void look_again() const noexcept {
    if (closed_ || !values_.empty()) {
      receivers_.wake_first();
    }
    if (closed_ || values_.size() < capacity_) {
      senders_.wake_first();
    }
  }

  /** @brief Lock held. Whether @p self, or somebody who does not wait (null), can `push` now. */
  [[nodiscard]] result<void> may_send(const detail::channel_waiter *self) const noexcept {
    if (closed_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (values_.size() == capacity_ || !senders_.may_go(self)) {
      return reloco::unexpected(error::try_again);
    }
    return {};
  }
  /** @brief Lock held. */
  void push(T &&value) const noexcept {
    const auto kept = values_.try_push_back(std::move(value));
    RELOCO_ASSERT(kept.has_value(), "io: no room in a channel that reserved it");
    look_again();
  }
  /** @brief Lock held. */
  [[nodiscard]] result<T> pop(const detail::channel_waiter *self) const noexcept {
    if (values_.empty()) {
      return reloco::unexpected(closed_ ? error::container_empty : error::try_again);
    }
    if (!receivers_.may_go(self)) {
      return reloco::unexpected(error::try_again);
    }
    optional<T> value = values_.pop_front();
    look_again();
    return std::move(*value);
  }

  value_ptr<const Reactor> reactor_;
  std::size_t capacity_{0}; // set once, by open
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable detail::channel_mutex<Reactor> lock_{};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable vec_deque<T> values_ {};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable detail::channel_queue senders_ {};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable detail::channel_queue receivers_ {};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable bool closed_ { true };
};

template <typename Reactor, typename T> class async_watch;
template <typename Reactor, typename T> class async_broadcast;

/** @brief One reader of an `async_watch`, which remembers what it has seen. */
template <typename Reactor, typename T> class RELOCO_POINTER async_watch_receiver {
public:
  using reactor_type = Reactor;
  /** @brief The value now. It counts as seen. */
  [[nodiscard]] T get() noexcept {
    RELOCO_UNSAFE("of_ is the watch that made this receiver, which it borrows") { return of_->read(seen_); }
  }
  /** @brief Whether there is a value newer than the last one seen. */
  [[nodiscard]] bool has_changed() const noexcept {
    RELOCO_UNSAFE("of_ is the watch that made this receiver, which it borrows") { return of_->version() != seen_; }
  }

private:
  friend class async_watch<Reactor, T>;
  template <typename, typename> friend class detail::changed_step;
  async_watch_receiver(const async_watch<Reactor, T> &of RELOCO_LIFETIMEBOUND, std::uint64_t seen) noexcept
      : of_(std::addressof(of)), seen_(seen) {}

  value_ptr<const async_watch<Reactor, T>> of_;
  std::uint64_t seen_;
};

/** @brief A value whose readers can wait for it to change. They see the latest one, not every one. */
template <typename Reactor, typename T> class RELOCO_POINTER async_watch {
  static_assert(detail::is_channel_value<T> && std::is_nothrow_copy_constructible_v<T>,
                "io: a watched value is copied to its readers under the lock: it must be nothrow copyable (share "
                "anything larger with a shared_ptr)");

public:
  using reactor_type = Reactor;
  using receiver = async_watch_receiver<Reactor, T>;

  async_watch(const Reactor &r RELOCO_LIFETIMEBOUND, T value) noexcept
      : reactor_(std::addressof(r)), value_(std::move(value)) {}
  async_watch(const async_watch &) = delete;
  async_watch &operator=(const async_watch &) = delete;
  /** @brief Nothing may wait for it any more. */
  ~async_watch() = default;

  /** @brief A reader for which the value now is already seen. */
  [[nodiscard]] receiver subscribe() const noexcept RELOCO_LIFETIMEBOUND { return receiver(*this, version()); }

  /** @brief Replaces the value and wakes the readers. `invalid_state` once it is closed. */
  result<void> set(T value) const noexcept {
    {
      const guard g(lock_);
      if (closed_) {
        return reloco::unexpected(error::invalid_state);
      }
      swap_values(value);
      ++version_;
      waiting_.wake_all();
    }
    return {}; // the old value is destroyed here, without the lock
  }
  [[nodiscard]] T get() const noexcept {
    const guard g(lock_);
    return T(std::as_const(value_));
  }

  /** @brief The value stays, but no longer changes: waits end with `container_empty` once they have seen it. */
  void close() const noexcept {
    const guard g(lock_);
    closed_ = true;
    waiting_.wake_all();
  }

  [[nodiscard]] const Reactor &get_reactor() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the watch") { return *reactor_; }
  }

private:
  template <typename, typename> friend class async_watch_receiver;
  template <typename, typename> friend class detail::changed_step;
  using guard = detail::lock_holder<detail::channel_mutex<Reactor>>;

  [[nodiscard]] std::uint64_t version() const noexcept {
    const guard g(lock_);
    return version_;
  }
  [[nodiscard]] T read(std::uint64_t &seen) const noexcept {
    const guard g(lock_);
    seen = version_;
    return T(std::as_const(value_));
  }
  void swap_values(T &other) const noexcept {
    static_assert(std::is_nothrow_move_assignable_v<T>, "io: a watched value must be nothrow move assignable");
    T old = std::move(value_);
    value_ = std::move(other);
    other = std::move(old);
  }

  value_ptr<const Reactor> reactor_;
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable detail::channel_mutex<Reactor> lock_{};
  RELOCO_UNSAFE("the watch's state: changed only under lock_") mutable T value_;
  RELOCO_UNSAFE("the watch's state: changed only under lock_") mutable std::uint64_t version_ { 0 };
  RELOCO_UNSAFE("the watch's state: changed only under lock_") mutable detail::channel_queue waiting_ {};
  RELOCO_UNSAFE("the watch's state: changed only under lock_") mutable bool closed_ { false };
};

/** @brief One reader of an `async_broadcast`, which remembers how far it has got. */
template <typename Reactor, typename T> class RELOCO_POINTER async_broadcast_receiver {
public:
  using reactor_type = Reactor;

  /** @brief The next value: `try_again` if there is none yet, otherwise as `receive`. */
  [[nodiscard]] result<T> try_receive() noexcept {
    RELOCO_UNSAFE("of_ is the channel that made this receiver, which it borrows") { return of_->read(*this); }
  }
  /** @brief How many values were lost since this was last called, because the receiver was too slow. */
  [[nodiscard]] std::uint64_t take_missed() noexcept { return std::exchange(missed_, 0); }

private:
  friend class async_broadcast<Reactor, T>;
  template <typename, typename> friend class detail::broadcast_step;
  async_broadcast_receiver(const async_broadcast<Reactor, T> &of RELOCO_LIFETIMEBOUND, std::uint64_t next) noexcept
      : of_(std::addressof(of)), next_(next) {}

  value_ptr<const async_broadcast<Reactor, T>> of_;
  std::uint64_t next_; // the number of the value to read next
  std::uint64_t missed_{0};
};

/** @brief Hands every value to every receiver. It keeps the last `open(n)` values; sending never waits, and a receiver
 * further behind loses the oldest. */
template <typename Reactor, typename T> class RELOCO_OWNER async_broadcast {
  static_assert(detail::is_channel_value<T> && std::is_nothrow_copy_constructible_v<T>,
                "io: a broadcast value is copied to its receivers under the lock: it must be nothrow copyable (share "
                "anything larger with a shared_ptr)");

public:
  using reactor_type = Reactor;
  using receiver = async_broadcast_receiver<Reactor, T>;

  explicit async_broadcast(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)) {}
  async_broadcast(const async_broadcast &) = delete;
  async_broadcast &operator=(const async_broadcast &) = delete;
  /** @brief Nothing may wait for it any more. */
  ~async_broadcast() = default;

  /** @brief Makes room for the last @p capacity values, at least one, before anything else is done with it. */
  [[nodiscard]] result<void> open(std::size_t capacity,
                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (capacity_ != 0) {
      return reloco::unexpected(error::busy);
    }
    vec_deque<T> values(alloc);
    if (auto room = values.try_reserve(capacity); !room) {
      return room;
    }
    values_ = std::move(values);
    capacity_ = capacity;
    closed_ = false;
    return {};
  }

  /** @brief A receiver of what is sent from now on. */
  [[nodiscard]] receiver subscribe() const noexcept RELOCO_LIFETIMEBOUND {
    const guard g(lock_);
    return receiver(*this, sent_);
  }

  /** @brief Sends @p value to every receiver. `invalid_state` once the channel is closed. */
  result<void> send(T value) const noexcept {
    optional<T> oldest; // destroyed last, without the lock
    const guard g(lock_);
    if (closed_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (values_.size() == capacity_) {
      oldest = values_.pop_front();
    }
    const auto kept = values_.try_push_back(std::move(value));
    RELOCO_ASSERT(kept.has_value(), "io: no room in a channel that reserved it");
    ++sent_;
    waiting_.wake_all();
    return {};
  }

  /** @brief Ends the sending: receivers get what is left, and then `container_empty`. */
  void close() const noexcept {
    const guard g(lock_);
    closed_ = true;
    waiting_.wake_all();
  }

  [[nodiscard]] const Reactor &get_reactor() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which outlives the channel") { return *reactor_; }
  }

private:
  template <typename, typename> friend class async_broadcast_receiver;
  template <typename, typename> friend class detail::broadcast_step;
  using guard = detail::lock_holder<detail::channel_mutex<Reactor>>;

  [[nodiscard]] result<T> read(receiver &by) const noexcept {
    const guard g(lock_);
    return next_for(by);
  }
  /** @brief Lock held. */
  [[nodiscard]] result<T> next_for(receiver &by) const noexcept {
    const std::uint64_t oldest = sent_ - values_.size();
    if (by.next_ < oldest) {
      by.missed_ += oldest - by.next_;
      by.next_ = oldest;
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (by.next_ == sent_) {
      return reloco::unexpected(closed_ ? error::container_empty : error::try_again);
    }
    const auto at = static_cast<std::size_t>(by.next_ - oldest);
    ++by.next_;
    return T(std::as_const(values_)[at]);
  }

  value_ptr<const Reactor> reactor_;
  std::size_t capacity_{0}; // set once, by open
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable detail::channel_mutex<Reactor> lock_{};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable vec_deque<T> values_ {};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable std::uint64_t sent_ { 0 };
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable detail::channel_queue waiting_ {};
  RELOCO_UNSAFE("the channel's state: changed only under lock_") mutable bool closed_ { true };
};

namespace detail {

// What an operation on a channel does each time it looks. attempt() joins the queue when it has to wait (unless self is
// null) and leaves it when it is done; leave() gives up. Both take the channel's lock.

template <typename T> [[nodiscard]] bool must_wait(const result<T> &r) noexcept {
  return !r && r.error() == error::try_again;
}

template <typename Reactor, typename T> class RELOCO_POINTER send_step {
public:
  using value_type = void;
  send_step(const async_channel<Reactor, T> &to RELOCO_LIFETIMEBOUND, T &&value) noexcept
      : to_(std::addressof(to)), value_(std::move(value)) {}

  [[nodiscard]] optional<result<void>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE("to_ is the channel the operation was started on, which outlives it; self is null or the operation's "
                  "own waiter; the value is there until it is sent") {
      const typename async_channel<Reactor, T>::guard g(to_->lock_);
      const result<void> turn = to_->may_send(self);
      if (must_wait(turn)) {
        if (self != nullptr) {
          to_->senders_.join(*self);
        }
        return nullopt;
      }
      if (turn) {
        optional<T> value = std::exchange(value_, nullopt);
        to_->push(std::move(*value));
      }
      if (self != nullptr) {
        to_->senders_.leave(*self);
        to_->look_again();
      }
      return turn;
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("to_ is the channel the operation was started on, which outlives it") {
      const typename async_channel<Reactor, T>::guard g(to_->lock_);
      to_->senders_.leave(self);
      to_->look_again();
    }
  }
  [[nodiscard]] optional<T> take_unsent() noexcept { return std::exchange(value_, nullopt); }

private:
  value_ptr<const async_channel<Reactor, T>> to_;
  optional<T> value_;
};

template <typename Reactor, typename T> class RELOCO_POINTER receive_step {
public:
  using value_type = T;
  explicit receive_step(const async_channel<Reactor, T> &from RELOCO_LIFETIMEBOUND) noexcept
      : from_(std::addressof(from)) {}

  [[nodiscard]] optional<result<T>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE("from_ is the channel the operation was started on, which outlives it; self is null or the "
                  "operation's own waiter") {
      const typename async_channel<Reactor, T>::guard g(from_->lock_);
      result<T> got = from_->pop(self);
      if (must_wait(got)) {
        if (self != nullptr) {
          from_->receivers_.join(*self);
        }
        return nullopt;
      }
      if (self != nullptr) {
        from_->receivers_.leave(*self);
        from_->look_again();
      }
      return optional<result<T>>(std::move(got));
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("from_ is the channel the operation was started on, which outlives it") {
      const typename async_channel<Reactor, T>::guard g(from_->lock_);
      from_->receivers_.leave(self);
      from_->look_again();
    }
  }

private:
  value_ptr<const async_channel<Reactor, T>> from_;
};

template <typename Reactor, typename T> class RELOCO_POINTER changed_step {
public:
  using value_type = T;
  explicit changed_step(async_watch_receiver<Reactor, T> &by RELOCO_LIFETIMEBOUND) noexcept : by_(std::addressof(by)) {}

  [[nodiscard]] optional<result<T>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE("by_ is the receiver the operation was started on and of_ its watch, which outlive it; self is null "
                  "or the operation's own waiter") {
      const async_watch<Reactor, T> &of = *by_->of_;
      const typename async_watch<Reactor, T>::guard g(of.lock_);
      const bool changed = of.version_ != by_->seen_;
      if (!changed && !of.closed_) {
        if (self != nullptr) {
          of.waiting_.join(*self);
        }
        return nullopt;
      }
      if (self != nullptr) {
        of.waiting_.leave(*self);
      }
      if (!changed) {
        return result<T>(reloco::unexpected(error::container_empty));
      }
      by_->seen_ = of.version_;
      return result<T>(T(std::as_const(of.value_)));
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("by_ is the receiver the operation was started on and of_ its watch, which outlive it") {
      const typename async_watch<Reactor, T>::guard g(by_->of_->lock_);
      by_->of_->waiting_.leave(self);
    }
  }

private:
  value_ptr<async_watch_receiver<Reactor, T>> by_;
};

template <typename Reactor, typename T> class RELOCO_POINTER broadcast_step {
public:
  using value_type = T;
  explicit broadcast_step(async_broadcast_receiver<Reactor, T> &by RELOCO_LIFETIMEBOUND) noexcept
      : by_(std::addressof(by)) {}

  [[nodiscard]] optional<result<T>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE("by_ is the receiver the operation was started on and of_ its channel, which outlive it; self is "
                  "null or the operation's own waiter") {
      const async_broadcast<Reactor, T> &of = *by_->of_;
      const typename async_broadcast<Reactor, T>::guard g(of.lock_);
      result<T> got = of.next_for(*by_);
      if (must_wait(got)) {
        if (self != nullptr) {
          of.waiting_.join(*self);
        }
        return nullopt;
      }
      if (self != nullptr) {
        of.waiting_.leave(*self);
      }
      return optional<result<T>>(std::move(got));
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("by_ is the receiver the operation was started on and of_ its channel, which outlive it") {
      const typename async_broadcast<Reactor, T>::guard g(by_->of_->lock_);
      by_->of_->waiting_.leave(self);
    }
  }

private:
  value_ptr<async_broadcast_receiver<Reactor, T>> by_;
};

} // namespace detail

/**
 * @brief Runs one kind of channel operation at a time, ending each with a call to its handler on the reactor. Use the
 * aliases (`send_operation`, `receive_operation`, ...) and the `async_*` functions. The handler may start the next
 * operation or destroy this one; destroying it drops a handler not yet run.
 */
template <typename Reactor, typename Step>
class RELOCO_PIN_LINK channel_operation final : private detail::channel_waiter {
public:
  using value_type = typename Step::value_type;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit channel_operation(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : channel_waiter(&channel_operation::wake), wait_(r, *this) {}
  /** @brief The handler runs on @p s. */
  channel_operation(const Reactor &r RELOCO_LIFETIMEBOUND,
                    const typename Reactor::strand &s RELOCO_LIFETIMEBOUND) noexcept
      : channel_waiter(&channel_operation::wake), wait_(r, s, *this) {}
  ~channel_operation() { abandon(); }
  channel_operation(const channel_operation &) = delete;
  channel_operation &operator=(const channel_operation &) = delete;

  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return wait_.busy(); }
  /** @brief Ends the operation with `operation_canceled`, unless it can complete at that moment. Any thread. */
  void cancel() noexcept { wait_.cancel(); }

  /** @brief After a send that failed or was cancelled: the value that was not sent. */
  [[nodiscard]] auto take_unsent() noexcept {
    RELOCO_ASSERT(!busy(), "io: take_unsent while the operation is still running");
    return step_.has_value() ? step_->take_unsent() : decltype(step_->take_unsent())();
  }

  /** @brief Starts @p step; the `async_*` functions call this. */
  template <typename Handler>
  void start(Step step RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    step_.emplace(std::move(step));
    wait_.start(std::forward<Handler>(handler), cancel);
  }
  /** @brief Ends the operation without calling its handler. */
  void abandon() noexcept {
    const bool waiting = busy(); // if not, this has left the queue, and what it borrowed may be gone
    wait_.abandon();             // after this, nothing looks at step_ any more
    if (waiting) {
      step_->leave(*this);
    }
  }

private:
  template <typename, typename, typename> friend class detail::item_wait;

  static void wake(const detail::channel_waiter &w) noexcept {
    RELOCO_UNSAFE("only channel_operation's constructor gives this function to a waiter, so w is one") {
      static_cast<const channel_operation &>(w).wait_.poke();
    }
  }
  // For wait_, which calls them on the reactor with its lock held.
  [[nodiscard]] optional<result<value_type>> take_item() noexcept { return step_->attempt(this); }
  [[nodiscard]] optional<result<value_type>> last_item() noexcept {
    step_->leave(*this);
    return nullopt;
  }

  optional<Step> step_{};
  detail::item_wait<Reactor, value_type, channel_operation> wait_; // destroyed first
};

/** @brief Runs `async_send`. */
template <typename Reactor, typename T>
using send_operation = channel_operation<Reactor, detail::send_step<Reactor, T>>;
/** @brief Runs `async_receive` on an `async_channel`. */
template <typename Reactor, typename T>
using receive_operation = channel_operation<Reactor, detail::receive_step<Reactor, T>>;
/** @brief Runs `async_changed`. */
template <typename Reactor, typename T>
using changed_operation = channel_operation<Reactor, detail::changed_step<Reactor, T>>;
/** @brief Runs `async_receive` on an `async_broadcast_receiver`. */
template <typename Reactor, typename T>
using broadcast_operation = channel_operation<Reactor, detail::broadcast_step<Reactor, T>>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`. Each takes an optional cancel_signal after the handler.

/** @brief Sends @p value when there is room; @p handler gets a `result<void>`: `invalid_state` if @p to is closed. */
template <typename Reactor, typename T, typename Handler>
void async_send(send_operation<Reactor, T> &op, const async_channel<Reactor, T> &to RELOCO_LIFETIME_CAPTURE_BY(op),
                std::enable_if_t<true, T> value,
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(detail::send_step<Reactor, T>(to, std::move(value)), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename T, typename Handler>
void async_send(send_operation<Reactor, T> &op, const async_channel<Reactor, T> &to RELOCO_LIFETIME_CAPTURE_BY(op),
                std::enable_if_t<true, T> value,
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(detail::send_step<Reactor, T>(to, std::move(value)), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Receives the next value; `container_empty` once @p from is closed and empty. */
template <typename Reactor, typename T, typename Handler>
void async_receive(receive_operation<Reactor, T> &op,
                   const async_channel<Reactor, T> &from RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(detail::receive_step<Reactor, T>(from), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename T, typename Handler>
void async_receive(receive_operation<Reactor, T> &op,
                   const async_channel<Reactor, T> &from RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(detail::receive_step<Reactor, T>(from), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Waits for a value newer than @p by has seen; `container_empty` if the watch is closed and there is none. */
template <typename Reactor, typename T, typename Handler>
void async_changed(changed_operation<Reactor, T> &op,
                   async_watch_receiver<Reactor, T> &by RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(detail::changed_step<Reactor, T>(by), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename T, typename Handler>
void async_changed(changed_operation<Reactor, T> &op,
                   async_watch_receiver<Reactor, T> &by RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(detail::changed_step<Reactor, T>(by), std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Receives the next value for @p by; `capacity_exceeded` if some were lost before it (`take_missed`), and
 * `container_empty` once the channel is closed and everything was received. */
template <typename Reactor, typename T, typename Handler>
void async_receive(broadcast_operation<Reactor, T> &op,
                   async_broadcast_receiver<Reactor, T> &by RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  op.start(detail::broadcast_step<Reactor, T>(by), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename T, typename Handler>
void async_receive(broadcast_operation<Reactor, T> &op,
                   async_broadcast_receiver<Reactor, T> &by RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  op.start(detail::broadcast_step<Reactor, T>(by), std::forward<Handler>(handler), std::addressof(cancel));
}

} // namespace reloco::io

namespace reloco {

#define RELOCO_DETAIL_CHANNEL_REACTOR io::basic_reactor<Platform, io::multi_threaded>
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a multi-threaded reactor's channel guards its values and its queues with its own lock")
    is_send<io::async_channel<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE(
    "a multi-threaded reactor's channel guards its values and its queues with its own lock; each value "
    "goes to one thread") is_sync<io::async_channel<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a multi-threaded reactor's watch guards its value with its own lock")
    is_send<io::async_watch<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a multi-threaded reactor's watch guards its value with its own lock, under which it is copied, "
                     "one thread at a time") is_sync<io::async_watch<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a borrow of the watch, which is Sync where T is Send, and a number")
    is_send<io::async_watch_receiver<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a multi-threaded reactor's channel guards its values with its own lock")
    is_send<io::async_broadcast<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a multi-threaded reactor's channel guards its values with its own lock, under which they are "
                     "copied, one thread at a time")
    is_sync<io::async_broadcast<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a borrow of the channel, which is Sync where T is Send, and two numbers")
    is_send<io::async_broadcast_receiver<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a borrow of the channel, which is Sync where T is Send, and the value")
    is_send<io::detail::send_step<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("a borrow of the channel, which is Sync where T is Send")
    is_send<io::detail::receive_step<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("an exclusive borrow of the receiver, which is Send where T is")
    is_send<io::detail::changed_step<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename T>
struct RELOCO_UNSAFE("an exclusive borrow of the receiver, which is Send where T is")
    is_send<io::detail::broadcast_step<RELOCO_DETAIL_CHANNEL_REACTOR, T>> : is_send<T> {};
template <typename Platform, typename Step>
struct RELOCO_UNSAFE("its links change only under the channel's lock, its step only under the wait's, and its handler "
                     "is Send (start requires it)")
    is_send<io::channel_operation<RELOCO_DETAIL_CHANNEL_REACTOR, Step>> : is_send<Step> {};
template <typename Platform, typename Step>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::channel_operation<RELOCO_DETAIL_CHANNEL_REACTOR, Step>> : is_send<Step> {};
#undef RELOCO_DETAIL_CHANNEL_REACTOR

} // namespace reloco

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief Awaitable of the channel operations: tries at once, and waits with a `channel_operation` if it has to. */
template <typename Reactor, typename Step> class [[nodiscard]] RELOCO_POINTER channel_awaiter {
public:
  using value_type = typename Step::value_type;

  channel_awaiter(const Reactor &r RELOCO_LIFETIMEBOUND, Step step RELOCO_LIFETIMEBOUND,
                  value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : step_(std::move(step)), cancel_(cancel), op_(r) {}
  channel_awaiter(const channel_awaiter &) = delete;
  channel_awaiter &operator=(const channel_awaiter &) = delete;

  [[nodiscard]] bool await_ready() noexcept {
    RELOCO_UNSAFE("cancel_ is null or the signal the caller passed by lifetimebound reference, which outlives this "
                  "awaiter") {
      if (cancel_ && cancel_->emitted()) {
        outcome_.emplace(reloco::unexpected(error::operation_canceled));
        return true;
      }
    }
    if (optional<result<value_type>> now = step_.attempt(nullptr); now.has_value()) {
      outcome_.emplace(std::move(*now));
      return true;
    }
    return false;
  }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    sync_.set_handle(h);
    // The handler reaches this awaiter through a raw pointer, as op_ holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this awaiter does not move while suspended (its coroutine frame holds it), and op_, destroyed "
                  "first, drops the handler, so it never runs on a dead awaiter") {
      const detail::pinned_self<channel_awaiter> self(this);
      op_.start(std::move(step_), [self](result<value_type> v) noexcept { self->finish(std::move(v)); }, cancel_);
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

  Step step_;
  value_ptr<const typename Reactor::cancel_signal> cancel_;
  optional<result<value_type>> outcome_{};
  detail::wait_sync sync_{};
  channel_operation<Reactor, Step> op_; // destroyed first
};

/** @brief `co_await`: sends @p value, waiting while @p to is full. `invalid_state` if it is closed. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::send_step<Reactor, T>> send(const async_channel<Reactor, T> &to RELOCO_LIFETIMEBOUND,
                                                             std::enable_if_t<true, T> value) noexcept {
  return {to.get_reactor(), detail::send_step<Reactor, T>(to, std::move(value)), nullptr};
}
/** @brief `send` that also ends, with `operation_canceled`, when @p cancel is emitted. The value is then dropped. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::send_step<Reactor, T>>
send(const async_channel<Reactor, T> &to RELOCO_LIFETIMEBOUND, std::enable_if_t<true, T> value,
     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {to.get_reactor(), detail::send_step<Reactor, T>(to, std::move(value)), std::addressof(cancel)};
}

/** @brief `co_await`: the next value of @p from; `container_empty` once it is closed and empty. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::receive_step<Reactor, T>>
receive(const async_channel<Reactor, T> &from RELOCO_LIFETIMEBOUND) noexcept {
  return {from.get_reactor(), detail::receive_step<Reactor, T>(from), nullptr};
}
/** @brief `receive` that also ends, with `operation_canceled`, when @p cancel is emitted. No value is lost. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::receive_step<Reactor, T>>
receive(const async_channel<Reactor, T> &from RELOCO_LIFETIMEBOUND,
        const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {from.get_reactor(), detail::receive_step<Reactor, T>(from), std::addressof(cancel)};
}

/** @brief `co_await`: a value newer than @p by has seen; `container_empty` if the watch is closed and has none. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::changed_step<Reactor, T>>
changed(const Reactor &r RELOCO_LIFETIMEBOUND, async_watch_receiver<Reactor, T> &by RELOCO_LIFETIMEBOUND) noexcept {
  return {r, detail::changed_step<Reactor, T>(by), nullptr};
}
/** @brief `changed` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::changed_step<Reactor, T>>
changed(const Reactor &r RELOCO_LIFETIMEBOUND, async_watch_receiver<Reactor, T> &by RELOCO_LIFETIMEBOUND,
        const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r, detail::changed_step<Reactor, T>(by), std::addressof(cancel)};
}

/** @brief `co_await`: the next value for @p by; `capacity_exceeded` if some were lost before it (`take_missed`), and
 * `container_empty` once the channel is closed and everything was received. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::broadcast_step<Reactor, T>>
receive(const Reactor &r RELOCO_LIFETIMEBOUND, async_broadcast_receiver<Reactor, T> &by RELOCO_LIFETIMEBOUND) noexcept {
  return {r, detail::broadcast_step<Reactor, T>(by), nullptr};
}
/** @brief `receive` that also ends, with `operation_canceled`, when @p cancel is emitted. No value is lost. */
template <typename Reactor, typename T>
channel_awaiter<Reactor, detail::broadcast_step<Reactor, T>>
receive(const Reactor &r RELOCO_LIFETIMEBOUND, async_broadcast_receiver<Reactor, T> &by RELOCO_LIFETIMEBOUND,
        const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return {r, detail::broadcast_step<Reactor, T>(by), std::addressof(cancel)};
}

} // namespace reloco::io

namespace reloco {

template <typename Platform, typename Step>
struct RELOCO_UNSAFE("under a multi-threaded reactor the handler runs once, on whichever thread drives it, and "
                     "wait_sync's countdown orders it with the setup; what the step borrows is Sync and outlives the "
                     "awaiter; the coroutine it resumes was checked Send where it suspended (await_suspend requires "
                     "it, rule T4)")
    is_send<io::channel_awaiter<io::basic_reactor<Platform, io::multi_threaded>, Step>> : is_send<Step> {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
