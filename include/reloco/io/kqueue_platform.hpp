// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file kqueue_platform.hpp
 * @brief `reloco::io::kqueue_platform`: a reactor platform on BSD `kqueue` (FreeBSD, macOS, NetBSD, OpenBSD,
 * DragonFly). Sources are file descriptors.
 *
 * `readable` and `writable` are separate kernel filters (`EVFILT_READ`, `EVFILT_WRITE`); `priority` is
 * `EVFILT_EXCEPT` with `NOTE_OOB` where the system has it, and `unsupported_operation` elsewhere. Triggers map to
 * the kernel's own: `level` is plain, `edge` is `EV_CLEAR`, `oneshot` is `EV_DISPATCH` (re-enabled by `rearm`).
 * `EV_EOF` is reported as `hangup`, `EV_ERROR` as `error`. Wakeups use `EVFILT_USER` where the system has it, a
 * pipe otherwise.
 *
 * One watch per descriptor (a second one would replace the first's registration). Cancel a watch before
 * closing its descriptor.
 *
 * `basic_kqueue_platform<MaxEvents>` takes up to `MaxEvents` events per `kevent`; the buffer lives in the
 * reactor, not on the stack.
 */

#include "../array.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_POSIX && RELOCO_HAS_INCLUDE("sys/event.h")
#define RELOCO_IO_HAS_KQUEUE 1

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include <fcntl.h>

#include <sys/types.h>

#include <sys/event.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef RELOCO_IO_MAX_EVENTS
/** @brief Events taken per kernel wait by the epoll and kqueue platforms. */
#define RELOCO_IO_MAX_EVENTS 64
#endif

namespace reloco::io {

namespace detail::kq {

// `kevent::udata` is `void *` almost everywhere, `intptr_t` on NetBSD before 10.
RELOCO_BEGIN_UNSAFE_CODE
template <typename U> [[nodiscard]] inline U to_udata(watch_base *w) noexcept {
  if constexpr (std::is_pointer_v<U>) {
    return static_cast<U>(w);
  } else {
    return reinterpret_cast<U>(w); // NOLINT(*-reinterpret-cast)
  }
}
template <typename U> [[nodiscard]] inline watch_base *from_udata(U u) noexcept {
  if constexpr (std::is_pointer_v<U>) {
    return static_cast<watch_base *>(u);
  } else {
    return reinterpret_cast<watch_base *>(u); // NOLINT(*-reinterpret-cast)
  }
}
RELOCO_END_UNSAFE_CODE

RELOCO_BEGIN_UNSAFE_CODE
/** @brief `EV_SET`, with each value cast to its field's type (they differ: NetBSD widens filter and flags). */
[[nodiscard]] inline struct ::kevent make_event(std::uintptr_t ident, int filter, unsigned flags, unsigned fflags,
                                                watch_base *watch) noexcept {
  struct ::kevent ev{};
  // The EVFILT_*, EV_* and NOTE_* constants are defined for these fields, so each fits its own field.
  // NOLINTBEGIN(reloco-narrowing-flow)
  ev.ident = static_cast<decltype(ev.ident)>(ident);
  ev.filter = static_cast<decltype(ev.filter)>(filter);
  ev.flags = static_cast<decltype(ev.flags)>(flags);
  ev.fflags = static_cast<decltype(ev.fflags)>(fflags);
  // NOLINTEND(reloco-narrowing-flow)
  ev.udata = to_udata<decltype(ev.udata)>(watch);
  return ev;
}
RELOCO_END_UNSAFE_CODE

/** @brief A file descriptor as a kevent ident. Watches only take open descriptors, which are never negative. */
[[nodiscard]] inline std::uintptr_t fd_ident(int fd) noexcept {
  RELOCO_DEBUG_ASSERT(fd >= 0, "io: negative file descriptor");
  // NOLINTNEXTLINE(reloco-narrowing-flow): fd >= 0 (asserted above).
  return static_cast<std::uintptr_t>(fd);
}

} // namespace detail::kq

template <std::size_t MaxEvents = RELOCO_IO_MAX_EVENTS> struct basic_kqueue_platform {
  static_assert(MaxEvents > 0 && MaxEvents <= 0x7FFFFFFF, "io: MaxEvents out of range");

  using source_type = int;
  /** @brief Locks for `basic_reactor<..., multi_threaded>`. */
  using sync = posix_sync;
  /** @brief `wait` delivers readiness itself (so `cancel` lets a wait in progress finish first). */
  static constexpr bool delivers_in_wait = true;
  /** @brief The kernel lets descriptors be added and removed while another thread waits. */
  static constexpr bool concurrent_control = true;

  struct backend_type {
    int kq{-1};
#if defined(EVFILT_USER)
    std::atomic<bool> pending{false};
#else
    posix_wakeup wakeup{};
#endif
    array<struct ::kevent, MaxEvents> events{};
  };

  struct watch_data {
    int fd{-1};
    interest registered{}; // the filters currently in the kqueue
    trigger how{trigger::level};
  };

  static result<void> open(backend_type &b) noexcept {
    b.kq = ::kqueue();
    if (b.kq < 0) {
      return reloco::unexpected(detail::posix::last_error());
    }
    (void)::fcntl(b.kq, F_SETFD, FD_CLOEXEC); // kqueues are not inherited by fork, but are by exec on some BSDs
#if defined(EVFILT_USER)
    const struct ::kevent ev = detail::kq::make_event(0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, nullptr);
#else
    if (auto r = b.wakeup.open(); !r) {
      close(b);
      return r;
    }
    const struct ::kevent ev =
        detail::kq::make_event(detail::kq::fd_ident(b.wakeup.fd()), EVFILT_READ, EV_ADD, 0, nullptr);
#endif
    if (apply(b, ev) != 0) {
      const error e = detail::posix::last_error();
      close(b);
      return reloco::unexpected(e);
    }
    return {};
  }

  static void close(backend_type &b) noexcept {
#if !defined(EVFILT_USER)
    b.wakeup.close();
#endif
    if (b.kq >= 0) {
      (void)::close(b.kq);
      b.kq = -1;
    }
  }

  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type fd, interest what, trigger how) noexcept {
    if (fd < 0) {
      return reloco::unexpected(error::bad_file_descriptor);
    }
    watch_data &d = w.platform_data();
    d.fd = fd;
    d.registered = interest();
    d.how = how;
    if (auto r = update(b, w, what, how); !r) {
      remove_all(b, d);
      d.fd = -1;
      return r;
    }
    return {};
  }

  template <typename Watch> static result<void> modify(backend_type &b, Watch &w, interest what, trigger how) noexcept {
    watch_data &d = w.platform_data();
    if (how != d.how) {
      remove_all(b, d); // EV_ADD does not reliably change EV_CLEAR/EV_DISPATCH on an existing filter
      d.how = how;
    }
    return update(b, w, what, how);
  }

  template <typename Watch> static void detach(backend_type &b, Watch &w) noexcept {
    watch_data &d = w.platform_data();
    if (d.fd >= 0) {
      remove_all(b, d);
      d.fd = -1;
    }
  }

  template <typename Watch> static void repoll(backend_type &, Watch &) noexcept {}

  static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
    const optional<duration> left = detail::posix::remaining(reloco::instant::now(), deadline);
    timespec ts{};
    if (left.has_value()) {
      const std::uint64_t nanos = left->as_nanos();
      ts.tv_sec = static_cast<decltype(ts.tv_sec)>(nanos / 1'000'000'000U);
      ts.tv_nsec = static_cast<decltype(ts.tv_nsec)>(nanos % 1'000'000'000U);
    }
    RELOCO_BEGIN_UNSAFE_CODE
    const int n =
        ::kevent(b.kq, nullptr, 0, b.events.data(), static_cast<int>(MaxEvents), left.has_value() ? &ts : nullptr);
    RELOCO_END_UNSAFE_CODE
    if (n < 0) {
      if (errno == EINTR) {
        return {};
      }
      return reloco::unexpected(detail::posix::last_error());
    }
    for (std::size_t i = 0; i < static_cast<std::size_t>(n); ++i) {
      const struct ::kevent &ev = b.events[i];
      const value_ptr<watch_base> watch = detail::kq::from_udata(ev.udata);
      if (!watch) {
#if defined(EVFILT_USER)
        // EV_CLEAR consumed the trigger when kevent returned it; clear the flag after (see posix_wakeup::drain).
        (void)b.pending.exchange(false, std::memory_order_acq_rel);
#else
        b.wakeup.drain();
#endif
        continue;
      }
      watch->deliver(from_kevent(ev));
    }
    return {};
  }

  static void interrupt(backend_type &b) noexcept {
#if defined(EVFILT_USER)
    if (b.pending.exchange(true, std::memory_order_acq_rel)) {
      return;
    }
    const int saved = errno;
    (void)apply(b, detail::kq::make_event(0, EVFILT_USER, 0, NOTE_TRIGGER, nullptr));
    errno = saved;
#else
    b.wakeup.signal();
#endif
  }

private:
  static int apply(backend_type &b, const struct ::kevent &change) noexcept {
    int rc = 0;
    RELOCO_BEGIN_UNSAFE_CODE
    do {
      rc = ::kevent(b.kq, &change, 1, nullptr, 0, nullptr);
    } while (rc < 0 && errno == EINTR);
    RELOCO_END_UNSAFE_CODE
    return rc;
  }

  /** @brief One filter: add/enable it if wanted, delete it if registered and no longer wanted. */
  template <typename Watch>
  static result<void> set_filter(backend_type &b, Watch &w, int filter, unsigned fflags, io_events bit, interest what,
                                 trigger how) noexcept {
    watch_data &d = w.platform_data();
    const bool want = what.any_of(bit);
    const bool have = d.registered.any_of(bit);
    if (!want && !have) {
      return {};
    }
    unsigned flags = EV_DELETE;
    if (want) {
      flags = EV_ADD | EV_ENABLE;
      if (how == trigger::edge) {
        flags |= EV_CLEAR;
      } else if (how == trigger::oneshot) {
        flags |= EV_DISPATCH;
      }
    }
    RELOCO_BEGIN_UNSAFE_CODE
    const struct ::kevent ev =
        detail::kq::make_event(detail::kq::fd_ident(d.fd), filter, flags, fflags, static_cast<watch_base *>(&w));
    RELOCO_END_UNSAFE_CODE
    if (apply(b, ev) != 0 && (want || errno != ENOENT)) {
      return reloco::unexpected(detail::posix::last_error());
    }
    d.registered = want ? (d.registered | bit) : d.registered.without(bit);
    return {};
  }

  template <typename Watch> static result<void> update(backend_type &b, Watch &w, interest what, trigger how) noexcept {
#if !defined(EVFILT_EXCEPT) || !defined(NOTE_OOB)
    if (what.any_of(io_events::priority())) {
      return reloco::unexpected(error::unsupported_operation);
    }
#endif
    RELOCO_RETURN_IF_ERROR(set_filter(b, w, EVFILT_READ, 0, io_events::readable(), what, how));
    RELOCO_RETURN_IF_ERROR(set_filter(b, w, EVFILT_WRITE, 0, io_events::writable(), what, how));
#if defined(EVFILT_EXCEPT) && defined(NOTE_OOB)
    RELOCO_RETURN_IF_ERROR(set_filter(b, w, EVFILT_EXCEPT, NOTE_OOB, io_events::priority(), what, how));
#endif
    return {};
  }

  static void remove_all(backend_type &b, watch_data &d) noexcept {
    const auto drop = [&b, &d](int filter, io_events bit) noexcept {
      if (d.registered.any_of(bit)) {
        // EBADF/ENOENT: already gone
        (void)apply(b, detail::kq::make_event(detail::kq::fd_ident(d.fd), filter, EV_DELETE, 0, nullptr));
      }
    };
    drop(EVFILT_READ, io_events::readable());
    drop(EVFILT_WRITE, io_events::writable());
#if defined(EVFILT_EXCEPT) && defined(NOTE_OOB)
    drop(EVFILT_EXCEPT, io_events::priority());
#endif
    d.registered = interest();
  }

  [[nodiscard]] static io_events from_kevent(const struct ::kevent &ev) noexcept {
    io_events r;
    if ((ev.flags & EV_ERROR) != 0) {
      return io_events::error();
    }
    if (ev.filter == EVFILT_READ) {
      r |= io_events::readable();
    } else if (ev.filter == EVFILT_WRITE) {
      r |= io_events::writable();
    }
#if defined(EVFILT_EXCEPT) && defined(NOTE_OOB)
    else if (ev.filter == EVFILT_EXCEPT) {
      r |= io_events::priority();
    }
#endif
    if ((ev.flags & EV_EOF) != 0) {
      r |= io_events::hangup();
      if (ev.fflags != 0) {
        r |= io_events::error(); // the socket error, in fflags
      }
    }
    return r;
  }
};

using kqueue_platform = basic_kqueue_platform<>;

} // namespace reloco::io

#else
#define RELOCO_IO_HAS_KQUEUE 0
#endif
