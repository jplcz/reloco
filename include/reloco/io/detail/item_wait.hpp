// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file item_wait.hpp
 * @brief The waiting half of an object that hands out items one at a time (`uring_acceptor`, `uring_receiver`, the
 * Windows `file_watcher`): one handler, or one coroutine through `io::next`, waits for the next item, which may arrive
 * before or after the wait starts.
 */

#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../send_sync.hpp"
#include "../../value_ptr.hpp"
#include "../reactor.hpp"

#include <atomic>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io::detail {

/**
 * @brief One wait at a time for an item of @p Source, whose `optional<result<T>> take_item()` gives the oldest one.
 * Before a wait ends as cancelled, `last_item()` stops what produces them and gives one that arrived at that moment.
 * What the source keeps its items in is guarded by `lock()`, which is held for both; the source calls `arrived`
 * with it held. That lock comes after the reactor's: nothing that takes the reactor's lock may be called under it.
 */
template <typename Reactor, typename T, typename Source> class item_wait {
public:
  using handler_type = inplace_function<void(result<T>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;
  using mutex_type = typename sync_for<typename Reactor::platform_type, typename Reactor::threading_type>::type::mutex;
  using guard = lock_holder<mutex_type>;

  item_wait(const Reactor &r RELOCO_LIFETIMEBOUND, Source &source RELOCO_LIFETIMEBOUND) noexcept
      : source_(std::addressof(source)), done_(r) {
    init();
  }
  /** @brief The handler runs on @p s. */
  item_wait(const Reactor &r RELOCO_LIFETIMEBOUND, const typename Reactor::strand &s RELOCO_LIFETIMEBOUND,
            Source &source RELOCO_LIFETIMEBOUND) noexcept
      : source_(std::addressof(source)), done_(r, s) {
    slot_.set_strand(s);
    init();
  }
  item_wait(const item_wait &) = delete;
  item_wait &operator=(const item_wait &) = delete;
  ~item_wait() = default;

  [[nodiscard]] mutex_type &lock() const & noexcept RELOCO_LIFETIMEBOUND { return lock_; }
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

  /** @brief Lock held: there is something to take. */
  void arrived() const noexcept {
    if (wait_.has_value()) {
      (void)done_.post();
    }
  }

  /** @brief `arrived` for a source that cannot take the lock: looks on the reactor. Any thread. */
  void poke() const noexcept { (void)done_.post(); }

  template <typename Handler>
  void start(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<T>>,
                  "io: the handler must be callable noexcept with result<T>");
    RELOCO_ASSERT(!busy(), "io: a wait started while the previous one is still running");
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal the caller passed by reference with "
                    "capture_by_this, which outlives the wait; the slot disconnects when the wait ends or dies") {
        slot_.connect(*cancel);
      }
    }
    const guard g(lock_);
    wait_.emplace(pending{handler_type(std::forward<Handler>(handler)), cancel, false});
    (void)done_.post(); // looks once on the reactor: an item, or a cancellation, may be there already
  }

  /** @brief Ends the wait with `operation_canceled`, unless an item is there. */
  void cancel() noexcept {
    const guard g(lock_);
    if (wait_.has_value()) {
      wait_->cancelled = true;
      (void)done_.post();
    }
  }

  /** @brief Ends the wait without calling its handler. */
  void abandon() noexcept {
    {
      const guard g(lock_);
      wait_ = nullopt;
    }
    (void)done_.cancel();
    (void)slot_.disconnect();
    busy_.store(false, std::memory_order_release);
  }

private:
  void init() noexcept {
    // The handlers reach this wait through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this wait does not move, and its completion and slot die with it, so their handlers never run on a "
                  "dead one") {
      const pinned_self<item_wait> self(this);
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->look_again(); });
    }
  }

  struct pending {
    handler_type handler;
    value_ptr<const cancel_signal> cancel;
    bool cancelled;

    [[nodiscard]] bool cancel_requested() const noexcept {
      RELOCO_UNSAFE("cancel is null or the signal start() captured, which outlives the wait") {
        return cancelled || (cancel && cancel->emitted());
      }
    }
  };

  void look_again() const noexcept {
    const guard g(lock_);
    arrived();
  }

  /** @brief What ends the wait, if anything does yet; @p handler is then the one to call with it. */
  [[nodiscard]] optional<result<T>> finish(handler_type &handler) noexcept {
    const guard g(lock_);
    if (!wait_.has_value()) {
      return nullopt;
    }
    RELOCO_UNSAFE("source_ is the object this wait is a member of") {
      optional<result<T>> item = source_->take_item();
      if (!item.has_value()) {
        if (!wait_->cancel_requested()) {
          return nullopt;
        }
        optional<result<T>> last = source_->last_item();
        if (last.has_value()) {
          item.emplace(std::move(*last));
        } else {
          item.emplace(reloco::unexpected(error::operation_canceled));
        }
      }
      handler = std::exchange(wait_->handler, handler_type{});
      wait_ = nullopt;
      return item;
    }
  }

  /** @brief Nothing of *this is touched after the handler is called. */
  void deliver() noexcept {
    handler_type handler{};
    optional<result<T>> item = finish(handler);
    if (!item.has_value()) {
      return;
    }
    (void)slot_.disconnect();
    busy_.store(false, std::memory_order_release);
    handler(std::move(*item));
  }

  value_ptr<Source> source_;
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable mutex_type lock_{};
  optional<pending> wait_{}; // under lock_
  std::atomic<bool> busy_{false};
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
};

} // namespace reloco::io::detail

namespace reloco {

template <typename Platform, typename T, typename Source>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor the wait and what its source hands out change only under the lock, "
    "the handler is Send (start requires it), and the source owns this wait, so it outlives it")
    is_send<io::detail::item_wait<io::basic_reactor<Platform, io::multi_threaded>, T, Source>> : std::true_type {};
template <typename Platform, typename T, typename Source>
struct RELOCO_UNSAFE("shared access takes the lock, posts the completion or reads an atomic")
    is_sync<io::detail::item_wait<io::basic_reactor<Platform, io::multi_threaded>, T, Source>> : std::true_type {};

} // namespace reloco

#include "../coroutine.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief Awaitable of `next`: one wait for an item of @p Source. */
template <typename Source> class [[nodiscard]] RELOCO_POINTER next_awaiter {
public:
  using reactor_type = typename Source::reactor_type;
  using value_type = typename Source::item_type;

  next_awaiter(Source &source RELOCO_LIFETIMEBOUND,
               value_ptr<const typename reactor_type::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept
      : source_(std::addressof(source)), cancel_(cancel) {}
  next_awaiter(const next_awaiter &) = delete;
  next_awaiter &operator=(const next_awaiter &) = delete;
  ~next_awaiter() {
    if (waiting_) { // destroyed while suspended
      RELOCO_UNSAFE("source_ is next's lifetimebound source, which outlives this awaiter") { source_->abandon_next(); }
    }
  }

  [[nodiscard]] bool await_ready() const noexcept { return false; }

  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    sync_.set_handle(h);
    waiting_ = true;
    // The handler reaches this awaiter through a raw pointer, as the source holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this awaiter does not move while suspended (its coroutine frame holds it), and its destructor takes "
                  "the handler back, so it never runs on a dead awaiter; source_ and cancel_ outlive it") {
      const detail::pinned_self<next_awaiter> self(this);
      auto handler = [self](result<value_type> item) noexcept { self->on_item(std::move(item)); };
      if (cancel_) {
        source_->async_next(handler, *cancel_);
      } else {
        source_->async_next(handler);
      }
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }

  [[nodiscard]] result<value_type> await_resume() noexcept {
    optional<result<value_type>> item = std::exchange(item_, nullopt);
    return std::move(*item);
  }

private:
  void on_item(result<value_type> &&item) noexcept {
    item_.emplace(std::move(item));
    waiting_ = false;
    sync_.complete(); // may resume, and so destroy, *this
  }

  value_ptr<Source> source_;
  value_ptr<const typename reactor_type::cancel_signal> cancel_;
  optional<result<value_type>> item_{};
  detail::wait_sync sync_{};
  bool waiting_{false};
};

/** @brief `co_await`: the next item of @p source (what its `async_next` hands to a handler). */
template <typename Source> next_awaiter<Source> next(Source &source RELOCO_LIFETIMEBOUND) noexcept {
  return next_awaiter<Source>(source, nullptr);
}
/** @brief `next` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Source>
next_awaiter<Source> next(Source &source RELOCO_LIFETIMEBOUND,
                          const typename Source::reactor_type::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return next_awaiter<Source>(source, std::addressof(cancel));
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
