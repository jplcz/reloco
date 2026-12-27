// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file task_group.hpp
 * @brief Tasks that run together and end together (C++20): `task_group` for any number of them, started as you go,
 * and `try_when_all` for a fixed list whose values you want.
 *
 * @code
 * reloco::task<void> serve(const reactor &r, reloco::c_fd listener, const reactor::cancel_signal &shutdown) {
 *   io::task_group<reactor> connections(r, shutdown);
 *   for (;;) {
 *     auto fd = co_await io::async_accept(r, listener, connections.stop_signal());   // result<owned_c_fd>
 *     if (!fd) break;
 *     if (!connections.spawn(handle(r, std::move(*fd), connections.stop_signal()))) break;
 *   }
 *   connections.stop();
 *   auto ended = co_await connections.join(); // every connection has ended here
 *   co_return co_await std::move(ended);
 * }
 * @endcode
 *
 * Both stop at the first failure: a task that ends with an error emits the stop signal, the others end at their
 * next wait on it, and the error is reported once all have ended. Tasks are never destroyed while they run, so this
 * is as safe on a multi-threaded reactor as on a single-threaded one, but a task that ignores the signal is waited
 * for.
 *
 * `when_all` and `when_any` (`coroutine.hpp`) are the joins that report every result, or the first.
 *
 * Empty unless `RELOCO_HAS_COROUTINES`.
 */

#include "coroutine.hpp"

#if RELOCO_HAS_COROUTINES

#include "../optional.hpp"

#include <variant>

namespace reloco::io {

template <typename Reactor> class task_group;

namespace detail {

/** @brief The first error of a set of tasks. `value` is written by the one that wins `claimed`. */
class first_error {
public:
  /** @brief @return Whether @p e is the first. */
  bool offer(error e) const noexcept {
    if (claimed_.exchange(true, std::memory_order_acq_rel)) {
      return false;
    }
    value_ = e;
    return true;
  }
  /** @brief After every task that may offer has arrived at the join. */
  [[nodiscard]] result<void> take() noexcept {
    if (!claimed_.exchange(false, std::memory_order_acq_rel)) {
      return {};
    }
    return reloco::unexpected(value_);
  }

private:
  mutable std::atomic<bool> claimed_{false};
  RELOCO_UNSAFE("written by the one that wins claimed_, and read by take() after every task has arrived")
  mutable error value_{};
};

} // namespace detail

/** @brief Awaitable of `task_group::join`. */
template <typename Reactor> class [[nodiscard]] RELOCO_POINTER group_join_awaiter {
public:
  explicit group_join_awaiter(task_group<Reactor> &group RELOCO_LIFETIMEBOUND) noexcept
      : group_(std::addressof(group)) {}
  group_join_awaiter(const group_join_awaiter &) = delete;
  group_join_awaiter &operator=(const group_join_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> h RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    RELOCO_UNSAFE("group_ was taken from join()'s group, which outlives this awaiter") {
      group_->joiner_ = h;
      return group_->pending_.fetch_sub(1, std::memory_order_acq_rel) != 1;
    }
  }
  [[nodiscard]] result<void> await_resume() noexcept {
    RELOCO_UNSAFE("group_ was taken from join()'s group, which outlives this awaiter; every task has ended") {
      group_->pending_.store(1, std::memory_order_relaxed);
      return group_->failure_.take();
    }
  }

private:
  value_ptr<task_group<Reactor>> group_;
};

/**
 * @brief A set of running tasks that must all end before it is destroyed.
 *
 * `co_await join()` before leaving the scope, on every path: destroying a group with tasks still running aborts,
 * since they may use what the scope owns. A task of the group may spawn more into it.
 */
template <typename Reactor> class RELOCO_POINTER task_group {
public:
  /** @brief The group stops, and fails with `operation_canceled`, when @p cancel is emitted. */
  explicit task_group(const Reactor &r RELOCO_LIFETIMEBOUND,
                      optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept
      : reactor_(std::addressof(r)), stop_(r) {
    if (!cancel.has_value()) {
      return;
    }
    // The handler reaches this group through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("a task_group does not move, and outer_ dies with it, so its handler never runs on a dead group") {
      const detail::pinned_self<task_group> self(this);
      outer_.on_cancel([self]() noexcept { self->fail(error::operation_canceled); });
    }
    outer_.connect(*cancel);
  }
  ~task_group() {
    RELOCO_ASSERT(pending_.load(std::memory_order_acquire) == 1, "io: task_group destroyed before its tasks ended");
  }
  task_group(const task_group &) = delete;
  task_group &operator=(const task_group &) = delete;

  /**
   * @brief Starts @p t from the reactor (not inside this call). Its value is dropped; its error, if it is the first,
   * stops the group and becomes the outcome of `join`.
   * @return `allocation_failed` if the frame that runs it could not be allocated: the task is dropped unrun, and the
   * group goes on.
   */
  template <typename T, bool Local>
  [[nodiscard]] result<void> spawn(reloco::task<T, Local> t RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)
                                       RELOCO_MAY_MIGRATE_IF(handlers_cross_threads<Reactor>)) const noexcept {
    pending_.fetch_add(1, std::memory_order_relaxed);
    result<void> started{};
    RELOCO_UNSAFE("the group outlives its tasks (its destructor asserts it), and reactor_ is the constructor's "
                  "lifetimebound reactor") {
      const detail::pinned_self<const task_group> self(this);
      started = io::spawn(*reactor_, std::move(t), [self](result<T> r) noexcept { self->arrive(r); });
    }
    if (!started) {
      pending_.fetch_sub(1, std::memory_order_relaxed); // never the last: the caller's own share is still held
    }
    return started;
  }

  /** @brief Asks the tasks to end: emits the stop signal. `operation_canceled` from a task is then not a failure. */
  void stop() const noexcept {
    stopping_.store(true, std::memory_order_release);
    (void)stop_.emit();
  }

  /** @brief Emitted by `stop`, by the first failure and by the outer signal. Give it to the tasks' waits. It stays
   * emitted: a stopped group is not started again. */
  [[nodiscard]] const typename Reactor::cancel_signal &stop_signal() const & noexcept RELOCO_LIFETIMEBOUND {
    return stop_;
  }

  /** @brief `co_await`: waits until every task has ended; yields the first error. It does not stop them. One join at
   * a time, not from a task of the group. */
  [[nodiscard]] group_join_awaiter<Reactor> join() noexcept RELOCO_LIFETIMEBOUND {
    return group_join_awaiter<Reactor>(*this);
  }

private:
  friend class group_join_awaiter<Reactor>;

  void fail(error e) const noexcept {
    (void)failure_.offer(e);
    (void)stop_.emit();
  }

  template <typename T> void arrive(const result<T> &r) const noexcept {
    if (!r && !(r.error() == error::operation_canceled && stopping_.load(std::memory_order_acquire))) {
      fail(r.error());
    }
    if (pending_.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      // The last one, so join() has suspended and stored its handle. Resuming it may destroy the group.
      const std::coroutine_handle<> joiner = joiner_;
      joiner.resume();
    }
  }

  value_ptr<const Reactor> reactor_;
  mutable std::atomic<std::size_t> pending_{1}; // running tasks, plus one until join()
  mutable std::atomic<bool> stopping_{false};
  std::coroutine_handle<> joiner_{};
  detail::first_error failure_{};
  typename Reactor::cancel_signal stop_;
  typename Reactor::cancel_slot outer_{};
};

// ---- try_when_all -----------------------------------------------------------------------------------------------

namespace detail {

template <typename T> using value_or_unit = std::conditional_t<std::is_void_v<T>, std::monostate, T>;

template <typename Signal, typename... T> struct RELOCO_POINTER try_all_state {
  value_ptr<const Signal> stop{};
  tuple<optional<value_or_unit<T>>...> values{};
  first_error failure{};
  join_counter join{};

  void fail(error e) noexcept {
    (void)failure.offer(e);
    RELOCO_UNSAFE("stop is the signal try_when_all took by lifetimebound reference; the awaiter waits on join until "
                  "every task has arrived") {
      (void)stop->emit();
    }
  }
};

template <std::size_t I, typename State, typename T>
detached try_all_child(State &st, joined_task<reloco::task<T>> t) noexcept {
  auto r = co_await std::move(t.task);
  if (!r) {
    st.fail(r.error());
  } else if constexpr (std::is_void_v<T>) {
    st.values.template get<I>().emplace();
  } else {
    st.values.template get<I>().emplace(std::move(*r));
  }
  st.join.arrive();
}

} // namespace detail

/** @brief Awaitable of `try_when_all`. */
template <typename Signal, typename... T> class [[nodiscard]] RELOCO_POINTER try_when_all_awaiter {
public:
  explicit try_when_all_awaiter(const Signal &stop RELOCO_LIFETIMEBOUND, reloco::task<T> &&...tasks) noexcept
      : tasks_(std::move(tasks)...) {
    state_.stop = std::addressof(stop);
  }
  try_when_all_awaiter(const try_when_all_awaiter &) = delete;
  try_when_all_awaiter &operator=(const try_when_all_awaiter &) = delete;

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> parent RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    state_.join.start(parent, sizeof...(T));
    start_all(std::index_sequence_for<T...>{});
    return state_.join.setup_done();
  }
  [[nodiscard]] result<tuple<detail::value_or_unit<T>...>> await_resume() noexcept {
    if (auto ok = state_.failure.take(); !ok) {
      return reloco::unexpected(ok.error());
    }
    return values(std::index_sequence_for<T...>{});
  }

private:
  template <std::size_t... I> void start_all(std::index_sequence<I...>) noexcept { (start<I>(), ...); }
  template <std::size_t I> void start() noexcept {
    bool started = false;
    RELOCO_UNSAFE("await_suspend runs once: each task is handed to its child once, and tasks_ is not used after") {
      started =
          detail::try_all_child<I>(state_,
                                   detail::joined_task<std::remove_reference_t<decltype(tasks_.template get<I>())>>{
                                       std::move(tasks_.template get<I>())})
              .started;
    }
    if (!started) {
      state_.fail(error::allocation_failed);
      state_.join.arrive();
    }
  }
  template <std::size_t... I> auto values(std::index_sequence<I...>) noexcept {
    RELOCO_UNSAFE("no task failed, so each stored its value; the coroutine resumes its awaiter once, so they are taken "
                  "once") {
      return tuple<detail::value_or_unit<T>...>(std::move(*state_.values.template get<I>())...);
    }
  }

  tuple<reloco::task<T>...> tasks_;
  detail::try_all_state<Signal, T...> state_{};
};

/**
 * @brief `co_await`: runs every task at once and yields a tuple of their values (`std::monostate` for `void`), or
 * the first error (tokio's `try_join!`). On an error it emits @p stop and still waits for the others to end, so give
 * them @p stop for their waits. Starting and resuming work as for `when_all`.
 *
 * @code
 * reactor::cancel_signal stop(r);
 * auto both = co_await io::try_when_all(stop, fetch(r, x, stop), fetch(r, y, stop));
 * @endcode
 */
template <typename Signal, typename... T>
try_when_all_awaiter<Signal, T...> try_when_all(const Signal &stop RELOCO_LIFETIMEBOUND,
                                                reloco::task<T>... tasks) noexcept {
  static_assert(sizeof...(T) != 0, "io::try_when_all: no tasks");
  return try_when_all_awaiter<Signal, T...>(stop, std::move(tasks)...);
}

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("the tasks of a multi-threaded reactor's group meet at atomics: the count orders each task's end "
                     "before the join, and one task writes the error; the joiner was checked Send where it suspended")
    is_send<io::task_group<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("the tasks of a multi-threaded reactor's group meet at atomics: the count orders each task's end "
                     "before the join, and one task writes the error; the joiner was checked Send where it suspended")
    is_sync<io::task_group<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("a borrow of the group, which is Sync")
    is_send<io::group_join_awaiter<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Signal, typename... T>
struct RELOCO_UNSAFE("each child writes only its own value slot, and one of them the error, before it arrives at the "
                     "atomic join counter; the parent reads them after the count reaches zero, and its co_await "
                     "checked the values Send, and the signal as an argument (rule T4)")
    is_send<io::detail::try_all_state<Signal, T...>> : std::true_type {};

} // namespace reloco

#endif // RELOCO_HAS_COROUTINES
