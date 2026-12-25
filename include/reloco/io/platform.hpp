// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file platform.hpp
 * @brief `reloco::io::default_platform` and `reloco::io::reactor`: the reactor for the system being built for.
 *
 * Chosen in this order:
 * - `RELOCO_IO_PLATFORM` defined as a type name: that platform (your own, or a kernel's). Define
 *   `RELOCO_IO_PLATFORM_HEADER` as the header that declares it (`<reloco/io/manual_platform.hpp>`, a board's own) to
 *   have it included here, so the choice can be made with compile definitions alone.
 * - One of `RELOCO_IO_BACKEND_EPOLL`, `RELOCO_IO_BACKEND_KQUEUE`, `RELOCO_IO_BACKEND_POLL`,
 *   `RELOCO_IO_BACKEND_SELECT`, `RELOCO_IO_BACKEND_URING`, `RELOCO_IO_BACKEND_IOCP` defined: that one.
 * - Otherwise: `epoll` on Linux, `kqueue` on the BSDs and macOS, `poll` on other Unix systems, `iocp` on Windows.
 *
 * Kernel builds (`RELOCO_KERNEL`) have no default: name the kernel's platform with `RELOCO_IO_PLATFORM`, or use
 * `basic_reactor<your_platform>` directly. Where no platform is chosen, `RELOCO_IO_HAS_DEFAULT_PLATFORM` is 0 and
 * neither name is declared.
 */

#include "posix.hpp"
#include "reactor.hpp"

#if (defined(RELOCO_IO_BACKEND_EPOLL) + defined(RELOCO_IO_BACKEND_KQUEUE) + defined(RELOCO_IO_BACKEND_POLL) +          \
     defined(RELOCO_IO_BACKEND_SELECT) + defined(RELOCO_IO_BACKEND_URING) + defined(RELOCO_IO_BACKEND_IOCP)) > 1
#error "reloco::io: define at most one RELOCO_IO_BACKEND_* macro"
#endif

#if defined(RELOCO_IO_PLATFORM)
#if defined(RELOCO_IO_PLATFORM_HEADER)
#include RELOCO_IO_PLATFORM_HEADER
#endif
#define RELOCO_IO_HAS_DEFAULT_PLATFORM 1
#elif defined(RELOCO_IO_BACKEND_EPOLL)
#include "epoll_platform.hpp"
#if !RELOCO_IO_HAS_EPOLL
#error "reloco::io: RELOCO_IO_BACKEND_EPOLL, but this system has no epoll"
#endif
#define RELOCO_IO_PLATFORM ::reloco::io::epoll_platform
#elif defined(RELOCO_IO_BACKEND_KQUEUE)
#include "kqueue_platform.hpp"
#if !RELOCO_IO_HAS_KQUEUE
#error "reloco::io: RELOCO_IO_BACKEND_KQUEUE, but this system has no kqueue"
#endif
#define RELOCO_IO_PLATFORM ::reloco::io::kqueue_platform
#elif defined(RELOCO_IO_BACKEND_POLL)
#include "poll_platform.hpp"
#if !RELOCO_IO_HAS_POLL
#error "reloco::io: RELOCO_IO_BACKEND_POLL, but this system has no poll"
#endif
#define RELOCO_IO_PLATFORM ::reloco::io::poll_platform
#elif defined(RELOCO_IO_BACKEND_SELECT)
#include "select_platform.hpp"
#if !RELOCO_IO_HAS_SELECT
#error "reloco::io: RELOCO_IO_BACKEND_SELECT, but this system has no select"
#endif
#define RELOCO_IO_PLATFORM ::reloco::io::select_platform
#elif defined(RELOCO_IO_BACKEND_URING)
#include "uring_platform.hpp"
#if !RELOCO_IO_HAS_URING
#error "reloco::io: RELOCO_IO_BACKEND_URING, but this system's headers have no (recent enough) io_uring"
#endif
#define RELOCO_IO_PLATFORM ::reloco::io::uring_platform
#elif defined(RELOCO_IO_BACKEND_IOCP)
#include "iocp_platform.hpp"
#if !RELOCO_IO_HAS_IOCP
#error "reloco::io: RELOCO_IO_BACKEND_IOCP, but this is not Windows"
#endif
#define RELOCO_IO_PLATFORM ::reloco::io::iocp_platform
#elif RELOCO_IO_HAS_POSIX && defined(__linux__)
#include "epoll_platform.hpp"
#define RELOCO_IO_PLATFORM ::reloco::io::epoll_platform
#elif RELOCO_IO_HAS_POSIX && (defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) ||                     \
                              defined(__OpenBSD__) || defined(__DragonFly__))
#include "kqueue_platform.hpp"
#define RELOCO_IO_PLATFORM ::reloco::io::kqueue_platform
#elif RELOCO_IO_HAS_POSIX
#include "poll_platform.hpp"
#define RELOCO_IO_PLATFORM ::reloco::io::poll_platform
#elif defined(_WIN32) && !defined(RELOCO_KERNEL)
#include "iocp_platform.hpp"
#define RELOCO_IO_PLATFORM ::reloco::io::iocp_platform
#endif

#if defined(RELOCO_IO_PLATFORM)
#if !defined(RELOCO_IO_HAS_DEFAULT_PLATFORM)
#define RELOCO_IO_HAS_DEFAULT_PLATFORM 1
#endif

namespace reloco::io {

using default_platform = RELOCO_IO_PLATFORM;
/** @brief The single-threaded reactor on the default platform. */
using reactor = basic_reactor<default_platform>;

} // namespace reloco::io

#else
#define RELOCO_IO_HAS_DEFAULT_PLATFORM 0
#endif
