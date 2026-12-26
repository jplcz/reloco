// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file memory_stream.hpp
 * @brief Two streams (`stream.hpp`) connected to each other in memory, as tokio's `duplex`: for testing code that talks
 * to a peer, and for connecting two parts of a program that each expect a stream.
 *
 * @code
 * io::memory_stream_pair<reactor> pair(r);
 * (void)pair.open(4096);                                        // bytes on their way, each way; the only allocation
 *
 * (void)io::spawn(r, serve(r, pair.first()));                   // code that takes any stream
 * auto sent = co_await io::async_write(r, pair.second(), request);
 * auto reply = co_await io::async_read_line(r, pair.second(), in);
 * @endcode
 *
 * Writing waits while the other side has not read enough, and fails with `broken_pipe` once that side is closed, or its
 * own is finished. The streams borrow the pair; copies of one are the same side. As on a channel, a wait does not keep
 * `reactor::run` from returning when there is nothing else to do.
 */

#include "../allocator.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "async_channel.hpp"
#include "detail/post_operation.hpp"
#include "stream.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

template <typename Reactor> class memory_stream;
template <typename Reactor> class memory_stream_pair;

namespace detail {

/** @brief The bytes on their way in one direction. */
template <typename Reactor> class RELOCO_OWNER memory_pipe {
public:
  memory_pipe() noexcept = default;
  memory_pipe(const memory_pipe &) = delete;
  memory_pipe &operator=(const memory_pipe &) = delete;
  ~memory_pipe() = default;

  [[nodiscard]] result<void> open(std::size_t capacity, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    auto bytes = vector<std::byte>::try_allocate_sized(alloc, capacity);
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    bytes_ = std::move(*bytes);
    at_ = 0;
    size_ = 0;
    finished_ = false;
    closed_ = false;
    return {};
  }

  /** @brief The writer is done: the reader gets the end after what is still here. */
  void finish() const noexcept {
    const guard g(lock_);
    finished_ = true;
    readers_.wake_all();
    writers_.wake_all();
  }
  /** @brief The reader is gone. */
  void close() const noexcept {
    const guard g(lock_);
    closed_ = true;
    size_ = 0;
    readers_.wake_all();
    writers_.wake_all();
  }

  class RELOCO_POINTER read_step {
  public:
    using value_type = std::size_t;
    read_step(const memory_pipe &from RELOCO_LIFETIMEBOUND, span<std::byte> buf RELOCO_LIFETIMEBOUND) noexcept
        : from_(std::addressof(from)), buf_(buf) {}
    [[nodiscard]] optional<result<value_type>> attempt(channel_waiter *self) noexcept {
      RELOCO_UNSAFE("from_ is the pipe of the stream the operation was started on, which outlives it; self is null or "
                    "the operation's own waiter") {
        const guard g(from_->lock_);
        return from_->settle(from_->readers_, self, from_->take(buf_));
      }
    }
    void leave(channel_waiter &self) noexcept {
      RELOCO_UNSAFE("from_ is the pipe of the stream the operation was started on, which outlives it") {
        const guard g(from_->lock_);
        from_->readers_.leave(self);
      }
    }

  private:
    value_ptr<const memory_pipe> from_;
    span<std::byte> buf_;
  };

  class RELOCO_POINTER write_step {
  public:
    using value_type = std::size_t;
    write_step(const memory_pipe &to RELOCO_LIFETIMEBOUND, span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept
        : to_(std::addressof(to)), data_(data) {}
    [[nodiscard]] optional<result<value_type>> attempt(channel_waiter *self) noexcept {
      RELOCO_UNSAFE("to_ is the pipe of the stream the operation was started on, which outlives it; self is null or "
                    "the operation's own waiter") {
        const guard g(to_->lock_);
        return to_->settle(to_->writers_, self, to_->put(data_));
      }
    }
    void leave(channel_waiter &self) noexcept {
      RELOCO_UNSAFE("to_ is the pipe of the stream the operation was started on, which outlives it") {
        const guard g(to_->lock_);
        to_->writers_.leave(self);
      }
    }

  private:
    value_ptr<const memory_pipe> to_;
    span<const std::byte> data_;
  };

private:
  using guard = lock_holder<channel_mutex<Reactor>>;

  // All of these with the lock held.

  [[nodiscard]] static optional<result<std::size_t>> settle(channel_queue &queue, channel_waiter *self,
                                                            const result<std::size_t> &r) noexcept {
    const bool wait = must_wait(r);
    if (self != nullptr) {
      RELOCO_UNSAFE("self is the operation's own waiter, which leaves the queue before it dies") {
        wait ? queue.join(*self) : queue.leave(*self);
      }
    }
    return wait ? nullopt : optional<result<std::size_t>>(r);
  }

  [[nodiscard]] result<std::size_t> take(span<std::byte> out) const noexcept {
    if (size_ == 0) {
      if (finished_ || closed_) {
        return std::size_t{0};
      }
      return reloco::unexpected(error::try_again);
    }
    const std::size_t n = std::min(out.size(), size_);
    const std::size_t head = std::min(n, bytes_.size() - at_);
    const span<const std::byte> all(bytes_);
    std::copy_n(all.subspan(at_, head).begin(), head, out.begin());
    std::copy_n(all.begin(), n - head, out.subspan(head).begin());
    at_ = (at_ + n) % bytes_.size();
    size_ -= n;
    writers_.wake_first();
    return n;
  }
  [[nodiscard]] result<std::size_t> put(span<const std::byte> data) const noexcept {
    if (finished_ || closed_) {
      return reloco::unexpected(error::broken_pipe);
    }
    const std::size_t n = std::min(data.size(), bytes_.size() - size_);
    if (n == 0) {
      return reloco::unexpected(error::try_again);
    }
    const std::size_t end = (at_ + size_) % bytes_.size();
    const std::size_t head = std::min(n, bytes_.size() - end);
    const span<std::byte> all(bytes_);
    std::copy_n(data.begin(), head, all.subspan(end).begin());
    std::copy_n(data.subspan(head).begin(), n - head, all.begin());
    size_ += n;
    readers_.wake_first();
    return n;
  }

  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable channel_mutex<Reactor> lock_{};
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable vector<std::byte> bytes_ {};
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable std::size_t at_ { 0 };
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable std::size_t size_ { 0 };
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable bool finished_ { true };
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable bool closed_ { true };
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable channel_queue readers_ {};
  RELOCO_UNSAFE("the pipe's state: changed only under lock_") mutable channel_queue writers_ {};
};

} // namespace detail

/** @brief One side of a `memory_stream_pair`: a stream. */
template <typename Reactor> class RELOCO_POINTER memory_stream {
public:
  using reactor_type = Reactor;
  using read_operation = channel_operation<Reactor, typename detail::memory_pipe<Reactor>::read_step>;
  using write_operation = channel_operation<Reactor, typename detail::memory_pipe<Reactor>::write_step>;
  using finish_operation = detail::post_operation<Reactor>;
  using cancel_ref = optional<const typename Reactor::cancel_signal &>;

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("in_ is a pipe of the pair this stream borrows") {
      op.start({*in_, buf}, std::forward<Handler>(handler), cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("out_ is a pipe of the pair this stream borrows") {
      op.start({*out_, data}, std::forward<Handler>(handler), cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_finish(finish_operation &op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                    cancel_ref) const noexcept {
    RELOCO_UNSAFE("out_ is a pipe of the pair this stream borrows") { out_->finish(); }
    op.start(result<void>(), std::forward<Handler>(handler));
  }

  /** @brief Ends both directions, as closing a socket does: the other side reads what was written and then the end, and
   * its writes fail with `broken_pipe`. */
  void close() const noexcept {
    RELOCO_UNSAFE("in_ and out_ are the pipes of the pair this stream borrows") {
      out_->finish();
      in_->close();
    }
  }

private:
  friend class memory_stream_pair<Reactor>;
  memory_stream(const detail::memory_pipe<Reactor> &in RELOCO_LIFETIMEBOUND,
                const detail::memory_pipe<Reactor> &out RELOCO_LIFETIMEBOUND) noexcept
      : in_(std::addressof(in)), out_(std::addressof(out)) {}
  value_ptr<const detail::memory_pipe<Reactor>> in_;
  value_ptr<const detail::memory_pipe<Reactor>> out_;
};

/** @brief Two connected streams and the bytes on their way between them. It must outlive the operations on them. */
template <typename Reactor> class RELOCO_OWNER memory_stream_pair {
public:
  explicit memory_stream_pair(const Reactor &) noexcept {}
  memory_stream_pair(const memory_stream_pair &) = delete;
  memory_stream_pair &operator=(const memory_stream_pair &) = delete;
  ~memory_stream_pair() = default;

  /** @brief Makes room for @p capacity bytes each way, at least one. Until then the streams are as if closed. Not while
   * an operation runs on them. */
  [[nodiscard]] result<void> open(std::size_t capacity,
                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto r = there_.open(capacity, alloc); !r) {
      return r;
    }
    return back_.open(capacity, alloc);
  }

  [[nodiscard]] memory_stream<Reactor> first() const noexcept RELOCO_LIFETIMEBOUND { return {back_, there_}; }
  [[nodiscard]] memory_stream<Reactor> second() const noexcept RELOCO_LIFETIMEBOUND { return {there_, back_}; }

private:
  detail::memory_pipe<Reactor> there_{};
  detail::memory_pipe<Reactor> back_{};
};

} // namespace reloco::io

namespace reloco {
template <typename Platform>
struct RELOCO_UNSAFE("everything in it changes only under its lock")
    is_send<io::detail::memory_pipe<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("everything in it changes only under its lock, except in open(), which is not const")
    is_sync<io::detail::memory_pipe<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("borrows of the pair's pipes, which are Sync")
    is_send<io::memory_stream<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("borrows of the pair's pipes, which are Sync")
    is_sync<io::memory_stream<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};
} // namespace reloco
