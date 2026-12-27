// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file manual_platform.hpp
 * @brief `reloco::io::manual_platform`: a reactor platform driven by hand, with simulated time. For tests of
 * code built on the reactor, and a working example of a platform built on kernel-style wait objects.
 *
 * A `manual_source` stands for a kernel wait object (a Linux wait queue head, a FreeBSD knlist, a Haiku condition
 * variable). Watches hook onto it through an entry embedded in each watch, as a Linux `wait_queue_entry` would,
 * and `manual_source::set` wakes them the way a wake function does: by calling `notify` on each.
 *
 * Time is simulated. `now()` starts at a fixed instant and moves only when the test advances it, or when the
 * reactor waits with a deadline and nothing woke it: then the clock jumps to the deadline, so a test of a
 * ten-minute timeout runs instantly. A wait with no deadline and nothing to wake it calls the idle hook, where a
 * test can make a source ready, post a completion or stop the reactor; without a hook it fails with `timed_out`
 * (the reactor would otherwise sleep forever). The hook is lent for one call (`with_idle`), as Rust lends a closure
 * to `thread::scope`: it may borrow what the test builds from the reactor, which a hook kept in the reactor could
 * not outlive.
 *
 * @code
 * using reactor = reloco::io::basic_reactor<reloco::io::manual_platform>;
 * reactor r;
 * (void)r.open();
 * reloco::io::manual_source rx;
 * reactor::watch w;
 * w.on_ready([&](reloco::io::io_events ev) noexcept { ... });
 * (void)w.arm(r, &rx, reloco::io::interest::readable());
 * rx.set(reloco::io::io_events::readable());   // like a driver's interrupt handler waking the queue
 * (void)r.poll();                               // runs the callback
 * @endcode
 *
 * Single-threaded, like a single-threaded reactor: everything happens on the test's thread, except what the
 * reactor allows from anywhere (`post`, `notify`, `stop`), which ends in `interrupt`, an atomic flag.
 */

#include "../cell.hpp"
#include "../ptr.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

namespace reloco::io {

class manual_source;

struct manual_platform {
  using source_type = value_ptr<const manual_source>;
  static constexpr bool delivers_in_wait = false; // sources call notify(); wait() only sleeps
  static constexpr bool concurrent_control = true;

  struct backend_type {
    cell<reloco::instant> clock{reloco::instant() + duration::from_secs(1000)};
    std::atomic<bool> interrupted{false}; // interrupt() comes from any context
    std::size_t waits{0};

  private:
    friend struct manual_platform;
    // The hook with_idle lends, while its call runs: its address as an integer (Rust's `as usize`), which carries
    // no borrow, and the function that calls it as what it is. Zero outside with_idle.
    using idle_function = void (*)(std::uintptr_t) noexcept;
    cell<std::uintptr_t> idle_hook_{0};
    cell<idle_function> idle_call_{nullptr};
  };

  /**
   * @brief Runs @p body (typically `[&] { return r.run(); }`) with @p hook as the idle hook, called whenever the
   * reactor would sleep with nothing to wake it. The hook is lent for this call only, so it may borrow anything
   * that outlives the call: completions and guards built from the reactor included.
   */
  template <typename Hook, typename Body>
  static auto with_idle(const backend_type &b, Hook &hook, Body &&body) noexcept -> decltype(body()) {
    static_assert(std::is_nothrow_invocable_v<Hook &>, "manual_platform::with_idle: the hook must be noexcept");
    RELOCO_UNSAFE("the backend keeps hook's address only until this call returns, and hook outlives the call") {
      b.idle_hook_.set(reinterpret_cast<std::uintptr_t>(std::addressof(hook)));
    }
    b.idle_call_.set(&call_idle<Hook>);
    auto result = static_cast<Body &&>(body)();
    b.idle_hook_.set(0);
    b.idle_call_.set(nullptr);
    return result;
  }

  /** @brief A watch's hook into a source: the wait-queue entry. */
  struct RELOCO_POINTER watch_data {

    watch_data *next{nullptr};

    value_ptr<watch_base> watch{};
    value_ptr<const manual_source> source{};
    interest wanted{};
  };

  static result<void> open(backend_type &) noexcept { return {}; }
  static void close(backend_type &) noexcept {}
  static reloco::instant now(backend_type &b) noexcept { return b.clock.get(); }

  template <typename Watch>
  static result<void> attach(backend_type &, Watch &w, source_type source RELOCO_LIFETIME_CAPTURE_BY(w), interest what,
                             trigger how) noexcept;
  template <typename Watch> static result<void> modify(backend_type &, Watch &w, interest what, trigger) noexcept;
  template <typename Watch> static void detach(backend_type &, Watch &w) noexcept;
  template <typename Watch> static void repoll(backend_type &, Watch &w) noexcept;

  static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
    ++b.waits;
    if (b.interrupted.exchange(false, std::memory_order_acquire)) {
      return {};
    }
    if (deadline.has_value()) {
      if (b.clock.get() < *deadline) {
        b.clock.set(*deadline); // nothing woke us: sleep until the deadline
      }
      return {};
    }
    if (const auto idle = b.idle_call_.get(); idle != nullptr) {
      idle(b.idle_hook_.get());
      b.interrupted.store(false, std::memory_order_relaxed);
      return {};
    }
    return reloco::unexpected(error::timed_out);
  }

  static void interrupt(backend_type &b) noexcept { b.interrupted.store(true, std::memory_order_release); }

  /** @brief Moves the simulated clock forward by @p d. */
  static void advance(const backend_type &b, duration d) noexcept { b.clock.set(b.clock.get() + d); }

private:
  template <typename Hook> static void call_idle(std::uintptr_t hook) noexcept {
    RELOCO_UNSAFE("only with_idle stores this function, beside the address of a Hook its call still lends") {
      (*reinterpret_cast<Hook *>(hook))();
    }
  }
};

/**
 * @brief A wait object for `manual_platform`: level-triggered readiness that wakes the watches hooked onto it.
 *
 * Its operations are `const` (Rust's `&self`): the test changes it while the watches hooked onto it borrow it.
 */
class manual_source {
public:
  manual_source() noexcept = default;
  manual_source(const manual_source &) = delete;
  manual_source &operator=(const manual_source &) = delete;
  ~manual_source() { RELOCO_ASSERT(first_.get() == nullptr, "io: manual_source destroyed with watches attached"); }

  /** @brief Adds @p events to the source's state and wakes every hooked watch that asked for one of them. */
  void set(io_events events) const noexcept {
    state_.set(state_.get() | events);
    wake(events);
  }
  /** @brief Removes @p events from the source's state (no wakeup: readiness went away). */
  void clear(io_events events) const noexcept { state_.set(state_.get().without(events)); }
  /** @brief Wakes the hooked watches with @p events without changing the state (an edge, a one-off event). */
  void pulse(io_events events) const noexcept { wake(events); }

  [[nodiscard]] io_events state() const noexcept { return state_.get(); }
  [[nodiscard]] std::size_t hooked() const noexcept {
    std::size_t n = 0;
    // the watch list links only registered watches, each unlinked before it is destroyed

    RELOCO_UNSAFE("the watch list links only attached watches, each unlinked by detach before it goes away; "
                  "~manual_source asserts the list is empty") {
      for (const manual_platform::watch_data *e = first_.get(); e != nullptr; e = e->next) {
        ++n;
      }
    }

    return n;
  }

private:
  friend struct manual_platform;

  void wake(io_events events) const noexcept {
    // the watch list links only registered watches, each unlinked before it is destroyed

    RELOCO_UNSAFE("the watch list links only attached watches, each unlinked by detach before it goes away; "
                  "~manual_source asserts the list is empty") {
      for (manual_platform::watch_data *e = first_.get(); e != nullptr; e = e->next) {

        if (io_events::filter(events, e->wanted).any_of(events)) {
          e->watch->notify(events);
        }
      }
    }
  }

  void hook(manual_platform::watch_data &entry RELOCO_LIFETIME_CAPTURE_BY_THIS) const noexcept {
    RELOCO_UNSAFE("entry is an attached watch's data, linked once by attach") { entry.next = first_.get(); }
    first_.set(&entry);
  }
  void unhook(manual_platform::watch_data &entry) const noexcept {
    RELOCO_UNSAFE("the watch list links only attached watches, each unlinked by detach before it goes away; "
                  "~manual_source asserts the list is empty") {
      if (first_.get() == &entry) {
        first_.set(entry.next);
        entry.next = nullptr;
        return;
      }
      for (manual_platform::watch_data *e = first_.get(); e != nullptr; e = e->next) {
        if (e->next == &entry) {
          e->next = entry.next;
          entry.next = nullptr;
          return;
        }
      }
    }
  }

  cell<manual_platform::watch_data *> first_{nullptr};
  cell<io_events> state_{};
};

template <typename Watch>
result<void> manual_platform::attach(backend_type &, Watch &w, source_type source RELOCO_LIFETIME_CAPTURE_BY(w),
                                     interest what, trigger) noexcept {
  if (!source) {
    return reloco::unexpected(error::invalid_argument);
  }
  watch_base *const self = ptr::from_mut(static_cast<watch_base &>(w)); // holds no borrow of w
  watch_data &d = w.platform_data();
  d.watch = self;
  d.source = source;
  d.wanted = what;
  RELOCO_UNSAFE("source is not null (checked above) and is a source that ~manual_source asserts outlives its attached "
                "watches; d is linked once") {
    source->hook(d);
    const io_events ready = io_events::filter(source->state_.get(), what);
    if (!ready.empty()) {
      w.notify(ready); // already ready: level semantics
    }
    return {};
  }
}

template <typename Watch>
result<void> manual_platform::modify(backend_type &, Watch &w, interest what, trigger) noexcept {
  watch_data &d = w.platform_data();
  d.wanted = what;
  RELOCO_UNSAFE("the watch is attached (the platform interface's contract), so d.source is the source it attached to, "
                "which ~manual_source asserts outlives its watches") {
    const io_events ready = io_events::filter(d.source->state_.get(), what);
    if (!ready.empty()) {
      w.notify(ready);
    }
    return {};
  }
}

template <typename Watch> void manual_platform::detach(backend_type &, Watch &w) noexcept {
  watch_data &d = w.platform_data();
  const value_ptr<const manual_source> source = std::exchange(d.source, nullptr);
  if (source) {
    RELOCO_UNSAFE("source is not null (checked above) and d is linked into its list, as unhook requires") {
      source->unhook(d);
    }
  }
  d.watch = nullptr;
}

template <typename Watch> void manual_platform::repoll(backend_type &, Watch &w) noexcept {
  watch_data &d = w.platform_data();
  RELOCO_UNSAFE("the watch is attached (the platform interface's contract), so d.source is the source it attached to, "
                "which ~manual_source asserts outlives its watches") {
    const io_events ready = io_events::filter(d.source->state_.get(), d.wanted);
    if (!ready.empty()) {
      w.deliver(ready);
    }
  }
}

} // namespace reloco::io
