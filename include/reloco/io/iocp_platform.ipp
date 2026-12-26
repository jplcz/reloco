// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "iocp_platform.hpp"

#include <mswsock.h>

namespace reloco::io {

// ---- windows_sync ----

RELOCO_API void windows_sync::mutex::lock() noexcept {
  RELOCO_UNSAFE("m_ is this object's own lock, which never moves") { ::AcquireSRWLockExclusive(&m_); }
}
RELOCO_API void windows_sync::mutex::unlock() noexcept {
  RELOCO_UNSAFE("m_ is this object's own lock, held by this thread (the function's contract)") {
    ::ReleaseSRWLockExclusive(&m_);
  }
}
RELOCO_API void windows_sync::condition::wait(mutex &m, const optional<reloco::instant> &deadline) noexcept {
  RELOCO_UNSAFE("c_ is this object's own condition; the reactor waits only while it holds m") {
    (void)::SleepConditionVariableSRW(&c_, &m.m_, detail::windows::timeout_ms(reloco::instant::now(), deadline), 0);
  }
}
RELOCO_API void windows_sync::condition::notify_one() noexcept {
  RELOCO_UNSAFE("c_ is this object's own condition") { ::WakeConditionVariable(&c_); }
}
RELOCO_API void windows_sync::condition::notify_all() noexcept {
  RELOCO_UNSAFE("c_ is this object's own condition") { ::WakeAllConditionVariable(&c_); }
}

namespace detail::windows {

RELOCO_API error from_code(DWORD code) noexcept {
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
    return error::connection_reset;
  case ERROR_CONNECTION_REFUSED:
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

RELOCO_API DWORD timeout_ms(reloco::instant now, const optional<reloco::instant> &deadline) noexcept {
  if (!deadline.has_value()) {
    return INFINITE;
  }
  if (!(now < *deadline)) {
    return 0;
  }
  const std::uint64_t nanos = (*deadline - now).as_nanos();
  const std::uint64_t ms = nanos / 1'000'000U + (nanos % 1'000'000U != 0 ? 1U : 0U);
  return ms >= INFINITE ? INFINITE - 1U : static_cast<DWORD>(ms); // early is fine: the caller looks again
}

} // namespace detail::windows

// ---- iocp_request ----

RELOCO_API iocp_request::iocp_request(iocp_request &&other) noexcept
    : handle_(other.handle_), data_(other.data_), offset_(other.offset_),
      accepted_(std::exchange(other.accepted_, INVALID_SOCKET)), outcome_(other.outcome_), length_(other.length_),
      flags_(other.flags_), op_(other.op_), stage_(other.stage_) {
  RELOCO_ASSERT(stage_ != stage::started, "io: iocp_request moved while Windows uses it");
  RELOCO_UNSAFE("both arrays have the same size") {
    std::memcpy(addresses_.data(), other.addresses_.data(), sizeof(addresses_)); // connect's destination
  }
  other.stage_ = stage::taken;
}

RELOCO_API iocp_request::~iocp_request() {
  RELOCO_ASSERT(stage_ != stage::started, "io: iocp_request destroyed while Windows uses it");
  if (accepted_ != INVALID_SOCKET) {
    (void)::closesocket(accepted_); // a connection nobody took
  }
}

RELOCO_API result<std::size_t> iocp_request::take_outcome() noexcept {
  if (stage_ != stage::finished) {
    return reloco::unexpected(error::invalid_state);
  }
  stage_ = stage::taken;
  accepted_ = INVALID_SOCKET; // in outcome_, and the caller's now
  return outcome_;
}

RELOCO_API void iocp_request::finish(DWORD code, DWORD bytes) noexcept {
  stage_ = stage::finished;
  if (code == 0) {
    outcome_ = op_ == op::accept ? static_cast<std::size_t>(accepted_) : static_cast<std::size_t>(bytes);
    return;
  }
  if (accepted_ != INVALID_SOCKET) {
    (void)::closesocket(accepted_);
    accepted_ = INVALID_SOCKET;
  }
  if (op_ == op::read && (code == ERROR_HANDLE_EOF || code == ERROR_BROKEN_PIPE)) {
    outcome_ = std::size_t{0}; // the end, as read() says it elsewhere
    return;
  }
  if (op_ == op::watch && code == ERROR_NOTIFY_ENUM_DIR) {
    outcome_ = std::size_t{0}; // more changes than fit
    return;
  }
  outcome_ = reloco::unexpected(detail::windows::from_code(code));
}

RELOCO_API void iocp_request::complete() noexcept {
  DWORD bytes = 0;
  DWORD code = 0;
  RELOCO_UNSAFE("block_ is the OVERLAPPED this request was started with, and its completion has been collected, so the "
                "calls only read it; the option values are live locals of the sizes given") {
    if (on_socket()) {
      DWORD flags = 0;
      if (::WSAGetOverlappedResult(socket(), &block_.overlapped, &bytes, FALSE, &flags) == FALSE) {
        code = static_cast<DWORD>(::WSAGetLastError());
      }
    } else if (::GetOverlappedResult(handle_, &block_.overlapped, &bytes, FALSE) == FALSE) {
      code = ::GetLastError();
    }
    // Without these the new connection has no addresses and cannot be shut down.
    if (code == 0 && op_ == op::accept) {
      const SOCKET listener = socket();
      if (::setsockopt(accepted_, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, reinterpret_cast<const char *>(&listener),
                       sizeof(listener)) != 0) {
        code = static_cast<DWORD>(::WSAGetLastError());
      }
    } else if (code == 0 && op_ == op::connect) {
      if (::setsockopt(socket(), SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0) != 0) {
        code = static_cast<DWORD>(::WSAGetLastError());
      }
    }
  }
  finish(code, bytes);
}

RELOCO_API DWORD iocp_request::begin() noexcept {
  RELOCO_UNSAFE("Offset and OffsetHigh are the union members file requests read; the others ignore them") {
    block_.overlapped.Offset = static_cast<DWORD>(offset_ & 0xFFFFFFFFU);
    block_.overlapped.OffsetHigh = static_cast<DWORD>(offset_ >> 32U);
  }
  stage_ = stage::started;
  RELOCO_UNSAFE("the buffer is borrowed by this request, and both stay in place until Windows reports the end: the "
                "platform waits for that before the watch lets go of the request") {
    DWORD flags = flags_;
    WSABUF buf{};
    buf.len = length_;
    buf.buf = reinterpret_cast<char *>(data_);
    switch (op_) {
    case op::read:
      return ::ReadFile(handle_, data_, length_, nullptr, &block_.overlapped) != FALSE ? 0 : ::GetLastError();
    case op::write:
      return ::WriteFile(handle_, data_, length_, nullptr, &block_.overlapped) != FALSE ? 0 : ::GetLastError();
    case op::recv:
      return ::WSARecv(socket(), &buf, 1, nullptr, &flags, &block_.overlapped, nullptr) == 0
                 ? 0
                 : static_cast<DWORD>(::WSAGetLastError());
    case op::send:
      return ::WSASend(socket(), &buf, 1, nullptr, flags, &block_.overlapped, nullptr) == 0
                 ? 0
                 : static_cast<DWORD>(::WSAGetLastError());
    case op::accept:
      return begin_accept();
    case op::connect:
      return begin_connect();
    case op::watch:
      return ::ReadDirectoryChangesW(handle_, data_, length_, FALSE, flags, nullptr, &block_.overlapped, nullptr) !=
                     FALSE
                 ? 0
                 : ::GetLastError();
    }
  }
  return ERROR_INVALID_FUNCTION;
}

namespace detail::windows {
/** @brief A Winsock extension function, looked up on the socket so that mswsock need not be linked. */
template <typename Fn> [[nodiscard]] Fn extension(SOCKET s, GUID id) noexcept {
  Fn fn = nullptr;
  DWORD bytes = 0;
  RELOCO_UNSAFE("the call reads id and writes the function's address into fn, both live locals of the sizes given") {
    if (::WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id), &fn, sizeof(fn), &bytes, nullptr, nullptr) !=
        0) {
      return nullptr;
    }
  }
  return fn;
}
} // namespace detail::windows

RELOCO_API DWORD iocp_request::begin_accept() noexcept {
  const auto accept_ex = detail::windows::extension<LPFN_ACCEPTEX>(socket(), WSAID_ACCEPTEX);
  if (accept_ex == nullptr) {
    return static_cast<DWORD>(::WSAGetLastError());
  }
  RELOCO_UNSAFE("info is a live local of the size given; addresses_ has the room AcceptEx is told it has, and stays in "
                "place until Windows reports the end") {
    WSAPROTOCOL_INFOW info{};
    int size = sizeof(info);
    if (::getsockopt(socket(), SOL_SOCKET, SO_PROTOCOL_INFOW, reinterpret_cast<char *>(&info), &size) != 0) {
      return static_cast<DWORD>(::WSAGetLastError());
    }
    if (info.iAddressFamily != AF_INET && info.iAddressFamily != AF_INET6) {
      return ERROR_NOT_SUPPORTED;
    }
    accepted_ = ::WSASocketW(info.iAddressFamily, info.iSocketType, info.iProtocol, nullptr, 0, WSA_FLAG_OVERLAPPED);
    if (accepted_ == INVALID_SOCKET) {
      return static_cast<DWORD>(::WSAGetLastError());
    }
    (void)::SetHandleInformation(to_handle(accepted_), HANDLE_FLAG_INHERIT, 0);
    DWORD bytes = 0;
    return accept_ex(socket(), accepted_, addresses_.data(), 0, static_cast<DWORD>(address_room),
                     static_cast<DWORD>(address_room), &bytes, &block_.overlapped) != FALSE
               ? 0
               : static_cast<DWORD>(::WSAGetLastError());
  }
}

RELOCO_API DWORD iocp_request::begin_connect() noexcept {
  const auto connect_ex = detail::windows::extension<LPFN_CONNECTEX>(socket(), WSAID_CONNECTEX);
  if (connect_ex == nullptr) {
    return static_cast<DWORD>(::WSAGetLastError());
  }
  RELOCO_UNSAFE("addresses_ holds the length_ bytes of the address connect() copied, which starts with its family; any "
                "is a live local at least as long") {
    const auto *to = reinterpret_cast<const sockaddr *>(addresses_.data());
    sockaddr_in6 any{}; // all zero: any address, any port
    any.sin6_family = static_cast<decltype(any.sin6_family)>(to->sa_family);
    if (::bind(socket(), reinterpret_cast<const sockaddr *>(&any), static_cast<int>(length_)) != 0 &&
        ::WSAGetLastError() != WSAEINVAL) { // bound already
      return static_cast<DWORD>(::WSAGetLastError());
    }
    return connect_ex(socket(), to, static_cast<int>(length_), nullptr, 0, nullptr, &block_.overlapped) != FALSE
               ? 0
               : static_cast<DWORD>(::WSAGetLastError());
  }
}

// ---- iocp_platform ----

RELOCO_API result<void> iocp_platform::open(backend_type &b) noexcept {
  RELOCO_UNSAFE("makes a new port, tied to no handle; close() closes it") {
    b.port = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
  }
  if (b.port == nullptr) {
    return reloco::unexpected(detail::windows::from_code(::GetLastError()));
  }
  b.wake_pending.store(false, std::memory_order_relaxed);
  b.woken = false;
  return {};
}

RELOCO_API void iocp_platform::close(backend_type &b) noexcept {
  if (b.port != nullptr) {
    RELOCO_UNSAFE("port is the one open() made, closed once here") {
      (void)::CloseHandle(b.port);
      b.port = nullptr;
    }
  }
}

RELOCO_API void iocp_platform::interrupt(backend_type &b) noexcept {
  if (b.wake_pending.exchange(true, std::memory_order_acq_rel)) {
    return; // one is in the port already
  }
  RELOCO_UNSAFE("a packet without an OVERLAPPED: collect() takes it for a wakeup") {
    if (::PostQueuedCompletionStatus(b.port, 0, 0, nullptr) == FALSE) {
      b.wake_pending.store(false, std::memory_order_release); // out of memory: the next interrupt tries again
    }
  }
}

RELOCO_API result<void> iocp_platform::start(backend_type &b, watch_data &d) noexcept {
  iocp_request &q = *d.request;
  if (q.stage_ != iocp_request::stage::fresh) {
    return reloco::unexpected(error::invalid_state); // used before
  }
  RELOCO_UNSAFE("the key only identifies this backend; a completion leads back to d through the block, and d outlives "
                "it: withdraw() waits for it before the watch goes away") {
    if (::CreateIoCompletionPort(q.handle_, b.port, reinterpret_cast<ULONG_PTR>(&b), 0) == nullptr) {
      // ERROR_INVALID_PARAMETER: tied to a port by an earlier request. collect() checks that it was this one.
      if (const DWORD code = ::GetLastError(); code != ERROR_INVALID_PARAMETER) {
        return reloco::unexpected(detail::windows::from_code(code));
      }
    }
    q.block_.watch = std::addressof(d);
    d.backend = reinterpret_cast<std::uintptr_t>(&b);
    d.in_kernel = true;
    const DWORD code = q.begin();
    if (code != 0 && code != ERROR_IO_PENDING) { // also WSA_IO_PENDING
      d.in_kernel = false;
      q.finish(code, 0); // no completion comes: report it as one
      d.owner->notify(io_events::readable());
    }
  }
  return {};
}

RELOCO_API void iocp_platform::withdraw(backend_type &b, watch_data &d) noexcept {
  if (!d.in_kernel) {
    return;
  }
  d.cancelling = true;
  RELOCO_UNSAFE("in_kernel says Windows holds the request's block, which stays in place until it is collected below") {
    (void)::CancelIoEx(d.request->handle_, &d.request->block_.overlapped); // fails if it has finished: collected below
  }
  while (d.in_kernel) {
    auto r = collect(b, INFINITE, false);
    RELOCO_ASSERT(r.has_value(), "io: the completion port failed while Windows holds an operation's memory");
  }
  d.cancelling = false;
}

RELOCO_API result<void> iocp_platform::wait(backend_type &b, const optional<reloco::instant> &deadline) noexcept {
  const bool woken = std::exchange(b.woken, false);
  return collect(b, woken ? 0 : detail::windows::timeout_ms(reloco::instant::now(), deadline), true);
}

RELOCO_API result<void> iocp_platform::collect(backend_type &b, DWORD ms, bool in_wait) noexcept {
  ULONG count = 0;
  RELOCO_UNSAFE(
      "entries has room for the number of entries given; an entry with an OVERLAPPED is the block of a request "
      "started by start(), whose watch is alive while in_kernel is set") {
    if (::GetQueuedCompletionStatusEx(b.port, b.entries.data(), RELOCO_IO_IOCP_ENTRIES, &count, ms, FALSE) == FALSE) {
      const DWORD code = ::GetLastError();
      if (code == WAIT_TIMEOUT) {
        return {};
      }
      return reloco::unexpected(detail::windows::from_code(code));
    }
    for (ULONG i = 0; i < count; ++i) {
      const OVERLAPPED_ENTRY &e = b.entries[i];
      if (e.lpOverlapped == nullptr) {
        // Cleared before the caller looks for work: what an earlier interrupt announced is visible to it, and a later
        // one posts again.
        (void)b.wake_pending.exchange(false, std::memory_order_acq_rel);
        b.woken = b.woken || !in_wait;
        continue;
      }
      detail::iocp_watch_data &d = *reinterpret_cast<detail::iocp_block *>(e.lpOverlapped)->watch;
      // The key is the reactor the handle was tied to first.
      RELOCO_ASSERT(e.lpCompletionKey == reinterpret_cast<ULONG_PTR>(&b) &&
                        d.backend == reinterpret_cast<std::uintptr_t>(&b),
                    "io: a handle was used with two reactors");
      d.request->complete();
      d.in_kernel = false;
      if (d.cancelling) {
        continue;
      }
      const value_ptr<const watch_base> owner = d.owner;
      if (in_wait) { // nothing of d is touched after its watch is told
        owner->deliver(io_events::readable());
      } else {
        owner->notify(io_events::readable());
      }
    }
  }
  return {};
}

} // namespace reloco::io
