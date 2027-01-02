// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once
// std-interop-file: only for tests on a hosted system, and reloco's own types are what it tests

/** @file atomic.hpp
 * @brief The atomics of a program with `RELOCO_MODEL_CHECK`: while `model::explore` runs, a load returns every store
 * that the memory model allows; else they are `std::atomic`. Use them as `reloco::sync_atomic` (`sync_atomic.hpp`).
 */

#include "engine.hpp"

namespace reloco::model {

/** @brief As `std::atomic<T>`, of the same size, for a trivially copyable @p T of at most 16 bytes. */
template <typename T> class atomic {
  static_assert(std::is_trivially_copyable_v<T> && sizeof(T) <= detail::max_value,
                "model::atomic: for trivially copyable types of at most 16 bytes");
  static constexpr bool counts = std::is_integral_v<T> && !std::is_same_v<T, bool>;
  using order = std::memory_order;

public:
  using value_type = T;
  static constexpr bool is_always_lock_free = std::atomic<T>::is_always_lock_free;

  constexpr atomic() noexcept(std::is_nothrow_default_constructible_v<T>) : atomic(T()) {}
  constexpr atomic(T value) noexcept : now_(value) { // implicit, as that of std::atomic
    if (!std::is_constant_evaluated()) {
      detail::with_engine([&](detail::engine &e) { e.made(detail::address_of(*this), sizeof(T), packed(value)); },
                          [] {});
    }
  }
  atomic(const atomic &) = delete;
  atomic &operator=(const atomic &) = delete;

  [[nodiscard]] bool is_lock_free() const noexcept { return now_.is_lock_free(); }

  [[nodiscard]] T load(order o = order::seq_cst) const noexcept {
    return detail::with_engine(
        [&](detail::engine &e) {
          const detail::value_bytes now = newest(e);
          return unpacked(e.load(detail::address_of(*this), sizeof(T), now, o));
        },
        [&] { return now_.load(o); });
  }
  void store(T value, order o = order::seq_cst) noexcept {
    detail::with_engine(
        [&](detail::engine &e) {
          const detail::value_bytes now = newest(e);
          e.store(detail::address_of(*this), sizeof(T), now, packed(value), o);
          now_.store(value, order::relaxed);
        },
        [&] { now_.store(value, o); });
  }
  T exchange(T value, order o = order::seq_cst) noexcept {
    return detail::with_engine([&](detail::engine &e) { return change(e, o, [&](T) { return value; }); },
                               [&] { return now_.exchange(value, o); });
  }

  bool compare_exchange_strong(T &expected, T value, order good, order bad) noexcept {
    const exchanged by_engine = compare_in_engine(expected, value, good, bad, false);
    return by_engine == exchanged::no_engine ? now_.compare_exchange_strong(expected, value, good, bad)
                                             : by_engine == exchanged::yes;
  }
  bool compare_exchange_weak(T &expected, T value, order good, order bad) noexcept {
    const exchanged by_engine = compare_in_engine(expected, value, good, bad, true);
    return by_engine == exchanged::no_engine ? now_.compare_exchange_weak(expected, value, good, bad)
                                             : by_engine == exchanged::yes;
  }
  bool compare_exchange_strong(T &expected, T value, order o = order::seq_cst) noexcept {
    return compare_exchange_strong(expected, value, o, when_failed(o));
  }
  bool compare_exchange_weak(T &expected, T value, order o = order::seq_cst) noexcept {
    return compare_exchange_weak(expected, value, o, when_failed(o));
  }

  template <typename D = std::ptrdiff_t, std::enable_if_t<counts || std::is_pointer_v<T>, D> = 0>
  T fetch_add(std::conditional_t<counts, T, D> by, order o = order::seq_cst) noexcept {
    return detail::with_engine(
        [&](detail::engine &e) { return change(e, o, [&](T old) { return static_cast<T>(old + by); }); },
        [&] { return now_.fetch_add(by, o); });
  }
  template <typename D = std::ptrdiff_t, std::enable_if_t<counts || std::is_pointer_v<T>, D> = 0>
  T fetch_sub(std::conditional_t<counts, T, D> by, order o = order::seq_cst) noexcept {
    return detail::with_engine(
        [&](detail::engine &e) { return change(e, o, [&](T old) { return static_cast<T>(old - by); }); },
        [&] { return now_.fetch_sub(by, o); });
  }
  template <typename U = T, std::enable_if_t<counts, U> = 0> T fetch_and(T with, order o = order::seq_cst) noexcept {
    return detail::with_engine(
        [&](detail::engine &e) { return change(e, o, [&](T old) { return static_cast<T>(old & with); }); },
        [&] { return now_.fetch_and(with, o); });
  }
  template <typename U = T, std::enable_if_t<counts, U> = 0> T fetch_or(T with, order o = order::seq_cst) noexcept {
    return detail::with_engine(
        [&](detail::engine &e) { return change(e, o, [&](T old) { return static_cast<T>(old | with); }); },
        [&] { return now_.fetch_or(with, o); });
  }
  template <typename U = T, std::enable_if_t<counts, U> = 0> T fetch_xor(T with, order o = order::seq_cst) noexcept {
    return detail::with_engine(
        [&](detail::engine &e) { return change(e, o, [&](T old) { return static_cast<T>(old ^ with); }); },
        [&] { return now_.fetch_xor(with, o); });
  }

  operator T() const noexcept { return load(); }
  T operator=(T value) noexcept { // gives the value, as that of std::atomic
    store(value);
    return value;
  }
  T operator++() noexcept { return static_cast<T>(fetch_add(1) + 1); }
  T operator--() noexcept { return static_cast<T>(fetch_sub(1) - 1); }
  T operator++(int) noexcept { return fetch_add(1); }
  T operator--(int) noexcept { return fetch_sub(1); }
  T operator+=(std::conditional_t<counts, T, std::ptrdiff_t> by) noexcept { return static_cast<T>(fetch_add(by) + by); }
  T operator-=(std::conditional_t<counts, T, std::ptrdiff_t> by) noexcept { return static_cast<T>(fetch_sub(by) - by); }

  /** The value for a futex, and its form for the engine. */
  [[nodiscard]] detail::value_bytes newest(detail::engine &e) const noexcept {
    e.check_alive(detail::address_of(*this));
    return packed(now_.load(order::relaxed));
  }
  [[nodiscard]] static detail::value_bytes packed(const T &value) noexcept {
    detail::value_bytes out;
    RELOCO_UNSAFE("copies the bytes of a trivially copyable T, which fit") {
      std::memcpy(out.bytes.data(), std::addressof(value), sizeof(T));
    }
    return out;
  }

private:
  [[nodiscard]] static T unpacked(const detail::value_bytes &from) noexcept {
    array<T, 1> out{};
    RELOCO_UNSAFE("copies back what packed() copied from a T") {
      std::memcpy(static_cast<void *>(out.data()), from.bytes.data(), sizeof(T));
    }
    return out[0];
  }
  [[nodiscard]] static constexpr order when_failed(order o) noexcept {
    return o == order::acq_rel ? order::acquire : o == order::release ? order::relaxed : o;
  }
  template <typename F> T change(detail::engine &e, order o, F &&f) noexcept {
    T made{};
    const detail::value_bytes now = newest(e);
    const T old = unpacked(e.update(detail::address_of(*this), sizeof(T), now, o, [&](const detail::value_bytes &v) {
      made = f(unpacked(v));
      return packed(made);
    }));
    now_.store(made, order::relaxed);
    return old;
  }
  enum class exchanged : unsigned char { no, yes, no_engine };
  /** compare(), if an engine runs. */
  exchanged compare_in_engine(T &expected, T value, order good, order bad, bool weak) noexcept {
    return detail::with_engine(
        [&](detail::engine &e) {
          return compare(e, expected, value, good, bad, weak) ? exchanged::yes : exchanged::no;
        },
        [] { return exchanged::no_engine; });
  }
  bool compare(detail::engine &e, T &expected, T value, order good, order bad, bool weak) noexcept {
    detail::value_bytes seen = packed(expected);
    const detail::value_bytes now = newest(e);
    if (e.compare_exchange(detail::address_of(*this), sizeof(T), now, seen, packed(value), good, bad, weak)) {
      now_.store(value, order::relaxed);
      return true;
    }
    expected = unpacked(seen);
    return false;
  }

  std::atomic<T> now_; // the newest store
};

inline void fence(std::memory_order order) noexcept {
  detail::with_engine([&](detail::engine &e) { e.fence(order); }, [&] { std::atomic_thread_fence(order); });
}

} // namespace reloco::model
