// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file epoll_platform.hpp
 * @brief `reloco::io::epoll_platform`: a reactor platform on Linux `epoll`. Sources are file descriptors.
 *
 * All three triggers map onto the kernel's own: `level` is plain epoll, `edge` is `EPOLLET`, `oneshot` is
 * `EPOLLONESHOT` (re-enabled by `rearm`). The kernel re-reports level readiness by itself, so `repoll` does
 * nothing. Wakeups go through an `eventfd` in the epoll set.
 *
 * A descriptor may have one watch for `writable` alone and one for anything else, so that a read and a write can wait
 * at the same time: the former are in an epoll set of their own, which is itself watched by the main one. Epoll refuses
 * more with `already_exists`. Cancel an armed watch before closing its descriptor: epoll tracks the open file, not the
 * number, so a descriptor closed while a `dup` of it stays open keeps reporting. A oneshot watch that has fired may
 * stay.
 *
 * `basic_epoll_platform<MaxEvents>` takes up to `MaxEvents` events per `epoll_wait`; the buffer lives in the
 * reactor, not on the stack.
 */

#include "../array.hpp"
#include "detail/fd_claims.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_POSIX && defined(__linux__) && RELOCO_HAS_INCLUDE("sys/epoll.h")
#define RELOCO_IO_HAS_EPOLL 1

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include <sys/epoll.h>
#include <unistd.h>

#ifndef RELOCO_IO_MAX_EVENTS
/** @brief Events taken per kernel wait by the epoll and kqueue platforms. */
#define RELOCO_IO_MAX_EVENTS 64
#endif

namespace reloco::io {

template <std::size_t MaxEvents = RELOCO_IO_MAX_EVENTS> struct basic_epoll_platform {
  static_assert(MaxEvents > 0 && MaxEvents <= 0x7FFFFFFF, "io: MaxEvents out of range");

  using source_type = int;
  /** @brief Locks for `basic_reactor<..., multi_threaded>`. */
  using sync = posix_sync;
  /** @brief `wait` delivers readiness itself (so `cancel` lets a wait in progress finish first). */
  static constexpr bool delivers_in_wait = true;
  /** @brief The kernel lets descriptors be added and removed while another thread waits. */
  static constexpr bool concurrent_control = true;

  struct backend_type {
    int epoll_fd{-1};
    int write_fd{-1}; // the set of the watches for `writable` alone
    posix_wakeup wakeup{};
    detail::fd_claims claims{};
    array<epoll_event, MaxEvents> events{};
  };

  struct watch_data {
    int fd{-1};
    bool writes{false}; // it is in write_fd
    detail::fd_claim claim{};
  };

  static result<void> open(backend_type &b) noexcept {
    b.epoll_fd = ::epoll_create1(EPOLL_CLOEXEC);
    if (b.epoll_fd < 0) {
      return reloco::unexpected(detail::posix::last_error());
    }
    if (auto r = b.wakeup.open(); !r) {
      close(b);
      return r;
    }
    b.write_fd = ::epoll_create1(EPOLL_CLOEXEC);
    if (b.write_fd < 0) {
      const error e = detail::posix::last_error();
      close(b);
      return reloco::unexpected(e);
    }
    epoll_event ev{};
    ev.events = EPOLLIN;
    epoll_event writes{};
    writes.events = EPOLLIN;
    RELOCO_UNSAFE(
        "ev and writes are locals the calls read; data.ptr is only compared by wait(): null marks the wakeup, "
        "and the backend itself the other set") {
      ev.data.ptr = nullptr;
      writes.data.ptr = std::addressof(b);
      if (::epoll_ctl(b.epoll_fd, EPOLL_CTL_ADD, b.wakeup.fd(), &ev) != 0 ||
          ::epoll_ctl(b.epoll_fd, EPOLL_CTL_ADD, b.write_fd, &writes) != 0) {
        const error e = detail::posix::last_error();
        close(b);
        return reloco::unexpected(e);
      }
    }
    return {};
  }

  static void close(backend_type &b) noexcept {
    b.wakeup.close();
    for (const int fd : {std::exchange(b.write_fd, -1), std::exchange(b.epoll_fd, -1)}) {
      if (fd >= 0) {
        (void)::close(fd);
      }
    }
  }

  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type fd, interest what, trigger how) noexcept {
    if (fd < 0) {
      return reloco::unexpected(error::bad_file_descriptor);
    }
    w.platform_data().fd = fd;
    result<void> r = add(b, w, what, how);
    if (!r) {
      w.platform_data().fd = -1;
    }
    return r;
  }

  template <typename Watch> static result<void> modify(backend_type &b, Watch &w, interest what, trigger how) noexcept {
    if (w.platform_data().claim.held() && w.platform_data().writes == only_writes(what)) {
      result<void> r = control(b, EPOLL_CTL_MOD, w, what, how);
      if (r || r.error() != error::not_found) {
        return r;
      }
      b.claims.drop(w.platform_data().claim); // its descriptor was closed, and the number is another one's now
    }
    remove(b, w.platform_data());
    return add(b, w, what, how);
  }

  template <typename Watch> static void detach(backend_type &b, Watch &w) noexcept {
    watch_data &d = w.platform_data();
    remove(b, d);
    d.fd = -1;
  }

  template <typename Watch> static void repoll(backend_type &, Watch &) noexcept {}

  static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
    const result<bool> writes = deliver(b, b.epoll_fd, detail::posix::timeout_ms(reloco::instant::now(), deadline));
    if (!writes) {
      return reloco::unexpected(writes.error());
    }
    if (*writes) {
      const result<bool> r = deliver(b, b.write_fd, 0);
      if (!r) {
        return reloco::unexpected(r.error());
      }
    }
    return {};
  }

  static void interrupt(backend_type &b) noexcept { b.wakeup.signal(); }

private:
  /** @brief Waits for what is in the set @p from, and tells the watches; whether there is something in `write_fd`. */
  static result<bool> deliver(backend_type &b, int from, int timeout) noexcept {
    bool writes = false;
    // events has MaxEvents entries, the count epoll_wait is given; each event carries the pointer control() stored, of
    // a watch that is alive while it is registered, or one of the two marks of open()
    RELOCO_UNSAFE("events holds MaxEvents slots, and epoll_wait writes at most that many") {
      const int n = ::epoll_wait(from, b.events.data(), static_cast<int>(MaxEvents), timeout);
      if (n < 0) {
        if (errno == EINTR) {
          return false; // a signal: the reactor looks again
        }
        return reloco::unexpected(detail::posix::last_error());
      }
      for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
        const epoll_event ev = b.events[i];
        if (ev.data.ptr == nullptr) {
          b.wakeup.drain();
        } else if (ev.data.ptr == std::addressof(b)) {
          writes = true;
        } else {
          static_cast<watch_base *>(ev.data.ptr)->deliver(from_epoll(ev.events));
        }
      }
    }
    return writes;
  }

  [[nodiscard]] static bool only_writes(interest what) noexcept {
    return what.any_of(io_events::writable()) && !what.any_of(io_events::readable() | io_events::priority());
  }

  template <typename Watch> static result<void> add(backend_type &b, Watch &w, interest what, trigger how) noexcept {
    w.platform_data().writes = only_writes(what);
    result<void> r = control(b, EPOLL_CTL_ADD, w, what, how);
    if (r) {
      watch_data &d = w.platform_data();
      b.claims.take(d.claim, d.fd, d.writes ? 1U : 0U);
    }
    return r;
  }
  static void remove(backend_type &b, watch_data &d) noexcept {
    if (!d.claim.held()) {
      return;
    }
    b.claims.drop(d.claim);
    epoll_event ev{}; // Linux before 2.6.9 wants a non-null event even for DEL
    RELOCO_UNSAFE("ev is a live local the call reads (Linux before 2.6.9 needs it even for DEL)") {
      (void)::epoll_ctl(d.writes ? b.write_fd : b.epoll_fd, EPOLL_CTL_DEL, d.fd, &ev);
    } // EBADF/ENOENT: already gone
  }

  template <typename Watch>
  static result<void> control(backend_type &b, int op, Watch &w, interest what, trigger how) noexcept {
    const int fd = w.platform_data().fd;
    const int set = w.platform_data().writes ? b.write_fd : b.epoll_fd;
    epoll_event ev{};
    ev.events = to_epoll(what, how);
    // the pointer is only handed back to deliver() while w stays registered
    RELOCO_UNSAFE("the watch is registered while this pointer is in the kernel: detach deletes it before the watch "
                  "goes away, so deliver() only gets live watches") {
      ev.data.ptr = static_cast<watch_base *>(std::addressof(w));
    }
    RELOCO_UNSAFE("ev is a live local the call reads, and both sets belong to this backend") {
      if (::epoll_ctl(set, op, fd, &ev) != 0) {
        return reloco::unexpected(detail::posix::last_error());
      }
    }
    return {};
  }

  [[nodiscard]] static std::uint32_t to_epoll(interest what, trigger how) noexcept {
    std::uint32_t e = 0;
    if (what.any_of(io_events::readable())) {
      e |= EPOLLIN;
    }
    if (what.any_of(io_events::writable())) {
      e |= EPOLLOUT;
    }
    if (what.any_of(io_events::priority())) {
      e |= EPOLLPRI;
    }
    if (how == trigger::edge) {
      e |= EPOLLET;
    } else if (how == trigger::oneshot) {
      e |= EPOLLONESHOT;
    }
    return e;
  }

  [[nodiscard]] static io_events from_epoll(std::uint32_t e) noexcept {
    io_events r;
    if ((e & EPOLLIN) != 0) {
      r |= io_events::readable();
    }
    if ((e & EPOLLOUT) != 0) {
      r |= io_events::writable();
    }
    if ((e & EPOLLPRI) != 0) {
      r |= io_events::priority();
    }
    if ((e & EPOLLERR) != 0) {
      r |= io_events::error();
    }
    if ((e & EPOLLHUP) != 0) {
      r |= io_events::hangup();
    }
    return r;
  }
};

using epoll_platform = basic_epoll_platform<>;

} // namespace reloco::io

#else
#define RELOCO_IO_HAS_EPOLL 0
#endif
