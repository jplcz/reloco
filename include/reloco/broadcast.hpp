// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file broadcast.hpp
 * @brief `broadcast_channel<T>(capacity)`: every receiver gets every value, after Rust's `tokio::sync::broadcast`. The
 * calls block the thread, like those of `channel.hpp`.
 *
 * The channel keeps the last `capacity` values. Sending never waits, so a slow receiver cannot hold up the others: it
 * loses the oldest values instead, and is told so.
 *
 * @code
 * auto ends = reloco::broadcast_channel<event>(64);
 * auto &[tx, rx] = *ends;
 * auto rx2 = tx.subscribe();                                  // gets what is sent from here on
 * (void)tx.send(event::started);
 * for (;;) {
 *   auto e = rx.recv();
 *   if (e) handle(*e);
 *   else if (e.error() == error::capacity_exceeded) log_missed(rx.take_missed());
 *   else break;                                               // every sender is gone
 * }
 * @endcode
 *
 * Each receiver gets a copy, made with the channel locked, so `T` must be cheap and nothrow to copy: send a
 * `shared_ptr` to anything larger. A value stays in the channel until `capacity` newer ones have been sent.
 */

#include "condvar.hpp"
#include "default_allocator.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "guarded_mutex.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "shared_ptr.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class broadcast_sender;
template <typename T> class broadcast_receiver;

template <typename T>
[[nodiscard]] result<std::pair<broadcast_sender<T>, broadcast_receiver<T>>>
broadcast_channel(std::size_t capacity, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;

namespace detail {

template <typename T> struct RELOCO_OWNER broadcast_state {
  explicit broadcast_state(vector<optional<T>> storage) noexcept : slots(std::move(storage)) {}

  [[nodiscard]] optional<T> &slot(std::uint64_t number) & noexcept RELOCO_LIFETIMEBOUND {
    return slots[static_cast<std::size_t>(number % slots.size())];
  }

  vector<optional<T>> slots; // value number n is in slot n % slots.size()
  std::uint64_t next = 0;    // the number of the next value sent
  std::size_t senders = 0;
  std::size_t receivers = 0;
};

template <typename T> struct broadcast_shared {
  explicit broadcast_shared(vector<optional<T>> storage) noexcept : state(std::in_place, std::move(storage)) {}

  guarded_mutex<broadcast_state<T>> state;
  condvar sent;
};

} // namespace detail

/** @brief An end that sends. Copy it for more senders; the channel closes when the last is gone. */
template <typename T> class RELOCO_OWNER broadcast_sender : private detail::requires_explicit_send_sync {
public:
  broadcast_sender(const broadcast_sender &other) noexcept : shared_(other.shared_) { join(); }
  broadcast_sender(broadcast_sender &&) noexcept = default;
  broadcast_sender &operator=(broadcast_sender other) noexcept {
    shared_.swap(other.shared_);
    return *this;
  }
  ~broadcast_sender() {
    if (!shared_) {
      return;
    }
    const auto s = shared_->state.lock();
    if (--s->senders == 0) {
      shared_->sent.notify_all(s);
    }
  }

  /**
   * @brief Sends @p value to every current receiver and returns how many there are. Never waits.
   * `error::invalid_state`, dropping @p value, if there are none.
   */
  result<std::size_t> send(T value) const noexcept {
    optional<T> made(std::move(value)); // gets the value it pushes out, and ends after the lock
    auto s = shared_->state.lock();
    if (s->receivers == 0) {
      return reloco::unexpected(error::invalid_state);
    }
    using std::swap;
    swap(s->slot(s->next), made);
    ++s->next;
    shared_->sent.notify_all(s);
    return s->receivers;
  }

  /** @brief One more receiver, which gets the values sent from now on. */
  [[nodiscard]] broadcast_receiver<T> subscribe() const noexcept { return broadcast_receiver<T>(shared_); }

  [[nodiscard]] std::size_t receiver_count() const noexcept { return shared_->state.lock()->receivers; }

private:
  friend result<std::pair<broadcast_sender<T>, broadcast_receiver<T>>> broadcast_channel<T>(std::size_t,
                                                                                            allocator_ref) noexcept;

  explicit broadcast_sender(shared_ptr<detail::broadcast_shared<T>> shared) noexcept : shared_(std::move(shared)) {
    join();
  }

  void join() noexcept {
    if (shared_) {
      ++shared_->state.lock()->senders;
    }
  }

  shared_ptr<detail::broadcast_shared<T>> shared_;
};

/** @brief An end that receives every value sent since it was made. */
template <typename T> class RELOCO_OWNER broadcast_receiver : private detail::requires_explicit_send_sync {
public:
  broadcast_receiver(broadcast_receiver &&) noexcept = default;
  broadcast_receiver &operator=(broadcast_receiver &&other) noexcept {
    if (this != &other) {
      leave();
      shared_ = std::move(other.shared_);
      next_ = other.next_;
      missed_ = other.missed_;
    }
    return *this;
  }
  broadcast_receiver(const broadcast_receiver &) = delete;
  broadcast_receiver &operator=(const broadcast_receiver &) = delete;
  ~broadcast_receiver() { leave(); }

  /**
   * @brief Waits for the next value. `error::container_empty` once every sender is gone and nothing is left;
   * `error::capacity_exceeded` once after falling behind, and then the oldest value still there.
   */
  [[nodiscard]] result<T> recv() noexcept {
    return take(shared_->sent.wait_while(shared_->state.lock(), waiting{next_}), next_, missed_);
  }

  /** @brief As `recv`, but `error::timed_out` if nothing arrives within @p timeout. */
  [[nodiscard]] result<T> recv_timeout(duration timeout) noexcept {
    auto waited = shared_->sent.wait_timeout_while(shared_->state.lock(), timeout, waiting{next_});
    if (waited.timed_out) {
      return reloco::unexpected(error::timed_out);
    }
    return take(waited.guard, next_, missed_);
  }

  /** @brief As `recv`, but `error::try_again` instead of waiting. */
  [[nodiscard]] result<T> try_recv() noexcept {
    auto s = shared_->state.lock();
    if (waiting{next_}(*s)) {
      return reloco::unexpected(error::try_again);
    }
    return take(s, next_, missed_);
  }

  /** @brief How many values this receiver has lost by falling behind since the last call. */
  [[nodiscard]] std::uint64_t take_missed() noexcept { return std::exchange(missed_, 0); }

  /** @brief Another receiver, which gets the values sent from now on: not those still waiting for this one. */
  [[nodiscard]] broadcast_receiver resubscribe() const noexcept { return broadcast_receiver(shared_); }

private:
  friend class broadcast_sender<T>;
  friend result<std::pair<broadcast_sender<T>, broadcast_receiver<T>>> broadcast_channel<T>(std::size_t,
                                                                                            allocator_ref) noexcept;
  using guard_type = typename guarded_mutex<detail::broadcast_state<T>>::guard;

  struct waiting {
    std::uint64_t next;
    bool operator()(const detail::broadcast_state<T> &s) const noexcept { return s.next == next && s.senders != 0; }
  };

  explicit broadcast_receiver(shared_ptr<detail::broadcast_shared<T>> shared) noexcept : shared_(std::move(shared)) {
    const auto s = shared_->state.lock();
    ++s->receivers;
    next_ = s->next;
  }

  static result<T> take(const guard_type &s, std::uint64_t &next, std::uint64_t &missed) noexcept {
    const std::uint64_t behind = s->next - next;
    if (behind == 0) {
      return reloco::unexpected(error::container_empty);
    }
    if (behind > s->slots.size()) {
      const std::uint64_t lost = behind - s->slots.size();
      missed += lost;
      next += lost;
      return reloco::unexpected(error::capacity_exceeded);
    }
    const optional<T> &slot = s->slot(next);
    ++next;
    return *slot;
  }

  void leave() noexcept {
    if (shared_) {
      --shared_->state.lock()->receivers;
    }
  }

  shared_ptr<detail::broadcast_shared<T>> shared_;
  std::uint64_t next_ = 0;
  std::uint64_t missed_ = 0;
};

/** @brief Creates a channel that keeps the last @p capacity values; `error::invalid_argument` if that is 0. */
template <typename T>
[[nodiscard]] result<std::pair<broadcast_sender<T>, broadcast_receiver<T>>>
broadcast_channel(std::size_t capacity, allocator_ref alloc) noexcept {
  static_assert(std::is_nothrow_copy_constructible_v<T> && std::is_nothrow_move_constructible_v<T>,
                "broadcast_channel: every receiver copies the T, which must not fail: send a shared_ptr instead");
  if (capacity == 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  auto slots = vector<optional<T>>::try_allocate_sized(alloc, capacity);
  if (!slots) {
    return reloco::unexpected(slots.error());
  }
  auto shared = try_allocate_combined_shared<detail::broadcast_shared<T>>(alloc, std::move(*slots));
  if (!shared) {
    return reloco::unexpected(shared.error());
  }
  broadcast_receiver<T> rx(*shared);
  broadcast_sender<T> tx(std::move(*shared));
  return std::pair<broadcast_sender<T>, broadcast_receiver<T>>(std::move(tx), std::move(rx));
}

template <typename T>
struct RELOCO_UNSAFE("the shared state is reached only under its mutex, and its T is Send")
    is_send<broadcast_sender<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("every operation of a shared sender locks the channel's mutex, and its T is Send")
    is_sync<broadcast_sender<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("the shared state is reached only under its mutex, and its T is Send")
    is_send<broadcast_receiver<T>> : is_send<T> {};
template <typename T> struct is_sync<broadcast_receiver<T>> : std::false_type {};

} // namespace reloco
