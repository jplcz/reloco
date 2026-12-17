// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file poll_platform.hpp
 * @brief `reloco::io::poll_platform`: a reactor platform on POSIX `poll(2)`, for any Unix. Sources are file
 * descriptors.
 *
 * `poll` has no kernel-side registration: the watches live in a fixed table in the reactor
 * (`basic_poll_platform<Capacity>`, default `RELOCO_IO_POLL_CAPACITY`; `arm` fails with `capacity_exceeded` when
 * it is full) and every wait hands the whole table to the kernel, so a wait costs time in proportion to the
 * number of watches. Prefer `epoll_platform` or `kqueue_platform` for many descriptors.
 *
 * `poll` reports levels only: `level` and `oneshot` work, `edge` fails with `unsupported_operation`. Several
 * watches may share a descriptor: each wait hands it to the kernel once, with the union of their interests (some
 * kernels, macOS among them, report only one of several `pollfd` entries for the same descriptor).
 */

#include "../array.hpp"
#include "detail/fd_table.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_POSIX && RELOCO_HAS_INCLUDE(<poll.h>)
#define RELOCO_IO_HAS_POLL 1

#include <cerrno>
#include <cstddef>

#include <poll.h>

#ifndef RELOCO_IO_POLL_CAPACITY
/** @brief Watches a poll or select reactor holds. */
#define RELOCO_IO_POLL_CAPACITY 64
#endif

namespace reloco::io {

template <std::size_t Capacity = RELOCO_IO_POLL_CAPACITY> struct basic_poll_platform {
  using source_type = int;
  /** @brief Locks for `basic_reactor<..., multi_threaded>`. */
  using sync = posix_sync;
  /** @brief `wait` delivers readiness itself (so `cancel` lets a wait in progress finish first). */
  static constexpr bool delivers_in_wait = true;
  /** @brief The kernel lets descriptors be added and removed while another thread waits. */
  static constexpr bool concurrent_control = false;

  struct backend_type {
    posix_wakeup wakeup{};
    detail::fd_table<Capacity> table{};
    array<pollfd, Capacity + 1> fds{};       // [0] is the wakeup
    array<std::size_t, Capacity> fd_index{}; // table entry -> its fds slot; 0 when it is not polled
  };

  using watch_data = detail::fd_slot;

  static result<void> open(backend_type &b) noexcept { return b.wakeup.open(); }
  static void close(backend_type &b) noexcept { b.wakeup.close(); }
  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type fd, interest what, trigger how) noexcept {
    if (fd < 0) {
      return reloco::unexpected(error::bad_file_descriptor);
    }
    return b.table.add(w, fd, what, how); // the next wait reports a ready source
  }
  template <typename Watch> static result<void> modify(backend_type &b, Watch &w, interest what, trigger how) noexcept {
    return b.table.modify(w.platform_data(), what, how);
  }
  template <typename Watch> static void detach(backend_type &b, Watch &w) noexcept {
    b.table.remove(w.platform_data());
  }
  template <typename Watch> static void repoll(backend_type &, Watch &) noexcept {}

  static result<void> wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
    const std::size_t n = b.table.size();
    // fds and fd_index were sized for the table plus the wakeup entry; i stays below the table size and j below polled

    RELOCO_UNSAFE("@@REASON@@") { b.fds[0] = pollfd{b.wakeup.fd(), POLLIN, 0}; }

    std::size_t polled = 1;
    for (std::size_t i = 0; i < n; ++i) {
      const auto &e = b.table.entry_at(i);
      if (!e.enabled) { // a disabled oneshot waits for its rearm
        // fds and fd_index were sized for the table plus the wakeup entry; i stays below the table size and j below
        // polled

        RELOCO_UNSAFE("@@REASON@@") { b.fd_index[i] = 0; }

        continue;
      }
      std::size_t j = 1;
      // fds and fd_index were sized for the table plus the wakeup entry; i stays below the table size and j below
      // polled

      RELOCO_UNSAFE("@@REASON@@") {
        while (j < polled && b.fds[j].fd != e.fd) {
          ++j;
        }
      }

      if (j == polled) {
        // fds and fd_index were sized for the table plus the wakeup entry; i stays below the table size and j below
        // polled

        RELOCO_UNSAFE("@@REASON@@") { b.fds[j] = pollfd{e.fd, 0, 0}; }

        ++polled;
      }
      // NOLINTNEXTLINE(reloco-narrowing-flow): POLLIN, POLLOUT and POLLPRI are small flags, defined for a short.
      // fds and fd_index were sized for the table plus the wakeup entry; i stays below the table size and j below
      // polled

      RELOCO_UNSAFE("@@REASON@@") {
        b.fds[j].events = static_cast<short>(b.fds[j].events | to_poll(e.wanted));
        b.fd_index[i] = j;
      }
    }
    const int timeout = detail::posix::timeout_ms(reloco::instant::now(), deadline);
    // fds holds at least polled entries, the count poll is given

    RELOCO_UNSAFE("@@REASON@@") {
      const int rc = ::poll(b.fds.data(), static_cast<nfds_t>(polled), timeout);

      if (rc < 0) {
        if (errno == EINTR) {
          return {};
        }
        return reloco::unexpected(detail::posix::last_error());
      }
      if (rc == 0) {
        return {};
      }
      if (b.fds[0].revents != 0) {
        b.wakeup.drain();
      }
      for (std::size_t i = 0; i < n; ++i) {
        const std::size_t j = b.fd_index[i];
        if (j != 0) {
          b.table.deliver(i, io_events::filter(from_poll(b.fds[j].revents), b.table.entry_at(i).wanted));
        }
      }
      return {};
    }
  }

  static void interrupt(backend_type &b) noexcept { b.wakeup.signal(); }

private:
  [[nodiscard]] static short to_poll(interest what) noexcept {
    int e = 0;
    if (what.any_of(io_events::readable())) {
      e |= POLLIN;
    }
    if (what.any_of(io_events::writable())) {
      e |= POLLOUT;
    }
    if (what.any_of(io_events::priority())) {
      e |= POLLPRI;
    }
    // NOLINTNEXTLINE(reloco-narrowing-flow): POLLIN, POLLOUT and POLLPRI are small flags, defined for a short.
    return static_cast<short>(e);
  }

  [[nodiscard]] static io_events from_poll(short revents) noexcept {
    const int e = revents;
    io_events r;
    if ((e & POLLIN) != 0) {
      r |= io_events::readable();
    }
    if ((e & POLLOUT) != 0) {
      r |= io_events::writable();
    }
    if ((e & POLLPRI) != 0) {
      r |= io_events::priority();
    }
    if ((e & (POLLERR | POLLNVAL)) != 0) {
      r |= io_events::error();
    }
    if ((e & POLLHUP) != 0) {
      r |= io_events::hangup();
    }
    return r;
  }
};

using poll_platform = basic_poll_platform<>;

} // namespace reloco::io

#else
#define RELOCO_IO_HAS_POLL 0
#endif
