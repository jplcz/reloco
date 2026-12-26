// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tracer.hpp
 * @brief Watching a reactor work: which handlers take long and hold up everything else, and which operations never
 * end.
 *
 * @code
 * io::stall_detector<256> stalls(reloco::duration::from_millis(20));
 * stalls.on_slow_handler([](const io::traced_handler &h) noexcept { log(h.object, h.took); });
 * r.set_tracer(stalls);                                    // before the reactor runs
 * ...
 * stalls.for_each_wait(r.now(), reloco::duration::from_secs(60), [](const io::traced_wait &w) noexcept {
 *   log(w.object, w.fd, w.waited);                         // from a timer, or another thread
 * });
 * @endcode
 *
 * A `reactor_tracer` of your own gets every event instead. An object is named by its address: that of the timer or
 * completion, or for an operation, one within its operation object or coroutine frame. Without a tracer a reactor
 * does no more than check that there is none.
 */

#include "../array.hpp"
#include "../duration.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "events.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::io {

/** @brief What a traced handler belongs to. */
enum class traced_kind : unsigned char {
  watch,       ///< A `watch`, and so any operation that waits for a descriptor, handle or request.
  completion,  ///< A `completion`, and so the end of most operations, and coroutines being resumed.
  timer,       ///< A `timer`.
  poller,      ///< A `poller`.
  cancel_slot, ///< A `cancel_slot`.
  other
};

/** @brief A handler that has run. */
struct traced_handler {
  traced_kind kind{traced_kind::other};
  std::uintptr_t object{0}; ///< The address of the object it belongs to, which may be gone.
  duration took{};
};

/** @brief A watch waiting for its source to be ready, or its request to be done. */
struct traced_wait {
  std::uintptr_t object{0};
  int fd{-1}; ///< The descriptor; -1 if the platform has none.
  duration waited{};
};

/**
 * @brief Gets a reactor's events (`basic_reactor::set_tracer`). Override what is needed. Its functions run on the
 * threads of the reactor, on several at once if there are several.
 */
class reactor_tracer {
public:
  reactor_tracer(const reactor_tracer &) = delete;
  reactor_tracer &operator=(const reactor_tracer &) = delete;

  /** @brief A handler is about to run on this thread. */
  virtual void handler_begins(traced_kind, std::uintptr_t /*object*/, reloco::instant /*at*/) const noexcept {}
  /** @brief It has returned. Its object may be gone, and even another one be at its address. */
  virtual void handler_ends(const traced_handler &, reloco::instant /*at*/) const noexcept {}
  /** @brief A watch was armed. Holds the reactor's lock: use neither the reactor nor its objects here. */
  virtual void wait_begins(std::uintptr_t /*object*/, int /*fd*/, reloco::instant /*at*/) const noexcept {}
  /** @brief It has fired or was cancelled. As `wait_begins`. */
  virtual void wait_ends(std::uintptr_t /*object*/) const noexcept {}

protected:
  reactor_tracer() noexcept = default;
  ~reactor_tracer() = default; // never destroyed through this
};

namespace detail {

/** @brief What goes on, by the address of an object, in a table without locks. Nothing waits; an entry that finds no
 * place is left out. */
template <std::size_t N> class trace_table {
  static_assert(N != 0 && (N & (N - 1)) == 0, "io: a stall_detector's size is a power of two");

public:
  /** @brief Times are in milliseconds and wrap around, as 64-bit atomics are not everywhere. */
  [[nodiscard]] static std::uint32_t stamp(reloco::instant at) noexcept {
    return static_cast<std::uint32_t>(at.duration_since(reloco::instant()).as_millis());
  }

  void add(std::uintptr_t object, int value, reloco::instant at) const noexcept {
    for (std::size_t i = 0; i < N; ++i) {
      const entry &e = entries_[(slot_of(object) + i) % N];
      std::uintptr_t none = 0;
      if (e.object.load(std::memory_order_relaxed) == 0 &&
          e.object.compare_exchange_strong(none, claimed, std::memory_order_acq_rel, std::memory_order_relaxed)) {
        e.value.store(value, std::memory_order_relaxed);
        e.since.store(stamp(at), std::memory_order_relaxed);
        e.object.store(object, std::memory_order_release);
        return;
      }
    }
    left_out_.fetch_add(1, std::memory_order_relaxed);
  }

  void remove(std::uintptr_t object) const noexcept {
    for (std::size_t i = 0; i < N; ++i) {
      const entry &e = entries_[(slot_of(object) + i) % N];
      if (e.object.load(std::memory_order_relaxed) == object) {
        e.object.store(0, std::memory_order_release);
        return;
      }
    }
  }

  /** @brief Calls `visit(object, value, age in ms)` for each entry. */
  template <typename Visit> void each(reloco::instant now, Visit &&visit) const noexcept {
    const std::uint32_t at = stamp(now);
    for (const entry &e : entries_) {
      const std::uintptr_t object = e.object.load(std::memory_order_acquire);
      const int value = e.value.load(std::memory_order_relaxed);
      const std::uint32_t since = e.since.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      if (object > claimed && e.object.load(std::memory_order_relaxed) == object) {
        const std::uint32_t age = at - since;
        visit(object, value, age > (std::uint32_t{1} << 31U) ? 0U : age); // begun after now was taken
      }
    }
  }

  [[nodiscard]] std::size_t left_out() const noexcept { return left_out_.load(std::memory_order_relaxed); }

private:
  static constexpr std::uintptr_t claimed = 1; // no object has this address
  struct entry {
    mutable std::atomic<std::uintptr_t> object{0};
    mutable std::atomic<int> value{0};
    mutable std::atomic<std::uint32_t> since{0};
  };
  [[nodiscard]] static std::size_t slot_of(std::uintptr_t object) noexcept {
    return static_cast<std::size_t>((object >> 4U) ^ (object >> 12U));
  }

  array<entry, N> entries_{};
  mutable std::atomic<std::size_t> left_out_{0};
};

} // namespace detail

/**
 * @brief A `reactor_tracer` that tells of slow handlers, and lists the waits and the handlers that go on for long.
 *
 * It has room for @p Waits waits, a power of two of which at least half should stay free; `left_out` tells whether it
 * was too small. It takes no lock and allocates nothing.
 */
template <std::size_t Waits = 256, std::size_t Threads = 16> class stall_detector final : public reactor_tracer {
public:
  using slow_handler = inplace_function<void(const traced_handler &)>;

  /** @brief Handlers that take @p slow or longer are reported. */
  explicit stall_detector(duration slow) noexcept : slow_(slow) {}

  /** @brief Called on the reactor's threads, on several at once if there are several. Set before the reactor runs. */
  template <typename F> void on_slow_handler(F &&f RELOCO_REQUIRE_SEND) noexcept { report_ = std::forward<F>(f); }

  /** @brief Calls `f(const traced_wait &)` for each watch that has waited for @p at_least. Any thread; what begins or
   * ends meanwhile may or may not be among them. */
  template <typename F> void for_each_wait(reloco::instant now, duration at_least, F &&f) const noexcept {
    waits_.each(now, [&](std::uintptr_t object, int fd, std::uint32_t ms) noexcept {
      if (const duration waited = duration::from_millis(ms); !(waited < at_least)) {
        f(traced_wait{object, fd, waited});
      }
    });
  }
  /** @brief Calls `f(const traced_handler &)` for each handler that runs now and has for @p at_least, with the time
   * so far: for a thread that watches over the reactor's. */
  template <typename F> void for_each_handler(reloco::instant now, duration at_least, F &&f) const noexcept {
    running_.each(now, [&](std::uintptr_t object, int kind, std::uint32_t ms) noexcept {
      if (const duration took = duration::from_millis(ms); !(took < at_least)) {
        f(traced_handler{static_cast<traced_kind>(kind), object, took});
      }
    });
  }
  /** @brief How many waits and handlers had no room. */
  [[nodiscard]] std::size_t left_out() const noexcept { return waits_.left_out() + running_.left_out(); }

  void handler_begins(traced_kind kind, std::uintptr_t object, reloco::instant at) const noexcept override {
    running_.add(object, static_cast<int>(kind), at);
  }
  void handler_ends(const traced_handler &h, reloco::instant) const noexcept override {
    running_.remove(h.object);
    if (report_ && !(h.took < slow_)) {
      report_(h);
    }
  }
  void wait_begins(std::uintptr_t object, int fd, reloco::instant at) const noexcept override {
    waits_.add(object, fd, at);
  }
  void wait_ends(std::uintptr_t object) const noexcept override { waits_.remove(object); }

private:
  duration slow_;
  RELOCO_UNSAFE("set before the reactor runs, and then only called; it is Send, and its state is the caller's to guard")
  mutable slow_handler report_{};
  detail::trace_table<Waits> waits_{};
  detail::trace_table<Threads> running_{};
};

} // namespace reloco::io
