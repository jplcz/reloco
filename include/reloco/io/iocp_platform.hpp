// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file iocp_platform.hpp
 * @brief `reloco::io::iocp_platform`: a reactor platform on a Windows I/O completion port. A source is an
 * `iocp_request`: a whole operation (read, write, send, receive, accept, connect) that Windows carries out and
 * reports when it is done. Start them with `io_op` or, in a coroutine, `submit` (`op.hpp`).
 *
 * A completion port knows nothing of readiness, so there is no watching a handle for `readable`, and no `wait_ready`.
 * Timers, events, signals, tasks and everything else are there. `fd_ops.hpp`, `async_fd.hpp`, `buffered.hpp` and
 * `sockets.hpp` work on sockets, through requests.
 *
 * - Handles must be opened for overlapped I/O: files and pipes with `FILE_FLAG_OVERLAPPED`, sockets with
 *   `WSA_FLAG_OVERLAPPED` (which `socket()` sets). The program calls `WSAStartup` itself.
 * - The first request on a handle ties it to that reactor for good (a Windows rule). Using it with a second reactor
 *   aborts, since the completion would arrive at the wrong one.
 * - Link with `ws2_32` (the CMake target does).
 *
 * The buffer belongs to Windows until the request finishes. Cancelling or destroying the watch, `io_op` or awaiter of
 * a request cancels it (`CancelIoEx`) and waits until Windows has let go of it.
 *
 * With `multi_threaded`, starting and cancelling requests get the waiting thread out of the port first.
 */

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "reactor.hpp"

#if defined(_WIN32) && !defined(RELOCO_KERNEL)
#define RELOCO_IO_HAS_IOCP 1

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// winsock2.h before windows.h, which would otherwise bring in the old winsock.h.
#include <winsock2.h>

#include <windows.h>
#include <ws2tcpip.h>

#include "../windows/error.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

#ifndef RELOCO_IO_IOCP_ENTRIES
/** @brief Completions an `iocp` reactor collects at once. */
#define RELOCO_IO_IOCP_ENTRIES 64
#endif

namespace reloco::io {

class iocp_request;

/** @brief Locks for `basic_reactor<..., multi_threaded>` on Windows (`SRWLOCK`, `CONDITION_VARIABLE`). */
struct windows_sync {
  class condition;

  class mutex {
  public:
    mutex() noexcept = default;
    mutex(const mutex &) = delete;
    mutex &operator=(const mutex &) = delete;
    RELOCO_API void lock() noexcept;
    RELOCO_UNSAFE("the calling thread holds the lock") RELOCO_API void unlock() noexcept;

  private:
    friend class condition;
    SRWLOCK m_ = SRWLOCK_INIT;
  };

  class condition {
  public:
    condition() noexcept = default;
    condition(const condition &) = delete;
    condition &operator=(const condition &) = delete;
    /** @brief Releases @p m, sleeps until notified or until @p deadline (on `reloco::instant::now()`'s clock),
     * takes @p m again. May return early. */
    RELOCO_API void wait(mutex &m, const optional<reloco::instant> &deadline) noexcept;
    RELOCO_API void notify_one() noexcept;
    RELOCO_API void notify_all() noexcept;

  private:
    CONDITION_VARIABLE c_ = CONDITION_VARIABLE_INIT;
  };

  using thread_id = DWORD; // never 0 for a thread
  [[nodiscard]] static thread_id current_thread() noexcept { return ::GetCurrentThreadId(); }
};

namespace detail {

struct iocp_watch_data {
  value_ptr<const watch_base> owner{};
  optional<iocp_request &> request{};
  std::uintptr_t backend{0}; // which reactor's, to tell when a handle is used with two; never dereferenced
  bool in_kernel{false};     // Windows holds the request's OVERLAPPED and buffer
  bool cancelling{false};
};

/** @brief What Windows is given: its OVERLAPPED first, so that a completion leads back to the watch. */
struct iocp_block {
  OVERLAPPED overlapped{};
  iocp_watch_data *watch{nullptr};
};

namespace windows {
using reloco::windows::from_code;
/** @brief A wait in milliseconds: `INFINITE` for no deadline, otherwise rounded up. */
[[nodiscard]] RELOCO_API DWORD timeout_ms(reloco::instant now, const optional<reloco::instant> &deadline) noexcept;
} // namespace windows

} // namespace detail

/** @brief Where `iocp_request::receive_from` puts the sender of a datagram. */
struct iocp_sender {
  sockaddr_storage address{};
  int length{0};
};

/**
 * @brief One operation for Windows to carry out, and its outcome. Make one with the named functions, then hand it to
 * `io_op` or `submit`; it is used once. Buffers are borrowed until it finishes or its owner is destroyed.
 */
class RELOCO_POINTER iocp_request {
public:
  /** @brief Reads up to `buf.size()` bytes of a file or pipe. An overlapped file has no position of its own: give
   * @p offset. Pipes ignore it. 0 bytes is the end. */
  [[nodiscard]] static iocp_request read(HANDLE h RELOCO_LIFETIMEBOUND, span<std::byte> buf RELOCO_LIFETIMEBOUND,
                                         std::uint64_t offset = 0) noexcept {
    RELOCO_UNSAFE("the buffer is only written through: its span is mutable") {
      return iocp_request(op::read, h, buf.data(), clamp(buf.size()), offset, 0);
    }
  }
  /** @brief Writes up to `buf.size()` bytes to a file, at @p offset, or to a pipe. */
  [[nodiscard]] static iocp_request write(HANDLE h RELOCO_LIFETIMEBOUND, span<const std::byte> buf RELOCO_LIFETIMEBOUND,
                                          std::uint64_t offset = 0) noexcept {
    RELOCO_UNSAFE("a write only reads its buffer, whatever the type WriteFile takes") {
      return iocp_request(op::write, h, const_cast<std::byte *>(buf.data()), clamp(buf.size()), offset, 0);
    }
  }
  /** @brief Receives up to `buf.size()` bytes from a connected socket; @p flags as for `WSARecv`. */
  [[nodiscard]] static iocp_request recv(SOCKET s, span<std::byte> buf RELOCO_LIFETIMEBOUND, DWORD flags = 0) noexcept {
    return iocp_request(op::recv, to_handle(s), buf.data(), clamp(buf.size()), 0, flags);
  }
  /** @brief Sends up to `buf.size()` bytes on a connected socket. */
  [[nodiscard]] static iocp_request send(SOCKET s, span<const std::byte> buf RELOCO_LIFETIMEBOUND,
                                         DWORD flags = 0) noexcept {
    RELOCO_UNSAFE("a send only reads its buffer, whatever the type WSASend takes") {
      return iocp_request(op::send, to_handle(s), const_cast<std::byte *>(buf.data()), clamp(buf.size()), 0, flags);
    }
  }
  /** @brief Receives one datagram into @p buf, and who sent it into @p from, both borrowed until it finishes. What does
   * not fit is lost. */
  [[nodiscard]] static iocp_request receive_from(SOCKET s, span<std::byte> buf RELOCO_LIFETIMEBOUND,
                                                 iocp_sender &from RELOCO_LIFETIMEBOUND) noexcept {
    iocp_request r(op::receive_from, to_handle(s), buf.data(), clamp(buf.size()), 0, 0);
    RELOCO_UNSAFE("from is borrowed until the request finishes, as the buffer is") { r.sender_ = std::addressof(from); }
    return r;
  }
  /** @brief Sends @p buf as one datagram to @p to (a `sockaddr_in` or `sockaddr_in6`; copied). */
  template <typename SockAddr>
  [[nodiscard]] static iocp_request send_to(SOCKET s, span<const std::byte> buf RELOCO_LIFETIMEBOUND,
                                            const SockAddr &to) noexcept {
    static_assert(std::is_same_v<SockAddr, sockaddr_in> || std::is_same_v<SockAddr, sockaddr_in6>,
                  "io: send_to takes a sockaddr_in or a sockaddr_in6");
    RELOCO_UNSAFE("a send only reads its buffer, whatever the type WSASendTo takes; addresses_ has room for either "
                  "address type") {
      iocp_request r(op::send_to, to_handle(s), const_cast<std::byte *>(buf.data()), clamp(buf.size()), 0, 0);
      static_assert(sizeof(SockAddr) <= sizeof(r.addresses_));
      std::memcpy(r.addresses_.data(), std::addressof(to), sizeof(SockAddr));
      r.address_length_ = static_cast<int>(sizeof(SockAddr));
      return r;
    }
  }
  /** @brief Sends up to @p count bytes of @p file, from @p offset on, on a connected socket. Not beyond the file's end,
   * where it fails. Moves the position of a file opened without `FILE_FLAG_OVERLAPPED`: nothing else may use that
   * handle meanwhile. */
  [[nodiscard]] static iocp_request transmit(SOCKET s, HANDLE file RELOCO_LIFETIMEBOUND, std::uint64_t offset,
                                             std::size_t count) noexcept {
    iocp_request r(op::transmit, to_handle(s), nullptr, clamp(count), offset, 0);
    r.file_ = file;
    return r;
  }
  /** @brief Accepts a connection on an IPv4 or IPv6 stream socket. The outcome is its `SOCKET`, the caller's to
   * close. One that nobody takes is closed with the request. */
  [[nodiscard]] static iocp_request accept(SOCKET s) noexcept {
    return iocp_request(op::accept, to_handle(s), nullptr, 0, 0, 0);
  }
  /** @brief Connects a stream socket to @p to (a `sockaddr_in` or `sockaddr_in6`; copied), binding it first if it is
   * not bound. The outcome is 0. */
  template <typename SockAddr> [[nodiscard]] static iocp_request connect(SOCKET s, const SockAddr &to) noexcept {
    static_assert(std::is_same_v<SockAddr, sockaddr_in> || std::is_same_v<SockAddr, sockaddr_in6>,
                  "io: connect takes a sockaddr_in or a sockaddr_in6");
    iocp_request r(op::connect, to_handle(s), nullptr, static_cast<DWORD>(sizeof(SockAddr)), 0, 0);
    static_assert(sizeof(SockAddr) <= sizeof(r.addresses_));
    RELOCO_UNSAFE("addresses_ has room for a SockAddr (asserted above)") {
      std::memcpy(r.addresses_.data(), std::addressof(to), sizeof(SockAddr));
    }
    return r;
  }

  /**
   * @brief Waits until something changes in directory @p dir (opened overlapped, with `FILE_LIST_DIRECTORY`): fills
   * @p buf, aligned for a `DWORD`, with `FILE_NOTIFY_INFORMATION` records. @p filter as for `ReadDirectoryChangesW`.
   * The outcome is the bytes filled; 0 if there were more changes than fit. `file_watch.hpp` builds on it.
   */
  [[nodiscard]] static iocp_request watch_directory(HANDLE dir RELOCO_LIFETIMEBOUND,
                                                    span<std::byte> buf RELOCO_LIFETIMEBOUND, DWORD filter) noexcept {
    return iocp_request(op::watch, dir, buf.data(), clamp(buf.size()), 0, filter);
  }

  iocp_request(const iocp_request &) = delete;
  iocp_request &operator=(const iocp_request &) = delete;
  iocp_request &operator=(iocp_request &&) = delete;
  /** @brief Only before it is started: Windows keeps its address. */
  RELOCO_API iocp_request(iocp_request &&other) noexcept;
  RELOCO_API ~iocp_request();

  /**
   * @brief The outcome, once finished: the bytes moved, or the accepted socket. Taken once.
   * `operation_canceled` if it was cancelled first, `invalid_state` if it has not finished or was taken before.
   */
  [[nodiscard]] RELOCO_API result<std::size_t> take_outcome() noexcept;

private:
  friend struct iocp_platform;
  enum class op : std::uint8_t { read, write, recv, send, receive_from, send_to, transmit, accept, connect, watch };
  enum class stage : std::uint8_t { fresh, started, finished, taken };

  iocp_request(op what, HANDLE h RELOCO_LIFETIMEBOUND, std::byte *data RELOCO_LIFETIMEBOUND, DWORD length,
               std::uint64_t offset, DWORD flags) noexcept
      : handle_(h), data_(data), offset_(offset), length_(length), flags_(flags), op_(what) {}

  static HANDLE to_handle(SOCKET s) noexcept {
    RELOCO_UNSAFE("a socket is a kernel handle, which the I/O functions take as one") {
      return reinterpret_cast<HANDLE>(s);
    }
  }
  [[nodiscard]] SOCKET socket() const noexcept {
    RELOCO_UNSAFE("handle_ was made from a SOCKET by to_handle") { return reinterpret_cast<SOCKET>(handle_); }
  }
  [[nodiscard]] static DWORD clamp(std::size_t n) noexcept {
    return n > 0x7FFFF000U ? 0x7FFFF000U : static_cast<DWORD>(n);
  }
  [[nodiscard]] bool on_socket() const noexcept { return op_ != op::read && op_ != op::write && op_ != op::watch; }

  /** @brief Hands it to Windows. @return 0 if a completion will come, otherwise why it failed at once. */
  RELOCO_API DWORD begin() noexcept;
  RELOCO_API DWORD begin_accept() noexcept;
  RELOCO_API DWORD begin_connect() noexcept;
  RELOCO_API DWORD begin_transmit() noexcept;
  /** @brief Its completion was collected: works out the outcome. */
  RELOCO_API void complete() noexcept;
  RELOCO_API void finish(DWORD code, DWORD bytes) noexcept;

  // AcceptEx writes the local and the remote address, each with 16 bytes to spare.
  static constexpr std::size_t address_room = sizeof(sockaddr_in6) + 16;

  detail::iocp_block block_{};
  HANDLE handle_;
  std::byte *data_;
  std::uint64_t offset_;
  SOCKET accepted_{INVALID_SOCKET};
  result<std::size_t> outcome_{reloco::unexpected(error::invalid_state)};
  iocp_sender *sender_{nullptr};
  HANDLE file_{nullptr};
  int address_length_{0};
  DWORD length_;
  DWORD flags_;
  op op_;
  stage stage_{stage::fresh};
  alignas(sockaddr_in6) array<std::byte, 2 * address_room> addresses_{};
};

/** @brief What a watch on `iocp_platform` watches: a request, armed `oneshot`. The watch reports `readable` once the
 * request finished, however it ended. */
class RELOCO_POINTER iocp_source {
public:
  explicit iocp_source(iocp_request &request RELOCO_LIFETIMEBOUND) noexcept : request_(request) {}
  [[nodiscard]] iocp_request &request() const noexcept { return *request_; }

private:
  optional<iocp_request &> request_;
};

struct iocp_platform {
  using source_type = iocp_source;
  /** @brief The operation type `io_op` and `submit` take. */
  using request_type = iocp_request;
  /** @brief Locks for `basic_reactor<..., multi_threaded>`. */
  using sync = windows_sync;
  /** @brief `wait` delivers completions itself (so `cancel` lets a wait in progress finish first). */
  static constexpr bool delivers_in_wait = true;
  /** @brief `detach` has to collect completions, which only one thread at a time may do. */
  static constexpr bool concurrent_control = false;

  struct backend_type {
    HANDLE port{nullptr};
    std::atomic<bool> wake_pending{false}; // a wakeup is in the port
    bool woken{false};                     // detach() collected it: the next wait must not sleep
    array<OVERLAPPED_ENTRY, RELOCO_IO_IOCP_ENTRIES> entries{};
  };
  using watch_data = detail::iocp_watch_data;

  RELOCO_API static result<void> open(backend_type &b) noexcept;
  RELOCO_API static void close(backend_type &b) noexcept;
  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type source RELOCO_LIFETIME_CAPTURE_BY(w), interest,
                             trigger how) noexcept {
    if (how != trigger::oneshot) {
      return reloco::unexpected(error::unsupported_operation); // a request finishes once
    }
    RELOCO_UNSAFE("the watch's data is part of w, which does not move: the link back to it dies with it") {
      const watch_base *const self = std::addressof(static_cast<const watch_base &>(w));
      w.platform_data().owner = self;
    }
    watch_data &d = w.platform_data();
    d.request = source.request();
    if (auto r = start(b, d); !r) {
      d.request = nullopt;
      return r;
    }
    return {};
  }
  template <typename Watch> static result<void> modify(backend_type &, Watch &, interest, trigger) noexcept {
    return reloco::unexpected(error::unsupported_operation); // a request is used once
  }
  template <typename Watch> static void detach(backend_type &b, Watch &w) noexcept {
    withdraw(b, w.platform_data());
    w.platform_data().request = nullopt;
  }
  template <typename Watch> static void repoll(backend_type &, Watch &) noexcept {}

  RELOCO_API static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept;
  RELOCO_API static void interrupt(backend_type &b) noexcept;

private:
  RELOCO_API static result<void> start(backend_type &b, watch_data &d) noexcept;
  RELOCO_API static void withdraw(backend_type &b, watch_data &d) noexcept;
  /** @brief Sleeps at most @p ms for completions and hands them out. */
  RELOCO_API static result<void> collect(backend_type &b, DWORD ms, bool in_wait) noexcept;
};

} // namespace reloco::io

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "iocp_platform.ipp"
#endif

#else
#define RELOCO_IO_HAS_IOCP 0
#endif
