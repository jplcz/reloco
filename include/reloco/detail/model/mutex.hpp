// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once
// std-interop-file: only for tests on a hosted system, and reloco's own types are what it tests

/** @file mutex.hpp
 * @brief The mutexes and the condition variable of a program with `RELOCO_MODEL_CHECK`. While `model::explore` runs,
 * its engine decides who gets a lock and who is woken; else they spin, which is enough to set up a test.
 */

#include "../../atomic_context.hpp"
#include "../../duration.hpp"
#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../lifetime.hpp"
#include "../../unique_lock.hpp"
#include "engine.hpp"

namespace reloco::model::detail {

/** Locks of a program that explores nothing now. */
struct plain_lock {
  std::atomic<int> held{0}; // -1: exclusively
  std::atomic<unsigned> again{0};
  std::atomic<std::thread::id> owner{};

  bool take(bool shared, bool recursive) noexcept {
    if (recursive && owner.load() == std::this_thread::get_id()) {
      ++again;
      return true;
    }
    int now = held.load();
    if (shared ? now < 0 : now != 0) {
      return false;
    }
    if (!held.compare_exchange_strong(now, shared ? now + 1 : -1)) {
      return false;
    }
    if (!shared) {
      owner.store(std::this_thread::get_id());
    }
    return true;
  }
  void release(bool shared) noexcept {
    if (!shared && again.load() != 0) {
      --again;
      return;
    }
    if (shared) {
      --held;
    } else {
      owner.store({});
      held.store(0);
    }
  }
};

template <typename L> constexpr void lock_made(const L &l) noexcept {
  if (!std::is_constant_evaluated()) {
    with_engine([&](engine &e) { e.lock_made(address_of(l)); }, [] {});
  }
}
template <typename L> void lock(const L &l, bool shared, bool recursive, plain_lock &plain) noexcept {
  with_engine([&](engine &e) { e.lock(address_of(l), shared, recursive); },
              [&] {
                while (!plain.take(shared, recursive)) {
                  std::this_thread::yield();
                }
              });
}
template <typename L> bool try_lock(const L &l, bool shared, bool recursive, plain_lock &plain) noexcept {
  return with_engine([&](engine &e) { return e.try_lock(address_of(l), shared, recursive); },
                     [&] { return plain.take(shared, recursive); });
}
template <typename L> void unlock(const L &l, bool shared, plain_lock &plain) noexcept {
  with_engine([&](engine &e) { e.unlock(address_of(l), shared); }, [&] { plain.release(shared); });
}

} // namespace reloco::model::detail

namespace reloco {

/** @brief As that of `mutex.hpp`. */
class RELOCO_CAPABILITY("mutex") mutex {
public:
  constexpr mutex() noexcept { model::detail::lock_made(*this); }
  mutex(const mutex &) = delete;
  mutex &operator=(const mutex &) = delete;

  RELOCO_MIGHT_SLEEP void lock() const & noexcept RELOCO_ACQUIRE() { model::detail::lock(*this, false, false, plain_); }
  RELOCO_UNSAFE("the calling thread holds the lock: releasing a lock it does not hold is undefined behaviour, or lets "
                "another thread into the data the lock guards")
  void unlock() const & noexcept RELOCO_RELEASE() { model::detail::unlock(*this, false, plain_); }
  [[nodiscard]] bool try_lock() const & noexcept RELOCO_TRY_ACQUIRE(true) {
    return model::detail::try_lock(*this, false, false, plain_);
  }

private:
  RELOCO_UNSAFE("a lock, for when nothing is explored: its fields are atomic")
  mutable model::detail::plain_lock plain_;
};

/** @brief As that of `mutex.hpp`. */
class RELOCO_CAPABILITY("mutex") recursive_mutex {
public:
  constexpr recursive_mutex() noexcept { model::detail::lock_made(*this); }
  recursive_mutex(const recursive_mutex &) = delete;
  recursive_mutex &operator=(const recursive_mutex &) = delete;

  RELOCO_MIGHT_SLEEP void lock() const & noexcept RELOCO_ACQUIRE() { model::detail::lock(*this, false, true, plain_); }
  RELOCO_UNSAFE("the calling thread holds the lock: releasing a lock it does not hold is undefined behaviour, or lets "
                "another thread into the data the lock guards")
  void unlock() const & noexcept RELOCO_RELEASE() { model::detail::unlock(*this, false, plain_); }
  [[nodiscard]] bool try_lock() const & noexcept RELOCO_TRY_ACQUIRE(true) {
    return model::detail::try_lock(*this, false, true, plain_);
  }

private:
  RELOCO_UNSAFE("a lock, for when nothing is explored: its fields are atomic")
  mutable model::detail::plain_lock plain_;
};

/** @brief As that of `mutex.hpp`. */
class RELOCO_CAPABILITY("mutex") shared_mutex {
public:
  constexpr shared_mutex() noexcept { model::detail::lock_made(*this); }
  shared_mutex(const shared_mutex &) = delete;
  shared_mutex &operator=(const shared_mutex &) = delete;

  RELOCO_MIGHT_SLEEP void lock() const & noexcept RELOCO_ACQUIRE() { model::detail::lock(*this, false, false, plain_); }
  RELOCO_UNSAFE("the calling thread holds the lock: releasing a lock it does not hold is undefined behaviour, or lets "
                "another thread into the data the lock guards")
  void unlock() const & noexcept RELOCO_RELEASE() { model::detail::unlock(*this, false, plain_); }
  [[nodiscard]] bool try_lock() const & noexcept RELOCO_TRY_ACQUIRE(true) {
    return model::detail::try_lock(*this, false, false, plain_);
  }
  RELOCO_MIGHT_SLEEP void lock_shared() const & noexcept RELOCO_ACQUIRE_SHARED() {
    model::detail::lock(*this, true, false, plain_);
  }
  RELOCO_UNSAFE("the calling thread holds the lock: releasing a lock it does not hold is undefined behaviour, or lets "
                "another thread into the data the lock guards")
  void unlock_shared() const & noexcept RELOCO_RELEASE_SHARED() { model::detail::unlock(*this, true, plain_); }
  [[nodiscard]] bool try_lock_shared() const & noexcept RELOCO_TRY_ACQUIRE_SHARED(true) {
    return model::detail::try_lock(*this, true, false, plain_);
  }

private:
  RELOCO_UNSAFE("a lock, for when nothing is explored: its fields are atomic")
  mutable model::detail::plain_lock plain_;
};

/** @brief As that of `mutex.hpp`. Under the engine, nobody wakes for no reason, and a wait times out when nothing else
 * can happen, or as one of the preemptions. */
class condition_variable {
public:
  condition_variable() noexcept = default;
  condition_variable(const condition_variable &) = delete;
  condition_variable &operator=(const condition_variable &) = delete;

  [[nodiscard]] RELOCO_MIGHT_SLEEP result<void> wait(unique_lock<mutex> &locker) const & noexcept {
    if (!locker.owns_lock()) {
      return reloco::unexpected(error::not_locked);
    }
    (void)sleep(locker, false, duration{});
    return {};
  }
  template <typename Predicate>
  RELOCO_MIGHT_SLEEP result<void> wait(unique_lock<mutex> &locker, Predicate pred) const & noexcept {
    if (!locker.owns_lock()) {
      return reloco::unexpected(error::not_locked);
    }
    while (!pred()) {
      (void)sleep(locker, false, duration{});
    }
    return {};
  }
  template <typename Predicate>
  [[nodiscard]] RELOCO_MIGHT_SLEEP result<bool> wait_for(unique_lock<mutex> &locker, duration timeout,
                                                         Predicate pred) const & noexcept {
    if (!locker.owns_lock()) {
      return reloco::unexpected(error::not_locked);
    }
    while (!pred()) {
      if (!sleep(locker, true, timeout)) {
        break;
      }
    }
    return pred();
  }
  [[nodiscard]] RELOCO_MIGHT_SLEEP result<bool> wait_for(unique_lock<mutex> &locker,
                                                         duration timeout) const & noexcept {
    if (!locker.owns_lock()) {
      return reloco::unexpected(error::not_locked);
    }
    return sleep(locker, true, timeout);
  }

  void notify_one() const & noexcept { wake_up(false); }
  void notify_all() const & noexcept { wake_up(true); }

private:
  void wake_up(bool all) const noexcept {
    model::detail::with_engine([&](model::detail::engine &e) { e.wake_up(model::detail::address_of(*this), all); },
                               [] {});
  }
  // False if the time ran out.
  bool sleep(unique_lock<mutex> &locker, bool limited, duration timeout) const noexcept {
    return model::detail::with_engine(
        [&](model::detail::engine &e) {
          RELOCO_UNSAFE("the locker owns its mutex: the callers looked") {
            return e.condition_wait(model::detail::address_of(*this), model::detail::address_of(*locker.mutex()),
                                    limited, static_cast<std::uint64_t>(timeout.as_nanos()));
          }
        },
        [&] {
          RELOCO_UNSAFE("the locker owns its mutex: the callers looked, and it does again afterwards") {
            locker.mutex()->unlock();
            std::this_thread::yield();
            locker.mutex()->lock();
          }
          return true;
        });
  }
};

/** @brief As that of `mutex.hpp`: relocking and unlocking by another thread are errors. */
class RELOCO_CAPABILITY("mutex") error_checking_mutex {
public:
  error_checking_mutex() noexcept = default;
  error_checking_mutex(const error_checking_mutex &) = delete;
  error_checking_mutex &operator=(const error_checking_mutex &) = delete;

  [[nodiscard]] RELOCO_MIGHT_SLEEP result<void> lock() const & noexcept
      RELOCO_ACQUIRE() RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    if (owner_.load() == std::this_thread::get_id()) {
      return reloco::unexpected(error::deadlock);
    }
    mutex_.lock();
    owner_.store(std::this_thread::get_id());
    return {};
  }
  [[nodiscard]] result<void> unlock() const & noexcept RELOCO_RELEASE() RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    if (owner_.load() != std::this_thread::get_id()) {
      return reloco::unexpected(error::invalid_owner);
    }
    owner_.store({});
    RELOCO_UNSAFE("this thread is the owner") { mutex_.unlock(); }
    return {};
  }
  [[nodiscard]] bool try_lock() const & noexcept RELOCO_TRY_ACQUIRE(true) RELOCO_NO_THREAD_SAFETY_ANALYSIS {
    if (!mutex_.try_lock()) {
      return false;
    }
    owner_.store(std::this_thread::get_id());
    return true;
  }

private:
  mutex mutex_;
  mutable std::atomic<std::thread::id> owner_{};
};

} // namespace reloco
