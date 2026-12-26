// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uring_stream.hpp
 * @brief Requests of an `io_uring` reactor that go on by themselves (multishot): `uring_acceptor` accepts one
 * connection after another, `uring_receiver` receives into buffers the kernel picks from a `uring_buffer_pool`. One
 * submission serves any number of connections or messages.
 *
 * @code
 * io::uring_acceptor<reactor> clients(r, listener);
 * clients.async_next([](reloco::result<reloco::owned_c_fd> client) noexcept { ... });    // C++17
 *
 * io::uring_buffer_pool pool;
 * (void)pool.open(r, 64, 4096);                           // 64 buffers of 4 KiB, for any number of receivers
 * io::uring_receiver<reactor> in(r, fd, pool);
 * for (;;) {                                              // C++20
 *   auto got = co_await io::next(in, stop);               // result<uring_buffer>
 *   const io::uring_buffer data = co_await std::move(got);
 *   if (data.empty()) break;                              // the end
 *   handle(data.bytes());                                 // goes back to the pool when it dies
 * }
 * @endcode
 *
 * The first `async_next` (or `next`) starts the kernel's side, which then goes on between the waits: what arrives is
 * kept and given out in order, one item per wait. While it runs, the reactor's `run()` does not return; `stop()` ends
 * it, and the next wait starts it again. The handler always runs from the reactor.
 *
 * - **Many idle connections, few buffers.** A receiver holds no buffer while nothing arrives, so a pool can be much
 *   smaller than one buffer per connection.
 * - **Pressure.** An acceptor that has `Backlog` connections waiting stops accepting until they are taken; further
 *   ones wait in the listener's own backlog. A receiver stops when the pool is empty. If it has nothing left to give
 *   out either, the wait ends with `capacity_exceeded`: the data stays in the socket, so return buffers and wait
 *   again.
 * - After any error the next wait starts the kernel's side again.
 *
 * Accepting needs Linux 5.19, receiving 6.0; older kernels give `invalid_argument` or, from `open`,
 * `unsupported_operation`. Empty unless `RELOCO_IO_HAS_URING_STREAMS` and `RELOCO_HAS_POSIX_FD`.
 */

#include "../c_fd.hpp"
#include "uring_platform.hpp"

#if RELOCO_IO_HAS_URING_STREAMS && RELOCO_HAS_POSIX_FD

#include "../array.hpp"
#include "../error.hpp"
#include "../error_errno.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "detail/item_wait.hpp"
#include "posix.hpp"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

class uring_buffer_pool;
namespace detail {
class uring_receive_queue;
}

/** @brief Received data in a buffer of a `uring_buffer_pool`, which gets the buffer back when this is destroyed. */
class [[nodiscard]] RELOCO_POINTER uring_buffer {
public:
  uring_buffer(uring_buffer &&other) noexcept
      : pool_(std::exchange(other.pool_, nullptr)), size_(std::exchange(other.size_, 0)), index_(other.index_) {}
  uring_buffer &operator=(uring_buffer &&other) noexcept {
    if (this != &other) {
      release();
      pool_ = std::exchange(other.pool_, nullptr);
      size_ = std::exchange(other.size_, 0);
      index_ = other.index_;
    }
    return *this;
  }
  uring_buffer(const uring_buffer &) = delete;
  uring_buffer &operator=(const uring_buffer &) = delete;
  ~uring_buffer() { release(); }

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  /** @brief No bytes: the end of a stream, or an empty datagram. */
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  [[nodiscard]] RELOCO_API span<const std::byte> bytes() const & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief The bytes, to change in place (to decrypt, say). */
  [[nodiscard]] RELOCO_API span<std::byte> bytes_mut() & noexcept RELOCO_LIFETIMEBOUND;
  span<const std::byte> bytes() const && = delete;

  /** @brief Gives the buffer back now. */
  RELOCO_API void release() noexcept;

private:
  friend class detail::uring_receive_queue;
  uring_buffer() noexcept = default;
  uring_buffer(const uring_buffer_pool &pool RELOCO_LIFETIMEBOUND, std::uint16_t index, std::uint32_t size) noexcept
      : pool_(std::addressof(pool)), size_(size), index_(index) {}

  value_ptr<const uring_buffer_pool> pool_{};
  std::uint32_t size_{0};
  std::uint16_t index_{0};
};

/**
 * @brief Buffers of one size that the kernel fills as data arrives (a registered buffer ring), for the receivers of
 * one reactor. Must outlive them and their `uring_buffer`s, and be destroyed before the reactor.
 */
class RELOCO_OWNER uring_buffer_pool {
public:
  uring_buffer_pool() noexcept = default;
  uring_buffer_pool(const uring_buffer_pool &) = delete;
  uring_buffer_pool &operator=(const uring_buffer_pool &) = delete;
  ~uring_buffer_pool() { close(); }

  /** @brief Makes @p count buffers (a power of two up to 32768) of @p size bytes, in one mapping of its own.
   * `unsupported_operation` on a kernel before 5.19. */
  template <unsigned Entries, typename Threading>
  [[nodiscard]] result<void>
  open(const basic_reactor<basic_uring_platform<Entries>, Threading> &r RELOCO_LIFETIME_CAPTURE_BY_THIS,
       std::size_t count, std::size_t size) noexcept {
    auto &backend = r.backend();
    return open_on(backend.ring, backend.next_buffer_group, count, size);
  }
  /** @brief Gives the memory up. Every receiver on it, and every `uring_buffer` of it, must be gone. */
  RELOCO_API void close() noexcept;

  [[nodiscard]] std::size_t buffer_count() const noexcept { return count_; }
  [[nodiscard]] std::size_t buffer_size() const noexcept { return size_; }
  /** @brief Buffers received into and not given back. */
  [[nodiscard]] std::size_t in_use() const noexcept { return in_use_.load(std::memory_order_relaxed); }

private:
  friend class uring_buffer;
  friend class detail::uring_receive_queue;

  /** @brief What a receiver that has not given a buffer out yet notes about it. */
  struct note {
    std::uint32_t size;
    std::uint16_t next;
  };

  RELOCO_API result<void> open_on(const detail::uring_ring &ring RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  std::atomic<std::uint16_t> &next_group, std::size_t count, std::size_t size) noexcept;
  /** @brief Buffer @p index holds received data now. */
  void taken(std::uint16_t index) const noexcept {
    RELOCO_ASSERT(index < count_, "io: the kernel named a buffer the pool does not have");
    in_use_.fetch_add(1, std::memory_order_relaxed);
  }
  /** @brief Hands buffer @p index to the kernel again. */
  RELOCO_API void give_back(std::uint16_t index) const noexcept;
  RELOCO_UNSAFE("the buffer is in use, by the caller") RELOCO_API std::byte *data(std::uint16_t index) const noexcept;
  RELOCO_UNSAFE("the buffer is in use, by the caller")
  RELOCO_API note &note_of(std::uint16_t index) const noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_UNSAFE("the caller holds lock_, or is alone with the pool")
  RELOCO_API void push(std::uint16_t index) const noexcept;

  value_ptr<const detail::uring_ring> ring_{};
  std::byte *map_{nullptr}; // the ring of free buffers, the notes, the buffers
  std::size_t map_size_{0};
  std::size_t count_{0};
  std::size_t size_{0};
  std::size_t notes_at_{0};
  std::size_t buffers_at_{0};
  std::uint16_t group_{0};
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable posix_sync::mutex lock_{};
  RELOCO_UNSAFE("the end of the ring of free buffers: changed only under lock_") mutable std::uint16_t tail_ { 0 };
  mutable std::atomic<std::size_t> in_use_{0};
};

namespace detail {

/** @brief The request of a stream, apart from who takes its completions. */
struct uring_stream_request {
  std::uint8_t op;
  uring_fd fd;
  std::uint32_t flags;
  uring_extras extras;
};

/**
 * @brief A request that goes on, and the items it brought that nobody took yet, kept in a @p Queue (used under one
 * lock): `item_type`, `request()`, `push(completion)` (returns whether there is room for more), `passed(completion)`
 * (whether what ended the request no longer holds), `pop()`, `empty()`.
 */
template <typename Reactor, typename Queue> class uring_stream : private uring_sink {
public:
  using reactor_type = Reactor;
  using item_type = typename Queue::item_type;
  using cancel_signal = typename Reactor::cancel_signal;
  using handler_type = typename item_wait<Reactor, item_type, uring_stream>::handler_type;

  uring_stream(const uring_stream &) = delete;
  uring_stream &operator=(const uring_stream &) = delete;

  /** @brief Waits for the next item: @p handler gets it, on the reactor. One wait at a time. */
  template <typename Handler>
  void async_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    RELOCO_ASSERT(!busy(), "io: a wait started while the previous one is still running");
    run();
    wait_.start(std::forward<Handler>(handler), nullptr);
  }
  /** @brief `async_next` that ends with `operation_canceled` when @p cancel is emitted. Nothing that arrived is lost:
   * the next wait gets it. */
  template <typename Handler>
  void async_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSERT(!busy(), "io: a wait started while the previous one is still running");
    run();
    wait_.start(std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Ends a pending wait with `operation_canceled`, unless an item is there. */
  void cancel() noexcept { wait_.cancel(); }
  /** @brief A wait is pending. */
  [[nodiscard]] bool busy() const noexcept { return wait_.busy(); }

  /** @brief Takes the request back from the kernel, and ends a pending wait as `cancel` does. What has arrived stays,
   * for the next waits. Not while another thread calls `async_next`. */
  void stop() noexcept {
    (void)watch_.cancel();
    {
      const guard g(wait_.lock());
      active_ = false;
    }
    wait_.cancel();
  }

  /** @brief For `next`'s awaiter: ends the wait without calling its handler. */
  void abandon_next() noexcept { wait_.abandon(); }

protected:
  template <typename... Args>
  explicit uring_stream(const Reactor &r RELOCO_LIFETIMEBOUND, Args &&...args) noexcept
      : uring_sink(&uring_stream::take), reactor_(std::addressof(r)), queue_(std::forward<Args>(args)...),
        wait_(r, *this) {
    watch_.on_ready([](io_events) noexcept {}); // completions come through take()
  }
  ~uring_stream() = default;

private:
  using wait_type = item_wait<Reactor, item_type, uring_stream>;
  friend wait_type;
  using guard = typename wait_type::guard;

  /** @brief Starts the request, unless it runs or there is something to give out first. */
  void run() noexcept {
    {
      const guard g(wait_.lock());
      if (active_ || failed_.has_value() || !queue_.empty()) {
        return;
      }
    }
    (void)watch_.cancel(); // done with the previous request, which goes away
    uring_stream_request q = queue_.request();
    RELOCO_UNSAFE("this stream does not move, and watch_, destroyed first, waits until the kernel is done with the "
                  "request, so the sink is never called on a dead stream; reactor_ outlives the stream") {
      q.extras.sink = static_cast<uring_sink *>(this);
      request_.emplace(uring_request(q.op, q.fd, nullptr, 0, 0, q.flags, q.extras));
      active_ = true; // nobody else looks at it until the request is armed
      if (auto armed = watch_.arm(*reactor_, uring_source(*request_), interest::readable(), trigger::oneshot); !armed) {
        active_ = false;
        failed_ = armed.error();
      }
    }
  }

  /** @brief The sink: a completion, on the thread that collects them. */
  static bool take(uring_sink &sink, const uring_completion &c, bool last) noexcept {
    RELOCO_UNSAFE("only this class's constructor gives this function to a sink, so sink is a uring_stream") {
      auto &self = static_cast<uring_stream &>(sink);
      const guard g(self.wait_.lock());
      const bool room = self.queue_.push(c);
      if (!last) {
        self.wait_.arrived();
        return room;
      }
      // Cancelled to pause it, or because the thread that submitted it exited: no error either way.
      const bool cancelled = c.res == -ECANCELED || c.res == -EINTR;
      const bool again = room && (cancelled || self.queue_.passed(c));
      self.active_ = again;
      // While there are items the error can wait: the request starts again once they are taken, and gives it again.
      if (c.res < 0 && !cancelled && !again && self.queue_.empty()) {
        self.failed_ = from_errno(-c.res);
      }
      self.wait_.arrived();
      return again;
    }
  }

  [[nodiscard]] optional<result<item_type>> take_item() noexcept {
    if (!queue_.empty()) {
      return optional<result<item_type>>(result<item_type>(queue_.pop()));
    }
    if (failed_.has_value()) {
      const error e = *std::exchange(failed_, nullopt);
      return optional<result<item_type>>(result<item_type>(reloco::unexpected(e)));
    }
    return nullopt;
  }
  [[nodiscard]] optional<result<item_type>> last_item() noexcept { return nullopt; }

  value_ptr<const Reactor> reactor_;
  optional<uring_request> request_{};
  Queue queue_; // this and the next two under wait_'s lock
  optional<error> failed_{};
  bool active_{false};
  wait_type wait_;
  typename Reactor::watch watch_{}; // destroyed first: takes the request back from the kernel
};

/** @brief Accepted connections. */
template <std::size_t Backlog, std::size_t Reserve> class uring_accept_queue {
public:
  using item_type = owned_c_fd;

  explicit uring_accept_queue(uring_fd listener) noexcept : listener_(listener) {}
  uring_accept_queue(const uring_accept_queue &) = delete;
  uring_accept_queue &operator=(const uring_accept_queue &) = delete;
  ~uring_accept_queue() {
    while (!empty()) {
      (void)pop();
    }
  }

  [[nodiscard]] uring_stream_request request() const noexcept {
    uring_stream_request q{IORING_OP_ACCEPT, listener_, static_cast<std::uint32_t>(SOCK_NONBLOCK | SOCK_CLOEXEC),
                           uring_extras()};
    q.extras.priority = IORING_ACCEPT_MULTISHOT;
    return q;
  }
  bool push(const uring_completion &c) noexcept {
    if (c.res >= 0) {
      if (count_ == connections_.size()) {
        close_connection(c.res); // Reserve more came while the kernel was being told to stop
        return false;
      }
      connections_[(first_ + count_) % connections_.size()] = c.res;
      ++count_;
    }
    return count_ < Backlog;
  }
  [[nodiscard]] static bool passed(const uring_completion &) noexcept { return false; }
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] owned_c_fd pop() noexcept {
    const int fd = connections_[first_];
    first_ = (first_ + 1U) % connections_.size();
    --count_;
    RELOCO_UNSAFE("the kernel gave this descriptor to this queue alone, which gives it out once") {
      return owned_c_fd::from_raw(fd);
    }
  }

private:
  static void close_connection(int fd) noexcept {
    RELOCO_UNSAFE("the kernel has just given this descriptor to this queue alone") {
      const owned_c_fd closed = owned_c_fd::from_raw(fd);
    }
  }

  uring_fd listener_;
  array<int, Backlog + Reserve> connections_{};
  std::size_t first_{0};
  std::size_t count_{0};
};

/** @brief Received buffers, linked through the pool's notes. */
class RELOCO_POINTER uring_receive_queue {
public:
  using item_type = uring_buffer;

  uring_receive_queue(uring_fd fd, const uring_buffer_pool &pool RELOCO_LIFETIMEBOUND, int flags) noexcept
      : pool_(std::addressof(pool)), fd_(fd), flags_(static_cast<std::uint32_t>(flags)) {}
  uring_receive_queue(const uring_receive_queue &) = delete;
  uring_receive_queue &operator=(const uring_receive_queue &) = delete;
  ~uring_receive_queue() {
    while (!empty()) {
      (void)pop();
    }
  }

  [[nodiscard]] RELOCO_API uring_stream_request request() const noexcept;
  RELOCO_API bool push(const uring_completion &c) noexcept;
  /** @brief The pool was empty, and is not any more: buffers came back before the news did. */
  [[nodiscard]] RELOCO_API bool passed(const uring_completion &c) const noexcept;
  [[nodiscard]] bool empty() const noexcept { return count_ == 0 && !ended_; }
  [[nodiscard]] RELOCO_LT_RETURN(pool) RELOCO_API uring_buffer pop() noexcept;

private:
  RELOCO_LT(pool) value_ptr<const uring_buffer_pool> pool_;
  uring_fd fd_;
  std::uint32_t flags_;
  std::size_t count_{0};
  std::uint16_t first_{0};
  std::uint16_t last_{0};
  bool ended_{false};
};

} // namespace detail

/**
 * @brief Accepts connections on a listening socket, one after another, with one request (Linux 5.19). Its items are
 * `owned_c_fd`: non-blocking, close-on-exec. @p Backlog connections wait inside it at most. With it, a connection is
 * closed unseen only if more arrive than the ring can report while the kernel is being told to stop.
 */
template <typename Reactor, std::size_t Backlog = 64>
class uring_acceptor final
    : public detail::uring_stream<Reactor,
                                  detail::uring_accept_queue<Backlog, Reactor::platform_type::completion_entries>> {
public:
  /** @brief @p listener must stay open until this is destroyed. */
  explicit uring_acceptor(const Reactor &r RELOCO_LIFETIMEBOUND, uring_fd listener) noexcept
      : detail::uring_stream<Reactor, detail::uring_accept_queue<Backlog, Reactor::platform_type::completion_entries>>(
            r, listener) {}
  ~uring_acceptor() = default;
  uring_acceptor(const uring_acceptor &) = delete;
  uring_acceptor &operator=(const uring_acceptor &) = delete;
};

/**
 * @brief Receives from a connected socket into buffers of a pool, with one request (Linux 6.0). Its items are
 * `uring_buffer`. An empty one is the end of a stream (each later wait gives it again), or an empty datagram.
 */
template <typename Reactor>
class uring_receiver final : public detail::uring_stream<Reactor, detail::uring_receive_queue> {
public:
  /** @brief @p fd must stay open until this is destroyed; @p flags as for `recv(2)`. */
  uring_receiver(const Reactor &r RELOCO_LIFETIMEBOUND, uring_fd fd, const uring_buffer_pool &pool RELOCO_LIFETIMEBOUND,
                 int flags = 0) noexcept
      : detail::uring_stream<Reactor, detail::uring_receive_queue>(r, fd, pool, flags) {}
  ~uring_receiver() = default;
  uring_receiver(const uring_receiver &) = delete;
  uring_receiver &operator=(const uring_receiver &) = delete;
};

} // namespace reloco::io

namespace reloco {

template <>
struct RELOCO_UNSAFE("the ring of free buffers is guarded by the pool's lock, and a buffer in use belongs to its one "
                     "holder; open and close are not const") is_sync<io::uring_buffer_pool> : std::true_type {};
template <>
struct RELOCO_UNSAFE("exclusive use of a buffer's bytes, and a borrow of the Sync pool, which takes buffers back on "
                     "any thread") is_send<io::uring_buffer> : std::true_type {};
template <> struct RELOCO_UNSAFE("shared access only reads the bytes") is_sync<io::uring_buffer> : std::true_type {};
template <typename Platform, std::size_t Backlog>
struct RELOCO_UNSAFE("under a multi-threaded reactor the queue changes only under the stream's lock, the handler is "
                     "Send (async_next requires it), and the reactor is Sync and outlives the stream")
    is_send<io::uring_acceptor<io::basic_reactor<Platform, io::multi_threaded>, Backlog>> : std::true_type {};
template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the queue changes only under the stream's lock, the handler is "
                     "Send (async_next requires it), and the reactor and the pool are Sync and outlive the stream")
    is_send<io::uring_receiver<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "uring_stream.ipp"
#endif

#endif // RELOCO_IO_HAS_URING_STREAMS && RELOCO_HAS_POSIX_FD
