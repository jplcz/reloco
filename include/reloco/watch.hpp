// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file watch.hpp
 * @brief `watch_channel<T>()`: one sender keeps a value up to date for many receivers, after Rust's
 * `tokio::sync::watch`. The calls block the thread, like those of `channel.hpp`.
 *
 * A receiver sees the latest value, not every value: use it for state (a configuration, a "shut down now" flag), and
 * `broadcast_channel` or `channel` for events that must not be missed.
 *
 * @code
 * auto ends = reloco::watch_channel<state>(state::starting);
 * auto &[tx, rx] = *ends;
 * // worker:
 * while (rx.changed()) {                       // waits; fails once the sender is gone
 *   const auto now = rx.borrow_and_update();
 *   apply(*now);
 * }
 * // owner: (void)tx.send(state::running);
 * @endcode
 */

#include "condvar.hpp"
#include "default_allocator.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "guarded_mutex.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "shared_ptr.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class watch_sender;
template <typename T> class watch_receiver;

template <typename T>
[[nodiscard]] result<std::pair<watch_sender<T>, watch_receiver<T>>>
watch_channel(T initial, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept;

namespace detail {

template <typename T> struct watch_state {
  explicit watch_state(T initial) noexcept : value(std::move(initial)) {}

  T value;
  std::uint64_t version = 0; // counts the values sent
  std::size_t receivers = 0;
  bool sender_alive = true;
};

template <typename T> struct watch_shared {
  explicit watch_shared(T initial) noexcept : state(std::in_place, std::move(initial)) {}

  guarded_mutex<watch_state<T>> state;
  condvar changed;
};

} // namespace detail

/**
 * @brief The current value, read in place. The channel is locked while this lives: the sender and the other receivers
 * wait, so keep it short, and do not use the same channel meanwhile.
 */
template <typename T> class [[nodiscard]] RELOCO_POINTER watch_ref {
public:
  [[nodiscard]] const T &operator*() const noexcept RELOCO_LIFETIMEBOUND { return guard_->value; }
  [[nodiscard]] const T *operator->() const noexcept RELOCO_LIFETIMEBOUND { return &guard_->value; }

private:
  friend class watch_sender<T>;
  friend class watch_receiver<T>;
  using guard_type = typename guarded_mutex<detail::watch_state<T>>::guard;

  explicit watch_ref(guard_type guard) noexcept : guard_(std::move(guard)) {}

  guard_type guard_;
};

/** @brief The end that sets the value. Dropping it closes the channel; receivers can still read the last value. */
template <typename T> class RELOCO_OWNER watch_sender : private detail::requires_explicit_send_sync {
public:
  watch_sender(watch_sender &&) noexcept = default;
  watch_sender &operator=(watch_sender &&other) noexcept {
    if (this != &other) {
      close();
      shared_ = std::move(other.shared_);
    }
    return *this;
  }
  watch_sender(const watch_sender &) = delete;
  watch_sender &operator=(const watch_sender &) = delete;
  ~watch_sender() { close(); }

  /** @brief Sets the value and wakes the receivers; `error::invalid_state`, dropping @p value, if there are none. */
  result<void> send(T value) const noexcept {
    // The old value ends up in the parameter, which is destroyed after the lock is released.
    auto s = shared_->state.lock();
    if (s->receivers == 0) {
      return reloco::unexpected(error::invalid_state);
    }
    publish(s, value);
    return {};
  }

  /** @brief Sets the value whether or not anyone listens, and returns the old one. */
  T send_replace(T value) const noexcept {
    {
      auto s = shared_->state.lock();
      publish(s, value);
    }
    return value;
  }

  /** @brief Changes the value in place, with `f(T &)`, and wakes the receivers. @p f runs with the channel locked. */
  template <typename F> void send_modify(F &&f) const noexcept {
    auto s = shared_->state.lock();
    std::invoke(std::forward<F>(f), s->value);
    ++s->version;
    shared_->changed.notify_all(s);
  }

  /** @brief The current value. */
  watch_ref<T> borrow() const & noexcept RELOCO_LIFETIMEBOUND { return watch_ref<T>(shared_->state.lock()); }

  /** @brief One more receiver, for which the current value counts as seen. */
  [[nodiscard]] watch_receiver<T> subscribe() const noexcept { return watch_receiver<T>(shared_); }

  [[nodiscard]] std::size_t receiver_count() const noexcept { return shared_->state.lock()->receivers; }

private:
  friend result<std::pair<watch_sender<T>, watch_receiver<T>>> watch_channel<T>(T, allocator_ref) noexcept;
  using guard_type = typename guarded_mutex<detail::watch_state<T>>::guard;

  explicit watch_sender(shared_ptr<detail::watch_shared<T>> shared) noexcept : shared_(std::move(shared)) {}

  // Exchanges the value with the channel's.
  void publish(const guard_type &s, T &value) const noexcept {
    using std::swap;
    swap(s->value, value);
    ++s->version;
    shared_->changed.notify_all(s);
  }

  void close() noexcept {
    if (!shared_) {
      return;
    }
    auto s = shared_->state.lock();
    s->sender_alive = false;
    shared_->changed.notify_all(s);
  }

  shared_ptr<detail::watch_shared<T>> shared_;
};

/** @brief An end that reads the value and waits for the next. Each remembers which value it saw last. */
template <typename T> class RELOCO_OWNER watch_receiver : private detail::requires_explicit_send_sync {
public:
  watch_receiver(watch_receiver &&) noexcept = default;
  watch_receiver &operator=(watch_receiver &&other) noexcept {
    if (this != &other) {
      leave();
      shared_ = std::move(other.shared_);
      seen_ = other.seen_;
    }
    return *this;
  }
  watch_receiver(const watch_receiver &) = delete;
  watch_receiver &operator=(const watch_receiver &) = delete;
  ~watch_receiver() { leave(); }

  /** @brief Another receiver that has seen what this one has. */
  [[nodiscard]] watch_receiver clone() const noexcept {
    watch_receiver made(shared_);
    made.seen_ = seen_;
    return made;
  }

  /** @brief The current value, which does not count as seen: `changed` still returns for it. */
  watch_ref<T> borrow() const & noexcept RELOCO_LIFETIMEBOUND { return watch_ref<T>(shared_->state.lock()); }

  /** @brief The current value, which counts as seen from now on. */
  watch_ref<T> borrow_and_update() & noexcept RELOCO_LIFETIMEBOUND {
    auto s = shared_->state.lock();
    seen_ = s->version;
    return watch_ref<T>(std::move(s));
  }

  /** @brief Whether there is a value this receiver has not seen; `error::container_empty` if the sender is gone. */
  [[nodiscard]] result<bool> has_changed() const noexcept {
    const auto s = shared_->state.lock();
    if (s->version == seen_ && !s->sender_alive) {
      return reloco::unexpected(error::container_empty);
    }
    return s->version != seen_;
  }

  /**
   * @brief Waits for a value this receiver has not seen, which then counts as seen; at once if there is one.
   * `error::container_empty` if the sender is gone and there is none.
   */
  [[nodiscard]] result<void> changed() noexcept {
    return update(shared_->changed.wait_while(shared_->state.lock(), waiting{seen_}), seen_);
  }

  /** @brief As `changed`, but `error::timed_out` if that takes longer than @p timeout. */
  [[nodiscard]] result<void> changed_timeout(duration timeout) noexcept {
    auto waited = shared_->changed.wait_timeout_while(shared_->state.lock(), timeout, waiting{seen_});
    if (waited.timed_out) {
      return reloco::unexpected(error::timed_out);
    }
    return update(waited.guard, seen_);
  }

private:
  friend class watch_sender<T>;
  friend result<std::pair<watch_sender<T>, watch_receiver<T>>> watch_channel<T>(T, allocator_ref) noexcept;
  using guard_type = typename guarded_mutex<detail::watch_state<T>>::guard;

  struct waiting {
    std::uint64_t seen;
    bool operator()(const detail::watch_state<T> &s) const noexcept { return s.version == seen && s.sender_alive; }
  };

  explicit watch_receiver(shared_ptr<detail::watch_shared<T>> shared) noexcept : shared_(std::move(shared)) {
    const auto s = shared_->state.lock();
    ++s->receivers;
    seen_ = s->version;
  }

  static result<void> update(const guard_type &s, std::uint64_t &seen) noexcept {
    if (s->version == seen) {
      return reloco::unexpected(error::container_empty);
    }
    seen = s->version;
    return {};
  }

  void leave() noexcept {
    if (shared_) {
      --shared_->state.lock()->receivers;
    }
  }

  shared_ptr<detail::watch_shared<T>> shared_;
  std::uint64_t seen_ = 0;
};

/** @brief Creates a channel that holds @p initial, which counts as seen by the first receiver. */
template <typename T>
[[nodiscard]] result<std::pair<watch_sender<T>, watch_receiver<T>>> watch_channel(T initial,
                                                                                  allocator_ref alloc) noexcept {
  static_assert(std::is_nothrow_move_constructible_v<T> && std::is_nothrow_swappable_v<T>,
                "watch_channel: T must be nothrow move constructible and swappable");
  auto shared = try_allocate_combined_shared<detail::watch_shared<T>>(alloc, std::move(initial));
  if (!shared) {
    return reloco::unexpected(shared.error());
  }
  watch_receiver<T> rx(*shared);
  watch_sender<T> tx(std::move(*shared));
  return std::pair<watch_sender<T>, watch_receiver<T>>(std::move(tx), std::move(rx));
}

// Reading in place happens under the channel's mutex, one thread at a time, so T need only be Send.
template <typename T>
struct RELOCO_UNSAFE("the shared state is reached only under its mutex, and its T is Send")
    is_send<watch_sender<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("every operation of a shared sender locks the channel's mutex, and its T is Send")
    is_sync<watch_sender<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("the shared state is reached only under its mutex, and its T is Send")
    is_send<watch_receiver<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("const operations lock the channel's mutex and only read seen_, and its T is Send")
    is_sync<watch_receiver<T>> : is_send<T> {};

} // namespace reloco
