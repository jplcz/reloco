// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file error.hpp
 * @brief `windows::from_code`: the `reloco::error` for an error code of Windows or Winsock. Empty elsewhere.
 */

#if defined(_WIN32) && !defined(RELOCO_KERNEL)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
// winsock2.h before windows.h, which would otherwise bring in the old winsock.h.
#include <winsock2.h>

#include <windows.h>

#include "../error.hpp"

namespace reloco::windows {

/** @brief The `reloco::error` for a `GetLastError()` or `WSAGetLastError()` code. */
[[nodiscard]] inline error from_code(DWORD code) noexcept {
  switch (code) {
  case ERROR_OPERATION_ABORTED: // also WSA_OPERATION_ABORTED
    return error::operation_canceled;
  case ERROR_INVALID_HANDLE:
    return error::bad_file_descriptor;
  case ERROR_NOT_ENOUGH_MEMORY:
  case ERROR_OUTOFMEMORY:
  case ERROR_NO_SYSTEM_RESOURCES:
  case ERROR_WORKING_SET_QUOTA:
  case WSAENOBUFS:
    return error::resource_exhausted;
  case ERROR_FILE_NOT_FOUND:
  case ERROR_PATH_NOT_FOUND:
    return error::not_found;
  case ERROR_FILE_EXISTS:
  case ERROR_ALREADY_EXISTS:
    return error::already_exists;
  case ERROR_DIRECTORY:
    return error::not_a_directory;
  case ERROR_ACCESS_DENIED:
  case WSAEACCES:
    return error::permission_denied;
  case ERROR_INVALID_PARAMETER:
  case WSAEINVAL:
    return error::invalid_argument;
  case ERROR_NOT_SUPPORTED:
  case ERROR_INVALID_FUNCTION:
  case WSAEOPNOTSUPP:
    return error::unsupported_operation;
  case ERROR_DISK_FULL:
  case ERROR_HANDLE_DISK_FULL:
    return error::no_space;
  case ERROR_BROKEN_PIPE:
  case ERROR_NO_DATA:
  case WSAESHUTDOWN:
    return error::broken_pipe;
  case ERROR_PIPE_NOT_CONNECTED:
  case WSAENOTCONN:
    return error::not_connected;
  case ERROR_SEM_TIMEOUT:
  case WSAETIMEDOUT:
    return error::timed_out;
  case ERROR_NETNAME_DELETED: // what a completion port reports for a reset connection
  case WSAECONNRESET:
  case WSAENETRESET:
    return error::connection_reset;
  case ERROR_CONNECTION_REFUSED:
  case ERROR_PORT_UNREACHABLE: // of a datagram that was sent before
  case WSAECONNREFUSED:
    return error::connection_refused;
  case ERROR_CONNECTION_ABORTED:
  case WSAECONNABORTED:
    return error::connection_aborted;
  case ERROR_NETWORK_UNREACHABLE:
  case WSAENETUNREACH:
    return error::network_unreachable;
  case ERROR_HOST_UNREACHABLE:
  case WSAEHOSTUNREACH:
    return error::host_unreachable;
  case WSAENETDOWN:
    return error::network_down;
  case WSAEISCONN:
    return error::already_connected;
  case WSAEADDRINUSE:
    return error::address_in_use;
  case WSAEADDRNOTAVAIL:
    return error::address_not_available;
  case WSAEWOULDBLOCK:
    return error::try_again;
  case WSAEMSGSIZE:
    return error::message_too_large;
  case WSAENOTSOCK:
    return error::not_a_socket;
  case WSAEMFILE:
    return error::too_many_open_files;
  case WSANOTINITIALISED:
    return error::not_initialized;
  default:
    return error::io_error;
  }
}

} // namespace reloco::windows

#endif
