// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file select_platform.hpp
 * @brief `reloco::io::select_platform`: a reactor platform on `select(2)`, the lowest common denominator. Sources
 * are file descriptors below `FD_SETSIZE`; `arm` refuses others with `invalid_argument`.
 *
 * Like `poll_platform`: a fixed watch table in the reactor (`basic_select_platform<Capacity>`), levels only
 * (`edge` fails with `unsupported_operation`), several watches per descriptor allowed. `select` cannot tell
 * errors and hangups apart from readiness: they show up as `readable` or `writable`, and the read or write
 * reports them. `priority` maps to the exception set.
 */

#include "detail/fd_table.hpp"
#include "posix.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_POSIX && RELOCO_HAS_INCLUDE("sys/select.h")
#define RELOCO_IO_HAS_SELECT 1

#include <cerrno>
#include <cstddef>

#include <sys/select.h>
#include <sys/time.h>

#ifndef RELOCO_IO_POLL_CAPACITY
/** @brief Watches a poll or select reactor holds. */
#define RELOCO_IO_POLL_CAPACITY 64
#endif

namespace reloco::io {

template <std::size_t Capacity = RELOCO_IO_POLL_CAPACITY> struct basic_select_platform {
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
    fd_set read_set{};
    fd_set write_set{};
    fd_set except_set{};
  };

  using watch_data = detail::fd_slot;

  static result<void> open(backend_type &b) noexcept {
    RELOCO_RETURN_IF_ERROR(b.wakeup.open());
    if (b.wakeup.fd() >= FD_SETSIZE) {
      b.wakeup.close();
      return reloco::unexpected(error::too_many_open_files);
    }
    return {};
  }
  static void close(backend_type &b) noexcept { b.wakeup.close(); }
  static reloco::instant now(backend_type &) noexcept { return reloco::instant::now(); }

  template <typename Watch>
  static result<void> attach(backend_type &b, Watch &w, source_type fd, interest what, trigger how) noexcept {
    if (fd < 0) {
      return reloco::unexpected(error::bad_file_descriptor);
    }
    if (fd >= FD_SETSIZE) {
      return reloco::unexpected(error::invalid_argument);
    }
    return b.table.add(w, fd, what, how);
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
    int max_fd = b.wakeup.fd();
    // the FD_* macros index into the sets

    RELOCO_UNSAFE("the set is a member of this backend, and FD_ZERO clears exactly its storage") {
      FD_ZERO(&b.read_set);
    }
    RELOCO_UNSAFE("the set is a member of this backend, and FD_ZERO clears exactly its storage") {
      FD_ZERO(&b.write_set);
    }
    RELOCO_UNSAFE("the set is a member of this backend, and FD_ZERO clears exactly its storage") {
      FD_ZERO(&b.except_set);
    }
    RELOCO_UNSAFE(
        "open refused a wakeup descriptor at or above FD_SETSIZE (checked there), so FD_SET indexes inside the set") {
      FD_SET(b.wakeup.fd(), &b.read_set);
    }
    for (std::size_t i = 0; i < n; ++i) {
      const auto &e = b.table.entry_at(i);
      if (!e.enabled) {
        continue;
      }
      if (e.wanted.any_of(io_events::readable())) {
        RELOCO_UNSAFE("arm refused descriptors at or above FD_SETSIZE (checked when registered), so FD_SET indexes "
                      "inside the set") {
          FD_SET(e.fd, &b.read_set);
        }
      }
      if (e.wanted.any_of(io_events::writable())) {
        RELOCO_UNSAFE("arm refused descriptors at or above FD_SETSIZE (checked when registered), so FD_SET indexes "
                      "inside the set") {
          FD_SET(e.fd, &b.write_set);
        }
      }
      if (e.wanted.any_of(io_events::priority())) {
        RELOCO_UNSAFE("arm refused descriptors at or above FD_SETSIZE (checked when registered), so FD_SET indexes "
                      "inside the set") {
          FD_SET(e.fd, &b.except_set);
        }
      }
      max_fd = e.fd > max_fd ? e.fd : max_fd;
    }

    timeval tv{};
    const optional<duration> left = detail::posix::remaining(reloco::instant::now(), deadline);
    if (left.has_value()) {
      // Round up to whole microseconds: a wait must not end before its deadline.
      const std::uint64_t micros = (left->as_nanos() + 999U) / 1000U;
      tv.tv_sec = static_cast<decltype(tv.tv_sec)>(micros / 1'000'000U);
      tv.tv_usec = static_cast<decltype(tv.tv_usec)>(micros % 1'000'000U);
    }
    // the fd sets hold only descriptors below FD_SETSIZE, and max_fd is the largest of them

    RELOCO_UNSAFE("the sets and tv are this call's live objects, holding only descriptors below FD_SETSIZE, and max_fd "
                  "is the largest of them") {
      const int rc = ::select(max_fd + 1, &b.read_set, &b.write_set, &b.except_set, left.has_value() ? &tv : nullptr);

      if (rc < 0) {
        if (errno == EINTR) {
          return {};
        }
        return reloco::unexpected(detail::posix::last_error());
      }
      if (rc == 0) {
        return {};
      }

      if (FD_ISSET(b.wakeup.fd(), &b.read_set)) {
        b.wakeup.drain();
      }
      for (std::size_t i = 0; i < n; ++i) {
        const auto &e = b.table.entry_at(i);
        if (!e.enabled) {
          continue;
        }
        io_events r;
        if (FD_ISSET(e.fd, &b.read_set) && e.wanted.any_of(io_events::readable())) {
          r |= io_events::readable();
        }
        if (FD_ISSET(e.fd, &b.write_set) && e.wanted.any_of(io_events::writable())) {
          r |= io_events::writable();
        }
        if (FD_ISSET(e.fd, &b.except_set) && e.wanted.any_of(io_events::priority())) {
          r |= io_events::priority();
        }
        b.table.deliver(i, r);
      }

      return {};
    }
  }

  static void interrupt(backend_type &b) noexcept { b.wakeup.signal(); }
};

using select_platform = basic_select_platform<>;

} // namespace reloco::io

#else
#define RELOCO_IO_HAS_SELECT 0
#endif
