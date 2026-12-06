// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file error_errno.hpp
 * @brief Opt-in, allocation-free `reloco::error` -> POSIX `errno` bridge.
 *
 * Kept in a separate header from `error.hpp` on purpose, matching
 * `error_std.hpp`'s precedent (see its own file docs): `error.hpp` itself
 * depends on nothing beyond `expected.hpp`, and most reloco code never
 * needs an `errno` mapping at all. Only a user who explicitly `#include`s
 * this header opts into the (single, `constexpr`, header-only) conversion
 * below.
 *
 * Unlike `error_std.hpp`, this header pulls in only `<cerrno>` -- no
 * `<system_error>`, no `<string>`, no heap allocation, and no out-of-line
 * `.ipp` body -- so it is just as usable from a `RELOCO_KERNEL`/
 * freestanding build (e.g. a FreeBSD-style kernel module translating a
 * `reloco::result<T>` failure into the `int` a syscall handler returns)
 * as from hosted userspace code that would rather not drag in
 * `<system_error>` just to get a plain `errno` value.
 *
 * `reloco::to_errno(error)` maps every `reloco::error` member onto the
 * closest matching POSIX `errno` macro (the same mapping `error_std.hpp`'s
 * `error_category_impl::default_error_condition()` uses, by way of
 * `std::errc`, for the subset of members it recognizes -- see that file's
 * docs). Every member has *some* answer here, including the ones
 * `error_std.hpp` leaves as an unmapped identity condition, because
 * `errno` (unlike `std::error_condition`) has no "no equivalent, just
 * compare by category+value" fallback to defer to; the mapping for those
 * members is necessarily an approximation, called out per-member below.
 *
 * `reloco::from_errno(int)` is the reverse, best-effort direction (an `int`
 * errno that came back from a syscall, a C driver or a C API ->
 * `reloco::error`). It is lossy by nature -- `errno` has far more members
 * than `reloco::error`, and several of ours share one errno -- so every
 * errno maps onto the closest member and anything unrecognized becomes
 * `error::io_error` ("the operation failed for a reason this library has no
 * name for"); `from_errno(to_errno(e))` is not always `e`. Both functions
 * take the *positive* errno value (what `<cerrno>` defines); a caller whose
 * convention is `-EINVAL` negates before / after the call.
 *
 * This header does not change how any reloco function reports failure --
 * every `try_*` operation still returns `reloco::result<T>` (`expected<T,
 * error>`); this is purely an opt-in convenience for code that must hand a
 * plain `int` errno value to something else (a syscall return value,
 * `strerror()`, a C API) or take one back.
 */

#include "error.hpp"

#include <cerrno>

namespace reloco {

/**
 * @brief Maps @p e onto the closest matching POSIX `errno` macro.
 *
 * `constexpr` and allocation-free: no `<system_error>`, no heap, no
 * out-of-line definition, safe to call from a `RELOCO_KERNEL`/freestanding
 * build. See the file-level docs for the rationale behind each mapping,
 * especially the members with no precise `errno` equivalent.
 */
[[nodiscard]] constexpr int to_errno(error e) noexcept {
  switch (e) {
  case error::allocation_failed:
    return ENOMEM;
  case error::in_place_growth_failed:
    // No dedicated errno for "couldn't grow without moving"; closest is
    // the same resource-exhaustion bucket as allocation_failed.
    return ENOMEM;
  case error::unsupported_operation:
    return ENOTSUP;
  case error::out_of_range:
    return ERANGE;
  case error::invalid_argument:
    return EINVAL;
  case error::already_exists:
    return EEXIST;
  case error::empty_pointer:
    // No pointer-specific errno; EINVAL matches "argument failed a
    // precondition check", which is exactly what an empty required
    // pointer is.
    return EINVAL;
  case error::pointer_expired:
    // ESTALE ("stale file handle") is POSIX's own precedent for "the
    // handle you're holding refers to something that no longer exists",
    // which is precisely a weak_ptr::lock() failure. Not every libc defines
    // it (e.g. MSVC's <cerrno> does not), so fall back to EINVAL there.
#ifdef ESTALE
    return ESTALE;
#else
    return EINVAL;
#endif
  case error::no_owner:
    return EPERM;
  case error::out_of_bounds:
    // Same bucket as out_of_range: error_std.hpp's default_error_condition
    // maps both onto std::errc::result_out_of_range too.
    return ERANGE;
  case error::deadlock:
    return EDEADLK;
  case error::invalid_owner:
    // "Attempted by a thread/handle that doesn't own the resource" is an
    // operation-not-permitted condition.
    return EPERM;
  case error::still_locked:
    return EBUSY;
  case error::not_locked:
    // No dedicated errno for "resource wasn't locked"; EINVAL matches the
    // operation being invalid given the object's current state.
    return EINVAL;
  case error::timed_out:
    return ETIMEDOUT;
  case error::try_again:
    return EAGAIN;
  case error::not_initialized:
    // No dedicated errno for "used before initialization"; EINVAL matches
    // the operation being invalid given the object's current state.
    return EINVAL;
  case error::container_empty:
    // No dedicated errno for "container has no elements"; ENOENT matches
    // "nothing there to return" more closely than any other POSIX code.
    return ENOENT;
  case error::not_found:
    return ENOENT;
  case error::integer_overflow:
    return EOVERFLOW;
  case error::division_by_zero:
    // Matches error_std.hpp's std::errc::argument_out_of_domain mapping.
    return EDOM;
  case error::capacity_exceeded:
    // Matches error_std.hpp's std::errc::no_buffer_space mapping.
    return ENOBUFS;
  case error::invalid_state:
    return EINVAL;
  case error::permission_denied:
    return EACCES;
  case error::interrupted:
    return EINTR;
  case error::resource_exhausted:
    // A system-imposed limit unrelated to heap memory (handle/thread
    // counts, ...); EAGAIN is POSIX's own precedent for hitting a
    // process/thread resource limit (e.g. pthread_create, fork).
    return EAGAIN;
  case error::busy:
    return EBUSY;
  case error::io_error:
    return EIO;
  case error::operation_canceled:
    return ECANCELED;
  case error::security_violation:
    // Same bucket as permission_denied: error_std.hpp's
    // default_error_condition maps both onto std::errc::permission_denied.
    return EACCES;
  case error::page_fault:
    return EFAULT;
  case error::bad_file_descriptor:
    return EBADF;
  case error::not_a_directory:
    return ENOTDIR;
  case error::is_a_directory:
    return EISDIR;
  case error::name_too_long:
    return ENAMETOOLONG;
  case error::no_space:
    return ENOSPC;
  case error::file_too_large:
    return EFBIG;
  case error::too_many_open_files:
    return EMFILE;
  case error::read_only_filesystem:
    return EROFS;
  case error::directory_not_empty:
    return ENOTEMPTY;
  case error::cross_device_link:
    return EXDEV;
  case error::too_many_links:
    return EMLINK;
  case error::symlink_loop:
    return ELOOP;
  case error::text_file_busy:
    return ETXTBSY;
  case error::invalid_seek:
    return ESPIPE;
  case error::not_a_tty:
    return ENOTTY;
  case error::no_such_device:
    return ENODEV;
  case error::no_such_process:
    return ESRCH;
  case error::no_child_process:
    return ECHILD;
  case error::argument_list_too_long:
    return E2BIG;
  case error::executable_format_error:
    return ENOEXEC;
  case error::broken_pipe:
    return EPIPE;
  case error::owner_dead:
    return EOWNERDEAD;
  case error::state_not_recoverable:
    return ENOTRECOVERABLE;
  case error::no_lock_available:
    return ENOLCK;
  case error::identifier_removed:
    return EIDRM;
  case error::no_message:
    return ENOMSG;
  case error::connection_refused:
    return ECONNREFUSED;
  case error::connection_reset:
    return ECONNRESET;
  case error::connection_aborted:
    return ECONNABORTED;
  case error::not_connected:
    return ENOTCONN;
  case error::already_connected:
    return EISCONN;
  case error::address_in_use:
    return EADDRINUSE;
  case error::address_not_available:
    return EADDRNOTAVAIL;
  case error::host_unreachable:
    return EHOSTUNREACH;
  case error::network_unreachable:
    return ENETUNREACH;
  case error::network_down:
    return ENETDOWN;
  case error::operation_in_progress:
    return EINPROGRESS;
  case error::message_too_large:
    return EMSGSIZE;
  case error::not_a_socket:
    return ENOTSOCK;
  case error::protocol_error:
    return EPROTO;
  case error::protocol_not_supported:
    return EPROTONOSUPPORT;
  case error::address_family_not_supported:
    return EAFNOSUPPORT;
  case error::illegal_byte_sequence:
    return EILSEQ;
  case error::bad_message:
    return EBADMSG;
  }
  return EINVAL;
}

/**
 * @brief Maps the positive errno value @p e onto the closest `reloco::error`.
 *
 * The (lossy) inverse of `to_errno`: see the file-level docs. `0` is not an
 * error and, like every errno this header does not recognize, maps to
 * `error::io_error`. Callers should test for success before calling.
 */
[[nodiscard]] constexpr error from_errno(int e) noexcept {
  // if-chain, not a switch: several errno macros share a value on some systems (EAGAIN/EWOULDBLOCK,
  // ENOTSUP/EOPNOTSUPP) and a few are missing on others, which a switch's duplicate/undefined labels cannot express.
  if (e == ENOMEM)
    return error::allocation_failed;
  if (e == ENOTSUP)
    return error::unsupported_operation;
#ifdef EOPNOTSUPP
  if (e == EOPNOTSUPP)
    return error::unsupported_operation;
#endif
#ifdef ENOSYS
  if (e == ENOSYS)
    return error::unsupported_operation;
#endif
  if (e == ERANGE)
    return error::out_of_range;
  if (e == EINVAL)
    return error::invalid_argument;
  if (e == EEXIST)
    return error::already_exists;
#ifdef ESTALE
  if (e == ESTALE)
    return error::pointer_expired;
#endif
  if (e == EPERM || e == EACCES)
    return error::permission_denied;
  if (e == EDEADLK)
    return error::deadlock;
  if (e == EBUSY)
    return error::busy;
  if (e == ETIMEDOUT)
    return error::timed_out;
  if (e == EAGAIN)
    return error::try_again;
#ifdef EWOULDBLOCK
  if (e == EWOULDBLOCK)
    return error::try_again;
#endif
  if (e == ENOENT)
    return error::not_found;
  if (e == EOVERFLOW)
    return error::integer_overflow;
  if (e == EDOM)
    return error::division_by_zero;
  if (e == ENOBUFS)
    return error::capacity_exceeded;
  if (e == EINTR)
    return error::interrupted;
  if (e == ENFILE)
    return error::resource_exhausted;
  if (e == ECANCELED)
    return error::operation_canceled;
  if (e == EFAULT)
    return error::page_fault;
  // Every remaining mapping is a unique 1:1 counterpart of a `reloco::error` member, so a data table would only
  // restate `to_errno`; the if-chain form is kept for the portability reasons given at the top of this function.
  if (e == EBADF)
    return error::bad_file_descriptor;
  if (e == ENOTDIR)
    return error::not_a_directory;
  if (e == EISDIR)
    return error::is_a_directory;
  if (e == ENAMETOOLONG)
    return error::name_too_long;
  if (e == ENOSPC)
    return error::no_space;
  if (e == EFBIG)
    return error::file_too_large;
  if (e == EMFILE)
    return error::too_many_open_files;
  if (e == EROFS)
    return error::read_only_filesystem;
  if (e == ENOTEMPTY)
    return error::directory_not_empty;
  if (e == EXDEV)
    return error::cross_device_link;
  if (e == EMLINK)
    return error::too_many_links;
  if (e == ELOOP)
    return error::symlink_loop;
  if (e == ETXTBSY)
    return error::text_file_busy;
  if (e == ESPIPE)
    return error::invalid_seek;
  if (e == ENOTTY)
    return error::not_a_tty;
  if (e == ENODEV)
    return error::no_such_device;
  if (e == ESRCH)
    return error::no_such_process;
  if (e == ECHILD)
    return error::no_child_process;
  if (e == E2BIG)
    return error::argument_list_too_long;
  if (e == ENOEXEC)
    return error::executable_format_error;
  if (e == EPIPE)
    return error::broken_pipe;
  if (e == EOWNERDEAD)
    return error::owner_dead;
  if (e == ENOTRECOVERABLE)
    return error::state_not_recoverable;
  if (e == ENOLCK)
    return error::no_lock_available;
  if (e == EIDRM)
    return error::identifier_removed;
  if (e == ENOMSG)
    return error::no_message;
  if (e == ECONNREFUSED)
    return error::connection_refused;
  if (e == ECONNRESET)
    return error::connection_reset;
  if (e == ECONNABORTED)
    return error::connection_aborted;
  if (e == ENOTCONN)
    return error::not_connected;
  if (e == EISCONN)
    return error::already_connected;
  if (e == EADDRINUSE)
    return error::address_in_use;
  if (e == EADDRNOTAVAIL)
    return error::address_not_available;
  if (e == EHOSTUNREACH)
    return error::host_unreachable;
  if (e == ENETUNREACH)
    return error::network_unreachable;
  if (e == ENETDOWN)
    return error::network_down;
  if (e == EINPROGRESS)
    return error::operation_in_progress;
  if (e == EMSGSIZE)
    return error::message_too_large;
  if (e == ENOTSOCK)
    return error::not_a_socket;
  if (e == EPROTO)
    return error::protocol_error;
  if (e == EPROTONOSUPPORT)
    return error::protocol_not_supported;
  if (e == EAFNOSUPPORT)
    return error::address_family_not_supported;
  if (e == EILSEQ)
    return error::illegal_byte_sequence;
  if (e == EBADMSG)
    return error::bad_message;
  return error::io_error;
}

} // namespace reloco
