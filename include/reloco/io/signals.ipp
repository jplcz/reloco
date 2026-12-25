// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Definitions for signals.hpp: the process-wide signal registry and the signal handler.

#include "../array.hpp"
#include "../hint.hpp"
#include "../unsafe_cell.hpp"

#include <atomic>
#include <cerrno>
#include <cstdint>

#include <pthread.h>
#include <signal.h>

namespace reloco::io::detail::sig {

namespace impl {

inline constexpr std::size_t slot_count = RELOCO_IO_MAX_SIGNAL_SETS;
static_assert(slot_count > 0, "io: RELOCO_IO_MAX_SIGNAL_SETS must be at least 1");

/**
 * @brief One signal set's registration. The handler reads it without locks: `mask` says which signals count,
 * `counts` holds occurrences not yet taken, and `wake` is the set's descriptor. `users` counts handlers inside the
 * slot, so `detach` can wait for them before the set (and its descriptor) goes away.
 */
struct slot_state {

  std::atomic<posix_wakeup *> wake{nullptr};

  std::atomic<std::uint64_t> mask{0};
  std::atomic<int> users{0};
  array<std::atomic<std::uint32_t>, max_signal> counts{};
};

/** @brief What the registry's lock guards: how many slots have each signal, and the action to restore when none
 * has it any more. */
struct locked_state {
  array<int, max_signal> users{};
  array<struct ::sigaction, max_signal> previous{};
};

class lock_guard;

/**
 * @brief The registry's lock and the state it guards (Rust's `Mutex<locked_state>`): a statically initialized
 * pthread mutex, never destroyed, so that static destructors running later may still detach. The state is reached
 * only through a `lock_guard`.
 */
class RELOCO_SYNC RELOCO_UNSAFE("Rust's `unsafe impl Sync for Mutex<T>`: m_ is a pthread mutex, which synchronizes "
                                "itself, and state_ changes only under it, through the lock_guard") registry_mutex {
  friend class lock_guard;

  void lock() const noexcept {
    RELOCO_UNSAFE("m_ is a mutex initialized with the object (PTHREAD_MUTEX_INITIALIZER), never destroyed") {
      (void)::pthread_mutex_lock(&m_);
    }
  }
  void unlock() const noexcept {
    RELOCO_UNSAFE("only lock_guard calls this, once, after its own lock() on the same mutex") {
      (void)::pthread_mutex_unlock(&m_);
    }
  }

  RELOCO_UNSAFE("a lock: the guard locks and unlocks it through shared access, and its own operations synchronize")
  mutable pthread_mutex_t m_ = PTHREAD_MUTEX_INITIALIZER;
  // Changed through shared access only under the lock, which the guard holds (Rust's Mutex<T> holds an UnsafeCell).
  unsafe_cell<locked_state> state_;
};

/** @brief Everything process-wide. Constant-initialized: ready before any handler can run. */
struct registry {
  array<slot_state, slot_count> slots{};
  registry_mutex lock;
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free &&
                  std::atomic<int>::is_always_lock_free,
              "io: signal handlers need lock-free atomics");

} // namespace impl

/** @brief The one registry of the process (shared by every translation unit). */
RELOCO_API impl::registry &the_registry() noexcept {
  // Constant-initialized, alive until exit, and Sync: every member is an atomic or is guarded by `lock`.
  static impl::registry r;
  return r;
}

namespace impl {

// Only called with 0 < signo < max_signal (checked by every entry point and the handler).
[[nodiscard]] constexpr std::uint64_t bit(int signo) noexcept {
  // 0 < signo < 64.
  return std::uint64_t{1} << static_cast<unsigned>(signo);
}

// 0 < signo < 64.
[[nodiscard]] constexpr std::size_t index(int signo) noexcept { return static_cast<std::size_t>(signo); }

/** @brief Holds the registry's lock and hands out the state it guards (Rust's `MutexGuard`). */
class RELOCO_POINTER lock_guard {
public:
  explicit lock_guard(const registry_mutex &m RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept : m_(&m) {
    RELOCO_UNSAFE("m_ was just taken from m, which this guard captures and which outlives it") { m_->lock(); }
  }
  ~lock_guard() {
    RELOCO_UNSAFE("m_ is the mutex this guard locked in its constructor and captures; unlocked once, here") {
      m_->unlock();
    }
  }
  lock_guard(const lock_guard &) = delete;
  lock_guard &operator=(const lock_guard &) = delete;

  [[nodiscard]] locked_state &state() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this guard holds m_'s lock, and the state is reached only through the guard that holds it") {
      return m_->state_.get();
    }
  }

private:
  value_ptr<const registry_mutex> m_;
};

/** @brief The signal handler: async-signal-safe throughout (lock-free atomics and `write`). */
inline void on_signal(int signo) noexcept {
  if (signo <= 0 || signo >= max_signal) {
    return;
  }
  const int saved = errno;
  registry &reg = the_registry();
  for (slot_state &s : reg.slots) {
    // seq_cst pairs with detach(): either detach sees this handler in `users`, or this handler sees `wake` cleared.
    s.users.fetch_add(1, std::memory_order_seq_cst);
    if ((s.mask.load(std::memory_order_seq_cst) & bit(signo)) != 0) {
      // a slot points to a live posix_wakeup while users is above zero; release waits for users to drop

      posix_wakeup *wake = s.wake.load(std::memory_order_seq_cst);
      if (wake != nullptr) {
        s.counts[index(signo)].fetch_add(1, std::memory_order_release);
        // count, then wake (see wait_op)
        RELOCO_UNSAFE("wake is the slot's live wakeup: detach clears wake and waits for users (counted above) to drop "
                      "before the wakeup can go") {
          wake->signal();
        }
      }
    }
    s.users.fetch_sub(1, std::memory_order_seq_cst);
  }
  errno = saved;
}

/** @brief Lock held: installs the handler for @p signo, keeping the previous action. */
[[nodiscard]] inline result<void> install(locked_state &st, int signo) noexcept {
  struct ::sigaction sa{};
  sa.sa_handler = &on_signal;
  sa.sa_flags = SA_RESTART; // interrupted system calls elsewhere in the program go on
  RELOCO_UNSAFE("sa and the previous slot are valid sigaction objects; 0 < signo < max_signal (callers validate), and "
                "the lock is held") {
    (void)sigemptyset(&sa.sa_mask); // unqualified: a macro on macOS
    if (::sigaction(signo, &sa, &st.previous[index(signo)]) != 0) {
      return reloco::unexpected(detail::posix::last_error());
    }
  }
  return {};
}

/** @brief Lock held: puts back the action @p signo had before `install`. */
inline void restore(const locked_state &st, int signo) noexcept {
  RELOCO_UNSAFE("the previous slot holds the action install saved for signo; the lock is held") {
    (void)::sigaction(signo, &st.previous[index(signo)], nullptr);
  }
}

/** @brief Lock held: removes @p signo from @p s if it has it. */
inline bool remove_locked(slot_state &s, locked_state &st, int signo) noexcept {
  const std::uint64_t old = s.mask.fetch_and(~bit(signo), std::memory_order_seq_cst);
  if ((old & bit(signo)) == 0) {
    return false;
  }
  s.counts[index(signo)].store(0, std::memory_order_relaxed);
  if (--st.users[index(signo)] == 0) {
    restore(st, signo);
  }
  return true;
}

[[nodiscard]] inline bool valid_signal(int signo) noexcept {
  return signo > 0 && signo < max_signal && signo != SIGKILL && signo != SIGSTOP;
}

} // namespace impl

RELOCO_API result<std::size_t> attach(posix_wakeup &wake) noexcept {
  impl::registry &reg = the_registry();
  for (std::size_t i = 0; i < impl::slot_count; ++i) {
    // the wakeup stays alive until release clears the slot and waits out its users

    posix_wakeup *expected = nullptr;
    if (reg.slots[i].wake.compare_exchange_strong(expected, &wake, std::memory_order_seq_cst)) {
      return i;
    }
  }
  return reloco::unexpected(error::capacity_exceeded);
}

RELOCO_API void detach(std::size_t slot) noexcept {
  impl::registry &reg = the_registry();
  if (slot >= impl::slot_count) {
    return;
  }
  {
    impl::lock_guard g(reg.lock);
    for (int signo = 1; signo < max_signal; ++signo) {
      (void)impl::remove_locked(reg.slots[slot], g.state(), signo);
    }
  }
  impl::slot_state &s = reg.slots[slot];
  // No handler may still be using the wakeup when this returns: the set (and its descriptor) goes away next.
  // A handler on this slot sees the cleared mask, or is counted in `users` and is waited for here.
  while (s.users.load(std::memory_order_seq_cst) != 0) {
    hint::spin_loop();
  }
  for (auto &c : s.counts) {
    c.store(0, std::memory_order_relaxed);
  }
  s.wake.store(nullptr, std::memory_order_seq_cst);
  // the slot is free again
}

RELOCO_API result<void> add(std::size_t slot, int signo) noexcept {
  if (!impl::valid_signal(signo)) {
    return reloco::unexpected(error::invalid_argument);
  }
  impl::registry &reg = the_registry();
  if (slot >= impl::slot_count) {
    return reloco::unexpected(error::invalid_state);
  }
  impl::lock_guard g(reg.lock);
  impl::locked_state &st = g.state();
  if ((reg.slots[slot].mask.load(std::memory_order_relaxed) & impl::bit(signo)) != 0) {
    return {}; // already added
  }
  if (st.users[impl::index(signo)] == 0) {
    if (const auto installed = impl::install(st, signo); !installed) {
      return installed;
    }
  }
  ++st.users[impl::index(signo)];
  reg.slots[slot].mask.fetch_or(impl::bit(signo), std::memory_order_seq_cst);
  return {};
}

RELOCO_API result<void> remove(std::size_t slot, int signo) noexcept {
  if (signo <= 0 || signo >= max_signal || slot >= impl::slot_count) {
    return reloco::unexpected(error::not_found);
  }
  impl::registry &reg = the_registry();
  impl::lock_guard g(reg.lock);
  if (!impl::remove_locked(reg.slots[slot], g.state(), signo)) {
    return reloco::unexpected(error::not_found);
  }
  return {};
}

RELOCO_API optional<int> take(std::size_t slot) noexcept {
  if (slot >= impl::slot_count) {
    return nullopt;
  }
  impl::slot_state &s = the_registry().slots[slot];
  for (int signo = 1; signo < max_signal; ++signo) {

    std::atomic<std::uint32_t> &c = s.counts[impl::index(signo)];
    std::uint32_t n = c.load(std::memory_order_acquire);
    while (n != 0) {
      if (c.compare_exchange_weak(n, n - 1, std::memory_order_acq_rel)) {
        return optional<int>(signo);
      }
    }
  }
  return nullopt;
}

} // namespace reloco::io::detail::sig
