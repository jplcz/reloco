// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file error.hpp
 * @brief `reloco::error`, reloco's single error enum, and `reloco::result<T>`,
 * its matching `expected<T, error>` alias.
 *
 * Ported from `reloco_legacy/include/reloco/core.hpp`, where `error` was
 * the *only* error type in the library, used by every fallible operation.
 * reloco keeps that requirement: every fallible operation in the library --
 * `allocator_ref`, `span`/`array`/`string_view`'s `try_*` accessors, the
 * fallible-construction protocol in `concepts.hpp`/`construction_helpers.hpp`,
 * and any user-defined `try_create`/`try_allocate`/`try_construct`/
 * `try_clone`/`try_clone_at` -- returns `reloco::result<T>` (or
 * `result<void>`). No type defines its own scoped, per-feature error enum;
 * `concepts.hpp`'s detection traits only recognize a `try_*` operation that
 * itself returns `reloco::result<...>`, so this is enforced, not just a
 * convention.
 */

#include "expected.hpp"
#include "type_id.hpp"

namespace reloco {

/**
 * @brief The single error enum used by every fallible operation in reloco.
 *
 * There is deliberately only one error type in the whole library (see the
 * file-level docs above) -- every member below is generic enough to apply
 * across containers, allocators, smart pointers, and synchronization
 * primitives, rather than being scoped to one feature. See
 * `docs/reference.md`'s "`error`" section for a fuller description of each
 * member and which reloco operations return it today.
 */
enum class [[nodiscard]] error : int {
  allocation_failed = 1,  // The allocator failed to provide/grow/shrink a memory block.
  in_place_growth_failed, // `allocator_ref::expand_in_place` could not grow a block without moving it.
  unsupported_operation,  // The operation is not supported by this concrete type/backend (e.g. a
                          // `function_ref`/`function` invoked with the wrong signature, an allocator tag
                          // that doesn't implement an optional operation).
  out_of_range,           // A value fell outside the range required by the operation (e.g. a parsed
                          // number, a duration, a size argument) -- distinct from `out_of_bounds`, which
                          // is specifically about container indices/iterators.
  invalid_argument,       // An argument failed a precondition check unrelated to range/bounds (e.g. a
                          // malformed string, a null callback, mismatched key/value in `flat_set`).
  already_exists,         // Insertion failed because an equivalent key/element is already present
                          // (e.g. `flat_set::try_insert`, `flat_map::try_insert`).
  empty_pointer,          // A smart pointer (`unique_ptr`, `shared_ptr`, `value_ptr`, ...) was empty
                          // when a non-empty one was required.
  pointer_expired,        // A `weak_ptr::lock()` failed because the last owning `shared_ptr` has
                          // already released the object.
  no_owner,               // An operation requiring an owning handle was attempted on a non-owning one.
  out_of_bounds,          // A container index/iterator fell outside `[0, size())` (see `out_of_range`
                          // for non-index range checks).
  deadlock,               // A locking operation detected it would deadlock (e.g. recursive
                          // non-recursive lock acquisition) and failed instead of blocking forever.
  invalid_owner,          // An operation was attempted by a thread/handle that does not own the
                          // resource it is trying to operate on (e.g. unlocking a mutex you don't hold).
  still_locked,           // An operation requiring an unlocked resource found it still locked (e.g.
                          // destroying/reclaiming a lock that is still held).
  not_locked,             // An operation requiring a locked resource (e.g. unlocking, or asserting
                          // exclusive access) found it was not locked.
  timed_out,              // A bounded-wait operation (e.g. a timed lock acquisition) did not complete
                          // within its deadline.
  try_again,              // The operation could not complete right now for a transient reason and may
                          // succeed if retried (e.g. contended non-blocking lock acquisition).
  not_initialized,        // The object/subsystem was used before the initialization step its protocol
                          // requires (e.g. a two-phase `try_construct` shell that was never followed
                          // through, see `concepts.hpp`).
  container_empty,        // An operation requiring at least one element (`front`/`back`/`pop_back`) was
                          // called on an empty container.
  not_found,              // A lookup (`flat_set::try_find`, `flat_map::try_find`, ...) found no matching
                          // key/element.
  integer_overflow,       // An arithmetic computation (e.g. a size/capacity calculation) would overflow
                          // its integer type.
  division_by_zero,       // A division or remainder operation was attempted with a zero divisor (e.g.
                          // `checked_div`/`checked_rem`, see `int_ops.hpp`).
  capacity_exceeded,      // A fixed-capacity container (`inline_vector`, `inline_flat_set`, `inline_flat_map`,
                          // `inplace_function`, ...) has no room left for another element and, unlike a
                          // heap-backed container, cannot grow.
  invalid_state,          // The operation is not valid given the object's current state (e.g. a moved-from
                          // object, or an operation attempted in the wrong phase of a multi-step protocol).
  permission_denied,      // An OS- or allocator-level access-control check failed (e.g. `mmap` with
                          // insufficient permissions).
  interrupted,            // The underlying operation was interrupted (e.g. by a signal) and may be safely
                          // retried.
  resource_exhausted,     // A system-imposed resource limit unrelated to heap memory (e.g. a
                          // handle/descriptor count, a thread count) was reached.
  busy,                   // The resource is currently in use by someone else and the operation could not
                          // proceed non-blockingly; distinct from `still_locked`/`not_locked` (specifically
                          // about lock state) and `try_again` (any transient retryable failure).
  io_error,               // A lower-level I/O operation (e.g. one performed by an allocator backend) failed
                          // for a reason not otherwise covered by a more specific member.
  operation_canceled,     // The operation was explicitly canceled before it could complete.
  security_violation,     // A trust/security boundary check on data from another, untrusted or
                          // compromised execution context (e.g. a peer process/CPU sharing memory,
                          // as in `reloco_ipc_ring.h`/`.hpp`) failed. Unlike every other member above,
                          // this is not a transient or locally-recoverable condition: the caller must
                          // treat the shared resource as compromised and stop using it rather than retry.
  page_fault,             // Accessing memory across a trust boundary (e.g. a user-space pointer
                          // handed to a syscall handler) would require resolving a page fault --
                          // possibly blocking on demand-paging/swap-in -- and the calling context
                          // forbade that (a `_nofault` accessor, used e.g. with page faults
                          // disabled, in interrupt/atomic context, or while holding a spinlock).
                          // Distinct from `security_violation`: the address may be perfectly valid,
                          // just not resident/mapped right now.

  // --- POSIX `errno` counterparts (see `error_errno.hpp` / `error_std.hpp` for the mappings). Appended after the
  // --- generic members above so existing values keep their numbers.

  // Files and file systems.
  bad_file_descriptor,  // EBADF: a handle/descriptor is not open or not valid for this operation.
  not_a_directory,      // ENOTDIR: a path component that must be a directory is not one.
  is_a_directory,       // EISDIR: the operation is not allowed on a directory.
  name_too_long,        // ENAMETOOLONG: a file/path name exceeds the system limit.
  no_space,             // ENOSPC: the device or file system has no space left.
  file_too_large,       // EFBIG: the file would exceed the maximum file size.
  too_many_open_files,  // EMFILE: the per-process open-handle limit was reached.
  read_only_filesystem, // EROFS: a write was attempted on a read-only file system.
  directory_not_empty,  // ENOTEMPTY: the directory still has entries.
  cross_device_link,    // EXDEV: a link/rename would cross file-system boundaries.
  too_many_links,       // EMLINK: the link-count limit of a file was reached.
  symlink_loop,         // ELOOP: too many levels of symbolic links.
  text_file_busy,       // ETXTBSY: the executable/text file is being written or executed.
  invalid_seek,         // ESPIPE: seeking is not possible on this kind of handle (pipe, socket).
  not_a_tty,            // ENOTTY: a terminal/device control operation was applied to the wrong kind of handle.
  no_such_device,       // ENODEV: the device does not exist or does not support the operation.

  // Processes and inter-process communication.
  no_such_process,         // ESRCH: no process (or thread) matches the given id.
  no_child_process,        // ECHILD: there is no child process to wait for.
  argument_list_too_long,  // E2BIG: the argument/environment list exceeds the system limit.
  executable_format_error, // ENOEXEC: a file is not in a recognized executable format.
  broken_pipe,             // EPIPE: writing to a pipe/socket whose reader is gone.
  owner_dead,              // EOWNERDEAD: the previous owner of a robust lock died while holding it.
  state_not_recoverable,   // ENOTRECOVERABLE: protected state is permanently inconsistent after an owner died.
  no_lock_available,       // ENOLCK: the system has no lock records left.
  identifier_removed,      // EIDRM: the IPC identifier (queue, semaphore, segment) was removed.
  no_message,              // ENOMSG: no message of the requested type is available.

  // Networking.
  connection_refused,           // ECONNREFUSED: the peer actively refused the connection.
  connection_reset,             // ECONNRESET: the peer reset the connection.
  connection_aborted,           // ECONNABORTED: the connection was aborted locally.
  not_connected,                // ENOTCONN: the socket is not connected.
  already_connected,            // EISCONN: the socket is already connected.
  address_in_use,               // EADDRINUSE: the address is already bound.
  address_not_available,        // EADDRNOTAVAIL: the address is not available on this machine.
  host_unreachable,             // EHOSTUNREACH: no route to the host.
  network_unreachable,          // ENETUNREACH: no route to the network.
  network_down,                 // ENETDOWN: the network is down.
  operation_in_progress,        // EINPROGRESS: a non-blocking operation was started and has not completed yet.
  message_too_large,            // EMSGSIZE: the message is larger than the protocol/socket allows.
  not_a_socket,                 // ENOTSOCK: a socket operation was applied to a non-socket.
  protocol_error,               // EPROTO: a protocol violation was detected.
  protocol_not_supported,       // EPROTONOSUPPORT: the protocol is not supported.
  address_family_not_supported, // EAFNOSUPPORT: the address family is not supported.

  // Data.
  illegal_byte_sequence, // EILSEQ: an invalid or incomplete multibyte/wide character sequence.
  bad_message            // EBADMSG: a message is malformed or cannot be parsed.
};

/**
 * @brief Convenience alias for `reloco::expected<T, reloco::error>`, the
 * one error type every fallible reloco operation returns.
 */
template <typename T> using result = expected<T, error>;

/**
 * @brief The enumerator's identifier as a static string (e.g. `"out_of_range"`), for logs and diagnostics where a
 * bare number is unhelpful. Unknown values give `"unknown"`. For a human-readable sentence see
 * `error_category().message()` in `error_std.hpp`.
 */
[[nodiscard]] RELOCO_EXPORT RELOCO_API const char *RELOCO_STATIC_STR error_name(error e) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "error.ipp"
#endif

} // namespace reloco

// Registered here, alongside `error`'s own definition, matching how this
// codebase's `std::hash<reloco::X>` specializations are defined alongside
// each `X` rather than centralized in one place (see `type_id.hpp` for the
// full `RELOCO_TYPE_ID_NAME` rationale).
RELOCO_TYPE_ID_NAME(reloco::error, "reloco::error");

namespace reloco::detail {
// Macro hygiene: prevents -Wshadow warnings for nested RELOCO_TRY calls
#define RELOCO_TRY_CONCAT_INNER(a, b) a##b
#define RELOCO_TRY_CONCAT(a, b) RELOCO_TRY_CONCAT_INNER(a, b)
#define RELOCO_TRY_UNIQUE_NAME(prefix) RELOCO_TRY_CONCAT(prefix, __LINE__)

// Overload for result<T> - Extracts the value
template <typename T, typename E> [[nodiscard]] constexpr T try_unwrap(::reloco::expected<T, E> &&res) noexcept {
  return std::move(res).value(); // the value moves out, as `?` in Rust
}

// Overload for result<T &>: a statement expression yields a copy, never a reference, so the reference travels in a
// std::reference_wrapper, which converts back implicitly (`T &r = RELOCO_TRY(...)`); `auto` keeps the handle.
template <typename T, typename E>
[[nodiscard]] constexpr std::reference_wrapper<T> try_unwrap(::reloco::expected<T &, E> &&res) noexcept {
  return std::reference_wrapper<T>(res.value());
}

// Overload for result<void> - Does nothing seamlessly
template <typename E> constexpr void try_unwrap(::reloco::expected<void, E> &&) noexcept {}

} // namespace reloco::detail

/**
 * @def RELOCO_RETURN_IF_ERROR(expr)
 * @brief Evaluates an expression returning a `result<T>` or `result<void>`.
 * If it contains an error, returns early from the current function.
 * Discards the value on success.
 */
#define RELOCO_RETURN_IF_ERROR(...)                                                                                    \
  do {                                                                                                                 \
    auto &&RELOCO_TRY_UNIQUE_NAME(_reloco_res_) = (__VA_ARGS__);                                                       \
    if (!RELOCO_TRY_UNIQUE_NAME(_reloco_res_)) {                                                                       \
      return ::reloco::unexpected(std::move(RELOCO_TRY_UNIQUE_NAME(_reloco_res_).error()));                            \
    }                                                                                                                  \
  } while (0)

// ==============================================================================
// OPTION 1: The True Rust `?` Equivalent (Requires GCC/Clang extensions)
// ==============================================================================
#if defined(__GNUC__) || defined(__clang__)

/**
 * @def RELOCO_TRY(...)
 * @brief The true Rust `?` operator equivalent. Unwraps the value on success,
 * or returns the error early. Can be used directly inside expressions!
 *
 * @code
 * auto val = RELOCO_TRY(get_value());
 * do_something(RELOCO_TRY(get_value()), 42);
 * @endcode
 */
#define RELOCO_TRY(...)                                                                                                \
  __extension__({                                                                                                      \
    auto RELOCO_TRY_UNIQUE_NAME(_reloco_res_) = (__VA_ARGS__);                                                         \
    if (!RELOCO_TRY_UNIQUE_NAME(_reloco_res_)) {                                                                       \
      return ::reloco::unexpected(std::move(RELOCO_TRY_UNIQUE_NAME(_reloco_res_).error()));                            \
    }                                                                                                                  \
    ::reloco::detail::try_unwrap(std::move(RELOCO_TRY_UNIQUE_NAME(_reloco_res_)));                                     \
  })

#endif

// ==============================================================================
// OPTION 2: The ISO C++17 Approach (Google / Abseil Style)
// ==============================================================================

/**
 * @def RELOCO_ASSIGN_OR_RETURN(lhs, ...)
 * @brief Evaluates the expression, returning early on error. On success,
 * assigns the unwrapped value to `lhs`. Fully standard C++17 compliant.
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto v, get_value()); // Declares new variable
 * RELOCO_ASSIGN_OR_RETURN(existing_var, get_value()); // Assigns to existing
 * RELOCO_ASSIGN_OR_RETURN(node &n, find(id)); // Binds the reference a result<node &> holds
 * @endcode
 */
#define RELOCO_ASSIGN_OR_RETURN(lhs, ...)                                                                              \
  auto RELOCO_TRY_UNIQUE_NAME(_reloco_res_) = (__VA_ARGS__);                                                           \
  if (!RELOCO_TRY_UNIQUE_NAME(_reloco_res_)) {                                                                         \
    return ::reloco::unexpected(std::move(RELOCO_TRY_UNIQUE_NAME(_reloco_res_).error()));                              \
  }                                                                                                                    \
  lhs = ::reloco::detail::try_unwrap(std::move(RELOCO_TRY_UNIQUE_NAME(_reloco_res_)))
