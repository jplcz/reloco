// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file oneshot.hpp
 * @brief `oneshot_channel<T>()`: a channel that carries exactly one value
 * from one sender to one receiver, like Rust's `tokio::sync::oneshot`.
 *
 * Why: handing a single result back (the answer to a request, a completion
 * notice from a worker) does not need a queue. A one-slot channel needs one
 * allocation, never grows, and the receiver can wait for it without polling.
 *
 * How:
 * @code
 * auto ends = reloco::oneshot_channel<int>();
 * auto &[tx, rx] = *ends;
 * // worker thread:  (void)std::move(tx).send(42);
 * auto value = rx.recv();   // blocks; result<int>
 * @endcode
 *
 * `send` consumes the sender, so a second send cannot be written. If the
 * sender is dropped without sending, `recv` stops waiting and fails with
 * `error::container_empty` (Rust's `RecvError`) instead of blocking forever.
 * If the receiver is dropped first, `send` fails with `error::invalid_state`
 * and the value is lost, so the sender knows nobody is listening.
 *
 * A bounded multi-producer queue already exists as `sync_channel`.
 */

#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "mutex.hpp"
#include "optional.hpp"
#include "send_sync.hpp"
#include "shared_ptr.hpp"

#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class oneshot_sender;
template <typename T> class oneshot_receiver;

template <typename T>
[[nodiscard]] result<std::pair<oneshot_sender<T>, oneshot_receiver<T>>>
oneshot_channel(allocator_ref alloc = default_allocator()) noexcept;

namespace detail {

/** @brief State shared by the two ends, guarded by `guard`. */
// NOLINTNEXTLINE(reloco-pointer-annotation): shared state owned through an atomically refcounted shared_ptr.
template <typename T> struct oneshot_shared {
  mutex guard;
  condition_variable ready;
  optional<T> value RELOCO_GUARDED_BY(guard);
  bool sender_alive RELOCO_GUARDED_BY(guard) = true;
  bool receiver_alive RELOCO_GUARDED_BY(guard) = true;
};

} // namespace detail

/** @brief The sending end: can deliver one value, once. */
template <typename T> class RELOCO_OWNER oneshot_sender : private detail::requires_explicit_send_sync {
public:
  oneshot_sender(oneshot_sender &&) noexcept = default;
  oneshot_sender &operator=(oneshot_sender &&other) noexcept {
    if (this != &other) {
      close();
      shared_ = std::move(other.shared_);
    }
    return *this;
  }
  oneshot_sender(const oneshot_sender &) = delete;
  oneshot_sender &operator=(const oneshot_sender &) = delete;

  ~oneshot_sender() noexcept { close(); }

  /**
   * @brief Delivers @p value and consumes the sender. Fails with
   * `error::invalid_state` if the receiver was already dropped (the value is
   * then discarded).
   */
  [[nodiscard]] result<void> send(T value) && noexcept {
    auto shared = std::move(shared_);
    unique_lock<mutex> lock(shared->guard);
    shared->sender_alive = false;
    if (!shared->receiver_alive) {
      return reloco::unexpected(error::invalid_state);
    }
    shared->value.emplace(std::move(value));
    shared->ready.notify_one(); // Notified while the mutex is held, as kernel-style code requires.
    return result<void>();
  }

private:
  friend result<std::pair<oneshot_sender<T>, oneshot_receiver<T>>> oneshot_channel<T>(allocator_ref) noexcept;

  explicit oneshot_sender(shared_ptr<detail::oneshot_shared<T>> shared) noexcept : shared_(std::move(shared)) {}

  void close() noexcept {
    if (!shared_) {
      return;
    }
    unique_lock<mutex> lock(shared_->guard);
    shared_->sender_alive = false;
    shared_->ready.notify_one();
  }

  shared_ptr<detail::oneshot_shared<T>> shared_;
};

/** @brief The receiving end: waits for the single value. */
template <typename T> class RELOCO_OWNER oneshot_receiver : private detail::requires_explicit_send_sync {
public:
  oneshot_receiver(oneshot_receiver &&) noexcept = default;
  oneshot_receiver &operator=(oneshot_receiver &&other) noexcept {
    if (this != &other) {
      close();
      shared_ = std::move(other.shared_);
    }
    return *this;
  }
  oneshot_receiver(const oneshot_receiver &) = delete;
  oneshot_receiver &operator=(const oneshot_receiver &) = delete;

  ~oneshot_receiver() noexcept { close(); }

  /**
   * @brief Blocks until the value arrives. Fails with `error::container_empty`
   * if the sender was dropped without sending, or if the value was already
   * taken by an earlier call.
   */
  [[nodiscard]] result<T> recv() noexcept {
    unique_lock<mutex> lock(shared_->guard);
    auto waited = shared_->ready.wait(lock, [this] { return shared_->value.has_value() || !shared_->sender_alive; });
    if (!waited) {
      return reloco::unexpected(waited.error());
    }
    return take();
  }

  /**
   * @brief Like `recv`, but fails with `error::timed_out` if nothing arrives
   * within @p timeout.
   */
  [[nodiscard]] result<T> recv_timeout(duration timeout) noexcept {
    unique_lock<mutex> lock(shared_->guard);
    auto waited =
        shared_->ready.wait_for(lock, timeout, [this] { return shared_->value.has_value() || !shared_->sender_alive; });
    if (!waited) {
      return reloco::unexpected(waited.error());
    }
    if (!*waited) {
      return reloco::unexpected(error::timed_out);
    }
    return take();
  }

  /**
   * @brief Never blocks: `error::try_again` if the sender is alive but has not
   * sent yet, `error::container_empty` if no value will ever arrive.
   */
  [[nodiscard]] result<T> try_recv() noexcept {
    unique_lock<mutex> lock(shared_->guard);
    if (!shared_->value.has_value() && shared_->sender_alive) {
      return reloco::unexpected(error::try_again);
    }
    return take();
  }

private:
  friend result<std::pair<oneshot_sender<T>, oneshot_receiver<T>>> oneshot_channel<T>(allocator_ref) noexcept;

  explicit oneshot_receiver(shared_ptr<detail::oneshot_shared<T>> shared) noexcept : shared_(std::move(shared)) {}

  // Caller holds shared_->guard.
  result<T> take() noexcept RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    if (!shared_->value.has_value()) {
      return reloco::unexpected(error::container_empty);
    }
    result<T> out(std::move(*shared_->value));
    shared_->value.reset();
    return out;
  }

  void close() noexcept {
    if (!shared_) {
      return;
    }
    unique_lock<mutex> lock(shared_->guard);
    shared_->receiver_alive = false;
  }

  shared_ptr<detail::oneshot_shared<T>> shared_;
};

/**
 * @brief Creates a connected sender/receiver pair that carries one `T`.
 * `T` must be nothrow move constructible.
 */
template <typename T>
[[nodiscard]] result<std::pair<oneshot_sender<T>, oneshot_receiver<T>>> oneshot_channel(allocator_ref alloc) noexcept {
  static_assert(std::is_nothrow_move_constructible_v<T>, "oneshot_channel: T must be nothrow move constructible");
  auto shared = try_allocate_combined_shared<detail::oneshot_shared<T>>(alloc);
  if (!shared) {
    return reloco::unexpected(shared.error());
  }
  oneshot_sender<T> tx(*shared);
  oneshot_receiver<T> rx(std::move(*shared));
  return std::pair<oneshot_sender<T>, oneshot_receiver<T>>(std::move(tx), std::move(rx));
}

template <typename T>
struct RELOCO_UNSAFE("the shared slot is handed over through its atomic state, and the T it sends is Send")
    is_send<oneshot_sender<T>> : is_send<T> {};
template <typename T> struct is_sync<oneshot_sender<T>> : std::false_type {};
template <typename T>
struct RELOCO_UNSAFE("the shared slot is handed over through its atomic state, and the T it receives is Send")
    is_send<oneshot_receiver<T>> : is_send<T> {};
template <typename T> struct is_sync<oneshot_receiver<T>> : std::false_type {};

} // namespace reloco
