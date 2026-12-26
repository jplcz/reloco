// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file socket.hpp
 * @brief The sockets of the system being built for, under one name: `net::tcp_stream`, `tcp_listener`,
 * `tcp_connection`, `udp_socket` and `resolve` are those of `posix/socket.hpp` or `windows/socket.hpp`.
 *
 * `RELOCO_HAS_SOCKETS` says whether there are any; without them only the addresses are declared.
 */

#include "../posix/socket.hpp"
#include "../windows/socket.hpp"
#include "address.hpp"

#if RELOCO_HAS_POSIX_OS
#define RELOCO_HAS_SOCKETS 1
namespace reloco::net {
using reloco::posix::resolve;
using reloco::posix::tcp_connection;
using reloco::posix::tcp_listener;
using reloco::posix::tcp_stream;
using reloco::posix::udp_socket;
} // namespace reloco::net
#elif RELOCO_HAS_WINSOCK
#define RELOCO_HAS_SOCKETS 1
namespace reloco::net {
using reloco::windows::resolve;
using reloco::windows::tcp_connection;
using reloco::windows::tcp_listener;
using reloco::windows::tcp_stream;
using reloco::windows::udp_socket;
} // namespace reloco::net
#else
#define RELOCO_HAS_SOCKETS 0
#endif
