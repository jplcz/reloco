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
 * One watch per descriptor (epoll refuses a second registration with `already_exists`; watch for
 * `readable | writable` in one watch instead). Cancel a watch before closing its descriptor: epoll tracks the
 * open file, not the number, so a descriptor closed while a `dup` of it stays open keeps reporting.
 *
 * `basic_epoll_platform<MaxEvents>` takes up to `MaxEvents` events per `epoll_wait`; the buffer lives in the
 * reactor, not on the stack.
 */

#include "../array.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_POSIX && defined(__linux__) && RELOCO_HAS_INCLUDE("sys/epoll.h")
#define RELOCO_IO_HAS_EPOLL 1

#include <cerrno>
#include <cstddef>
#include <cstdint>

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
    posix_wakeup wakeup{};
    array<epoll_event, MaxEvents> events{};
  };

  struct watch_data {
    int fd{-1};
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
    epoll_event ev{};
    ev.events = EPOLLIN;
    RELOCO_UNSAFE("ev is a local epoll_event; data.ptr is the member wait() reads back, null marking the wakeup") {
      ev.data.ptr = nullptr;
    } // the wakeup
    RELOCO_UNSAFE("ev is a live local the call reads, and epoll_fd and the wakeup descriptor belong to this backend") {
      if (::epoll_ctl(b.epoll_fd, EPOLL_CTL_ADD, b.wakeup.fd(), &ev) != 0) {
        const error e = detail::posix::last_error();
        close(b);
        return reloco::unexpected(e);
      }
    }
    return {};
  }

  static void close(backend_type &b) noexcept {
    b.wakeup.close();
    if (b.epoll_fd >= 0) {
      (void)::close(b.epoll_fd);
      b.epoll_fd = -1;
    }
  }

  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type fd, interest what, trigger how) noexcept {
    if (fd < 0) {
      return reloco::unexpected(error::bad_file_descriptor);
    }
    w.platform_data().fd = fd;
    return control(b, EPOLL_CTL_ADD, w, what, how);
  }

  template <typename Watch> static result<void> modify(backend_type &b, Watch &w, interest what, trigger how) noexcept {
    return control(b, EPOLL_CTL_MOD, w, what, how);
  }

  template <typename Watch> static void detach(backend_type &b, Watch &w) noexcept {
    watch_data &d = w.platform_data();
    if (d.fd >= 0) {
      epoll_event ev{}; // Linux before 2.6.9 wants a non-null event even for DEL
      RELOCO_UNSAFE("ev is a live local the call reads (Linux before 2.6.9 needs it even for DEL)") {
        (void)::epoll_ctl(b.epoll_fd, EPOLL_CTL_DEL, d.fd, &ev);
      } // EBADF/ENOENT: already gone
      d.fd = -1;
    }
  }

  template <typename Watch> static void repoll(backend_type &, Watch &) noexcept {}

  static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
    const int timeout = detail::posix::timeout_ms(reloco::instant::now(), deadline);
    // events has MaxEvents entries, the count epoll_wait is given; each event carries the watch pointer modify stored,
    // alive while it is registered

    RELOCO_UNSAFE("events holds MaxEvents slots, and epoll_wait writes at most that many") {
      const int n = ::epoll_wait(b.epoll_fd, b.events.data(), static_cast<int>(MaxEvents), timeout);

      if (n < 0) {
        if (errno == EINTR) {
          return {}; // a signal: the reactor looks again
        }
        return reloco::unexpected(detail::posix::last_error());
      }
      for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
        const epoll_event &ev = b.events[i];
        // ev.data.ptr is null or the watch_base modify stored; a watch stays registered until it is removed

        auto *watch = static_cast<watch_base *>(ev.data.ptr);

        if (watch == nullptr) {
          b.wakeup.drain();
        } else {
          watch->deliver(from_epoll(ev.events));
        }
      }
      return {};
    }
  }

  static void interrupt(backend_type &b) noexcept { b.wakeup.signal(); }

private:
  template <typename Watch>
  static result<void> control(backend_type &b, int op, Watch &w, interest what, trigger how) noexcept {
    epoll_event ev{};
    ev.events = to_epoll(what, how);
    // the pointer is only handed back to wait() while w stays registered

    RELOCO_UNSAFE("the watch is registered while this pointer is in the kernel: detach deletes it before the watch "
                  "goes away, so wait() only hands back live watches") {
      ev.data.ptr = static_cast<watch_base *>(std::addressof(w));
    }

    RELOCO_UNSAFE("ev is a live local the call reads, and epoll_fd belongs to this backend") {
      if (::epoll_ctl(b.epoll_fd, op, w.platform_data().fd, &ev) != 0) {
        const error e = detail::posix::last_error();
        if (op == EPOLL_CTL_ADD) {
          w.platform_data().fd = -1;
        }
        return reloco::unexpected(e);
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
