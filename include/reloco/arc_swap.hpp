// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file arc_swap.hpp
 * @brief `arc_swap<T>`: a `shared_ptr<T>` that threads replace while others read it, after Rust's `arc-swap`.
 *
 * For values that are read all the time and replaced now and then: configuration, routing tables, certificates.
 *
 * @code
 * reloco::arc_swap<config> current(std::move(*first));   // a shared_ptr<config>
 * const auto now = current.load();                       // any thread: a shared_ptr that stays valid
 * current.store(std::move(*next));                       // any thread: later loads see the new one
 * @endcode
 *
 * A reader never waits for a writer: `load` takes no lock, and repeats only if a writer replaced the value in between.
 * Writers take turns, and each waits for the readers that are copying the old pointer at that moment, which is a few
 * instructions each. `load` changes counters that all readers share; where that is too much, use `epoch_ptr`
 * (`epoch_reclaim.hpp`), whose readers write only to memory of their own.
 *
 * Every operation is `const`: an `arc_swap` is made to be shared.
 */

#include "array.hpp"
#include "backoff.hpp"
#include "cache_line.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "guarded_mutex.hpp"
#include "lifetime.hpp"
#include "send_sync.hpp"
#include "shared_ptr.hpp"
#include "sync_atomic.hpp"
#include "thread.hpp"
#include "unsafe_cell.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class RELOCO_OWNER arc_swap : private detail::requires_explicit_send_sync {
  // Two slots, of which active_ names the current one; the other is empty. A reader counts itself into the slot it
  // means to read, and reads it only if the slot is still the active one afterwards. A writer fills the empty slot,
  // makes it active, and then waits for the old slot's count to be zero. All of these are seq_cst: a reader that saw
  // the old slot active counted itself in before the writer switched, so the writer sees its count; any later reader
  // sees the switch and leaves the old slot alone.
public:
  /** @brief Starts with @p value, which may be empty. */
  explicit arc_swap(shared_ptr<T> value = nullptr) noexcept { slots_[0].value.get_mut() = std::move(value); }
  arc_swap(const arc_swap &) = delete;
  arc_swap &operator=(const arc_swap &) = delete;

  /** @brief The current pointer, shared: it stays valid however often the value is replaced. */
  [[nodiscard]] shared_ptr<T> load() const noexcept {
    for (;;) {
      const std::size_t at = active_.load(std::memory_order_seq_cst);
      const slot &s = slots_[at];
      s.readers.fetch_add(1, std::memory_order_seq_cst);
      if (active_.load(std::memory_order_seq_cst) == at) {
        shared_ptr<T> copy;
        RELOCO_UNSAFE("the slot is active and counts this reader, so no writer touches it until the count is back") {
          copy = s.value.get();
        }
        s.readers.fetch_sub(1, std::memory_order_seq_cst);
        return copy;
      }
      s.readers.fetch_sub(1, std::memory_order_seq_cst);
    }
  }

  /** @brief Replaces the pointer. The old value ends here if nobody else shares it. */
  void store(shared_ptr<T> value) const noexcept { (void)swap(std::move(value)); }

  /** @brief Replaces the pointer and returns the old one. */
  [[nodiscard]] shared_ptr<T> swap(shared_ptr<T> value) const noexcept {
    const auto held = writer_.lock();
    return replace(std::move(value));
  }

  /**
   * @brief Replaces the pointer only if it is still @p expected (the same object, not an equal one);
   * `error::try_again`, changing nothing, if someone replaced it first.
   */
  result<void> compare_store(const shared_ptr<T> &expected, shared_ptr<T> value) const noexcept {
    shared_ptr<T> old; // ends after the lock
    const auto held = writer_.lock();
    const shared_ptr<T> now = load();
    if (now.get() != expected.get()) {
      return reloco::unexpected(error::try_again);
    }
    old = replace(std::move(value));
    return {};
  }

  /**
   * @brief Replaces the value with what @p f makes of it: `f(const shared_ptr<T> &)` returns a `result<shared_ptr<T>>`
   * whose error is passed on. If someone replaces the value meanwhile, @p f runs again on the newer one (Rust: `rcu`).
   */
  template <typename F> result<void> update(F &&f) const noexcept {
    for (;;) {
      const shared_ptr<T> seen = load();
      result<shared_ptr<T>> next = std::invoke(f, seen);
      if (!next) {
        return reloco::unexpected(next.error());
      }
      if (compare_store(seen, std::move(*next))) {
        return {};
      }
    }
  }

private:
  struct alignas(cache_line_size) slot {
    unsafe_cell<shared_ptr<T>> value{};
    mutable sync_atomic<std::size_t> readers{0};
  };

  // Called with the writers' lock held.
  shared_ptr<T> replace(shared_ptr<T> value) const noexcept {
    const std::size_t from = active_.load(std::memory_order_relaxed); // only changed under the lock
    const std::size_t to = 1 - from;
    RELOCO_UNSAFE("the slot is not active, and the writer that emptied it waited for its last reader") {
      slots_[to].value.get() = std::move(value);
    }
    active_.store(to, std::memory_order_seq_cst);

    backoff wait;
    while (slots_[from].readers.load(std::memory_order_seq_cst) != 0) {
      if (wait.is_saturated()) {
        this_thread::yield(); // a reader lost its processor halfway
      } else {
        wait.spin();
      }
    }
    RELOCO_UNSAFE("the slot is no longer active and nobody is reading it") {
      return std::exchange(slots_[from].value.get(), nullptr);
    }
  }

  array<slot, 2> slots_{};
  alignas(cache_line_size) mutable sync_atomic<std::size_t> active_{0};
  struct turn {};
  guarded_mutex<turn> writer_{turn{}};
};

template <typename T>
struct RELOCO_UNSAFE("it holds shared_ptrs, which are Send where T is Send and Sync")
    is_send<arc_swap<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};
template <typename T>
struct RELOCO_UNSAFE("the active slot is only copied from, a slot changes only while no reader is counted into it, and "
                     "writers hold a lock") is_sync<arc_swap<T>> : std::bool_constant<is_send_v<T> && is_sync_v<T>> {};

} // namespace reloco
