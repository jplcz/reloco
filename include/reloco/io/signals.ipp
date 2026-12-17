// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Definitions for signals.hpp: the process-wide signal registry and the signal handler.

#include "../array.hpp"
#include "../hint.hpp"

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

/** @brief Everything process-wide. Constant-initialized: ready before any handler can run. */
struct registry {
  array<slot_state, slot_count> slots{};
  // Under `lock`: how many slots have each signal, and the action to restore when none has it any more.
  pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  array<int, max_signal> users{};
  array<struct ::sigaction, max_signal> previous{};
};

static_assert(std::atomic<std::uint64_t>::is_always_lock_free && std::atomic<std::uint32_t>::is_always_lock_free &&
                  std::atomic<int>::is_always_lock_free,
              "io: signal handlers need lock-free atomics");

} // namespace impl

/** @brief The one registry of the process (shared by every translation unit). */
RELOCO_API impl::registry &the_registry() noexcept {
  // NOLINTNEXTLINE(reloco-mutable-global): every member is an atomic or is guarded by `lock`.
  static impl::registry r;
  RELOCO_UNSAFE("@@REASON@@") { return r; }
}

namespace impl {

// Only called with 0 < signo < max_signal (checked by every entry point and the handler).
[[nodiscard]] constexpr std::uint64_t bit(int signo) noexcept {
  // NOLINTNEXTLINE(reloco-narrowing-flow): 0 < signo < 64.
  return std::uint64_t{1} << static_cast<unsigned>(signo);
}

// NOLINTNEXTLINE(reloco-narrowing-flow): 0 < signo < 64.
[[nodiscard]] constexpr std::size_t index(int signo) noexcept { return static_cast<std::size_t>(signo); }

class RELOCO_POINTER lock_guard {
public:
  explicit lock_guard(pthread_mutex_t &m RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept : m_(&m) {
    RELOCO_UNSAFE("@@REASON@@") { (void)::pthread_mutex_lock(m_.get()); }
  }
  ~lock_guard() {
    RELOCO_UNSAFE("@@REASON@@") { (void)::pthread_mutex_unlock(m_.get()); }
  }
  lock_guard(const lock_guard &) = delete;
  lock_guard &operator=(const lock_guard &) = delete;

private:
  value_ptr<pthread_mutex_t> m_;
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
        RELOCO_UNSAFE("@@REASON@@") {
          s.counts[index(signo)].fetch_add(1, std::memory_order_release);
        } // count, then wake (see wait_op)
        RELOCO_UNSAFE("@@REASON@@") { wake->signal(); }
      }
    }
    s.users.fetch_sub(1, std::memory_order_seq_cst);
  }
  errno = saved;
}

/** @brief Lock held: installs the handler for @p signo, keeping the previous action. */
[[nodiscard]] inline result<void> install(registry &reg, int signo) noexcept {
  struct ::sigaction sa{};
  sa.sa_handler = &on_signal;
  sa.sa_flags = SA_RESTART; // interrupted system calls elsewhere in the program go on
  RELOCO_UNSAFE("@@REASON@@") {
    (void)sigemptyset(&sa.sa_mask); // unqualified: a macro on macOS
    if (::sigaction(signo, &sa, &reg.previous[index(signo)]) != 0) {
      return reloco::unexpected(detail::posix::last_error());
    }
  }
  return {};
}

/** @brief Lock held: puts back the action @p signo had before `install`. */
inline void restore(registry &reg, int signo) noexcept {
  RELOCO_UNSAFE("@@REASON@@") { (void)::sigaction(signo, &reg.previous[index(signo)], nullptr); }
}

/** @brief Lock held: removes @p signo from @p s if it has it. */
inline bool remove_locked(registry &reg, std::size_t slot, int signo) noexcept {
  RELOCO_UNSAFE("@@REASON@@") {
    slot_state &s = reg.slots[slot];
    const std::uint64_t old = s.mask.fetch_and(~bit(signo), std::memory_order_seq_cst);
    if ((old & bit(signo)) == 0) {
      return false;
    }
    s.counts[index(signo)].store(0, std::memory_order_relaxed);
    if (--reg.users[index(signo)] == 0) {
      restore(reg, signo);
    }
    return true;
  }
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
    RELOCO_UNSAFE("@@REASON@@") {
      if (reg.slots[i].wake.compare_exchange_strong(expected, &wake, std::memory_order_seq_cst)) {
        return i;
      }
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
    RELOCO_UNSAFE("@@REASON@@") { const impl::lock_guard g(reg.lock); }
    for (int signo = 1; signo < max_signal; ++signo) {
      (void)impl::remove_locked(reg, slot, signo);
    }
  }
  RELOCO_UNSAFE("@@REASON@@") {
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
  } // the slot is free again
}

RELOCO_API result<void> add(std::size_t slot, int signo) noexcept {
  if (!impl::valid_signal(signo)) {
    return reloco::unexpected(error::invalid_argument);
  }
  impl::registry &reg = the_registry();
  if (slot >= impl::slot_count) {
    return reloco::unexpected(error::invalid_state);
  }
  RELOCO_UNSAFE("@@REASON@@") {
    const impl::lock_guard g(reg.lock);
    if ((reg.slots[slot].mask.load(std::memory_order_relaxed) & impl::bit(signo)) != 0) {
      return {}; // already added
    }
    if (reg.users[impl::index(signo)] == 0) {
      if (const auto installed = impl::install(reg, signo); !installed) {
        return installed;
      }
    }
    ++reg.users[impl::index(signo)];
    reg.slots[slot].mask.fetch_or(impl::bit(signo), std::memory_order_seq_cst);
  }
  return {};
}

RELOCO_API result<void> remove(std::size_t slot, int signo) noexcept {
  if (signo <= 0 || signo >= max_signal || slot >= impl::slot_count) {
    return reloco::unexpected(error::not_found);
  }
  impl::registry &reg = the_registry();
  RELOCO_UNSAFE("@@REASON@@") { const impl::lock_guard g(reg.lock); }
  if (!impl::remove_locked(reg, slot, signo)) {
    return reloco::unexpected(error::not_found);
  }
  return {};
}

RELOCO_API optional<int> take(std::size_t slot) noexcept {
  if (slot >= impl::slot_count) {
    return nullopt;
  }
  RELOCO_UNSAFE("@@REASON@@") {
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
}

} // namespace reloco::io::detail::sig
