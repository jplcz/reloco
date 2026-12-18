// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// std-interop-file: out-of-line bodies for error_std.hpp's opt-in
// <system_error>/std::string bridge; never pulled in otherwise.
/** @file error_std.ipp @brief Out-of-line bodies for detail::error_category_impl
 * and the reloco::error_category()/make_error_code()/make_error_condition()
 * free functions (see error_std.hpp). Included from error_std.hpp itself,
 * guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS (see reloco/detail/compat.hpp).
 * Never included directly.
 *
 * Deliberately never pulled in by reloco_compile.hpp's default umbrella:
 * error_std.hpp itself is an opt-in bridge to <system_error>, and
 * error_category_impl::message() below allocates a std::string per call --
 * exactly the kind of std-allocating operation reloco's own core stays free
 * of. A RELOCO_SHARED_BUILD translation unit that wants this migrated too
 * must #include <reloco/error_std.hpp> itself, alongside reloco_compile.hpp
 * (see docs/shared-library.md).
 */

namespace detail {

RELOCO_API std::string error_category_impl::message(int ev) const noexcept {
  switch (static_cast<error>(ev)) {
  case error::allocation_failed:
    return "the allocator failed to provide/grow/shrink a memory block";
  case error::in_place_growth_failed:
    return "expand_in_place could not grow a block without moving it";
  case error::unsupported_operation:
    return "the operation is not supported by this concrete type/backend";
  case error::out_of_range:
    return "a value fell outside the range required by the operation";
  case error::invalid_argument:
    return "an argument failed a precondition check";
  case error::already_exists:
    return "an equivalent key/element is already present";
  case error::empty_pointer:
    return "a smart pointer was empty when a non-empty one was required";
  case error::pointer_expired:
    return "the last owning shared_ptr has already released the object";
  case error::no_owner:
    return "an operation requiring an owning handle was attempted on a non-owning one";
  case error::out_of_bounds:
    return "a container index/iterator fell outside its valid range";
  case error::deadlock:
    return "a locking operation detected it would deadlock";
  case error::invalid_owner:
    return "the caller does not own the resource it is trying to operate on";
  case error::still_locked:
    return "an operation requiring an unlocked resource found it still locked";
  case error::not_locked:
    return "an operation requiring a locked resource found it was not locked";
  case error::timed_out:
    return "a bounded-wait operation did not complete within its deadline";
  case error::try_again:
    return "the operation could not complete right now but may succeed if retried";
  case error::not_initialized:
    return "the object/subsystem was used before its required initialization step";
  case error::container_empty:
    return "an operation requiring at least one element was called on an empty container";
  case error::not_found:
    return "a lookup found no matching key/element";
  case error::integer_overflow:
    return "an arithmetic computation would overflow its integer type";
  case error::division_by_zero:
    return "a division or remainder operation was attempted with a zero divisor";
  case error::capacity_exceeded:
    return "a fixed-capacity container has no room left for another element";
  case error::invalid_state:
    return "the operation is not valid given the object's current state";
  case error::permission_denied:
    return "an OS- or allocator-level access-control check failed";
  case error::interrupted:
    return "the underlying operation was interrupted and may be safely retried";
  case error::resource_exhausted:
    return "a system-imposed resource limit unrelated to heap memory was reached";
  case error::busy:
    return "the resource is currently in use by someone else";
  case error::io_error:
    return "a lower-level I/O operation failed";
  case error::operation_canceled:
    return "the operation was explicitly canceled before it could complete";
  case error::security_violation:
    return "a trust/security boundary check on untrusted data failed";
  case error::page_fault:
    return "the access would require resolving a page fault, which the caller forbade";
  case error::bad_file_descriptor:
    return "the file descriptor or handle is not valid for this operation";
  case error::not_a_directory:
    return "a path component that must be a directory is not one";
  case error::is_a_directory:
    return "the operation is not allowed on a directory";
  case error::name_too_long:
    return "a file or path name exceeds the length limit";
  case error::no_space:
    return "the device has no space left";
  case error::file_too_large:
    return "the file would exceed the maximum allowed size";
  case error::too_many_open_files:
    return "the process has too many open files";
  case error::read_only_filesystem:
    return "the file system is read-only";
  case error::directory_not_empty:
    return "the directory is not empty";
  case error::cross_device_link:
    return "the link would cross file system boundaries";
  case error::too_many_links:
    return "the file has too many links";
  case error::symlink_loop:
    return "too many levels of symbolic links were encountered";
  case error::text_file_busy:
    return "the executable file is being written or executed";
  case error::invalid_seek:
    return "seeking is not valid on this object";
  case error::not_a_tty:
    return "the object is not a terminal or does not support this control operation";
  case error::no_such_device:
    return "no such device exists";
  case error::no_such_process:
    return "no such process exists";
  case error::no_child_process:
    return "there is no child process to wait for";
  case error::argument_list_too_long:
    return "the argument list is too long";
  case error::executable_format_error:
    return "the file is not in a valid executable format";
  case error::broken_pipe:
    return "the pipe or socket has no reader";
  case error::owner_dead:
    return "the previous owner of the lock died while holding it";
  case error::state_not_recoverable:
    return "the protected state cannot be recovered";
  case error::no_lock_available:
    return "no lock is available";
  case error::identifier_removed:
    return "the identifier was removed";
  case error::no_message:
    return "no message of the requested type is available";
  case error::connection_refused:
    return "the peer refused the connection";
  case error::connection_reset:
    return "the connection was reset by the peer";
  case error::connection_aborted:
    return "the connection was aborted";
  case error::not_connected:
    return "the socket is not connected";
  case error::already_connected:
    return "the socket is already connected";
  case error::address_in_use:
    return "the address is already in use";
  case error::address_not_available:
    return "the requested address is not available";
  case error::host_unreachable:
    return "the host is unreachable";
  case error::network_unreachable:
    return "the network is unreachable";
  case error::network_down:
    return "the network is down";
  case error::operation_in_progress:
    return "the operation is already in progress";
  case error::message_too_large:
    return "the message is too large for the transport";
  case error::not_a_socket:
    return "the object is not a socket";
  case error::protocol_error:
    return "a protocol error occurred";
  case error::protocol_not_supported:
    return "the protocol is not supported";
  case error::address_family_not_supported:
    return "the address family is not supported";
  case error::illegal_byte_sequence:
    return "an invalid or incomplete byte sequence was encountered";
  case error::bad_message:
    return "the message is malformed";
  }
  return "unknown reloco::error";
}

RELOCO_API std::error_condition error_category_impl::default_error_condition(int ev) const noexcept {
  switch (static_cast<error>(ev)) {
  case error::allocation_failed:
    return std::make_error_condition(std::errc::not_enough_memory);
  case error::invalid_argument:
    return std::make_error_condition(std::errc::invalid_argument);
  case error::out_of_range:
  case error::out_of_bounds:
    return std::make_error_condition(std::errc::result_out_of_range);
  case error::already_exists:
    return std::make_error_condition(std::errc::file_exists);
  case error::deadlock:
    return std::make_error_condition(std::errc::resource_deadlock_would_occur);
  case error::timed_out:
    return std::make_error_condition(std::errc::timed_out);
  case error::try_again:
    return std::make_error_condition(std::errc::resource_unavailable_try_again);
  case error::unsupported_operation:
    return std::make_error_condition(std::errc::operation_not_supported);
  case error::capacity_exceeded:
    return std::make_error_condition(std::errc::no_buffer_space);
  case error::permission_denied:
    return std::make_error_condition(std::errc::permission_denied);
  case error::security_violation:
    return std::make_error_condition(std::errc::permission_denied);
  case error::interrupted:
    return std::make_error_condition(std::errc::interrupted);
  case error::busy:
    return std::make_error_condition(std::errc::device_or_resource_busy);
  case error::io_error:
    return std::make_error_condition(std::errc::io_error);
  case error::operation_canceled:
    return std::make_error_condition(std::errc::operation_canceled);
  case error::integer_overflow:
    return std::make_error_condition(std::errc::value_too_large);
  case error::division_by_zero:
    return std::make_error_condition(std::errc::argument_out_of_domain);
  case error::bad_file_descriptor:
    return std::make_error_condition(std::errc::bad_file_descriptor);
  case error::not_a_directory:
    return std::make_error_condition(std::errc::not_a_directory);
  case error::is_a_directory:
    return std::make_error_condition(std::errc::is_a_directory);
  case error::name_too_long:
    return std::make_error_condition(std::errc::filename_too_long);
  case error::no_space:
    return std::make_error_condition(std::errc::no_space_on_device);
  case error::file_too_large:
    return std::make_error_condition(std::errc::file_too_large);
  case error::too_many_open_files:
    return std::make_error_condition(std::errc::too_many_files_open);
  case error::read_only_filesystem:
    return std::make_error_condition(std::errc::read_only_file_system);
  case error::directory_not_empty:
    return std::make_error_condition(std::errc::directory_not_empty);
  case error::cross_device_link:
    return std::make_error_condition(std::errc::cross_device_link);
  case error::too_many_links:
    return std::make_error_condition(std::errc::too_many_links);
  case error::symlink_loop:
    return std::make_error_condition(std::errc::too_many_symbolic_link_levels);
  case error::text_file_busy:
    return std::make_error_condition(std::errc::text_file_busy);
  case error::invalid_seek:
    return std::make_error_condition(std::errc::invalid_seek);
  case error::not_a_tty:
    return std::make_error_condition(std::errc::inappropriate_io_control_operation);
  case error::no_such_device:
    return std::make_error_condition(std::errc::no_such_device);
  case error::no_such_process:
    return std::make_error_condition(std::errc::no_such_process);
  case error::no_child_process:
    return std::make_error_condition(std::errc::no_child_process);
  case error::argument_list_too_long:
    return std::make_error_condition(std::errc::argument_list_too_long);
  case error::executable_format_error:
    return std::make_error_condition(std::errc::executable_format_error);
  case error::broken_pipe:
    return std::make_error_condition(std::errc::broken_pipe);
  case error::owner_dead:
    return std::make_error_condition(std::errc::owner_dead);
  case error::state_not_recoverable:
    return std::make_error_condition(std::errc::state_not_recoverable);
  case error::no_lock_available:
    return std::make_error_condition(std::errc::no_lock_available);
  case error::identifier_removed:
    return std::make_error_condition(std::errc::identifier_removed);
  case error::no_message:
    // std::errc::no_message_available (ENODATA, an XSI STREAMS code) is deprecated in libc++; use the errno value.
    return std::error_condition(ENODATA, std::generic_category());
  case error::connection_refused:
    return std::make_error_condition(std::errc::connection_refused);
  case error::connection_reset:
    return std::make_error_condition(std::errc::connection_reset);
  case error::connection_aborted:
    return std::make_error_condition(std::errc::connection_aborted);
  case error::not_connected:
    return std::make_error_condition(std::errc::not_connected);
  case error::already_connected:
    return std::make_error_condition(std::errc::already_connected);
  case error::address_in_use:
    return std::make_error_condition(std::errc::address_in_use);
  case error::address_not_available:
    return std::make_error_condition(std::errc::address_not_available);
  case error::host_unreachable:
    return std::make_error_condition(std::errc::host_unreachable);
  case error::network_unreachable:
    return std::make_error_condition(std::errc::network_unreachable);
  case error::network_down:
    return std::make_error_condition(std::errc::network_down);
  case error::operation_in_progress:
    return std::make_error_condition(std::errc::operation_in_progress);
  case error::message_too_large:
    return std::make_error_condition(std::errc::message_size);
  case error::not_a_socket:
    return std::make_error_condition(std::errc::not_a_socket);
  case error::protocol_error:
    return std::make_error_condition(std::errc::protocol_error);
  case error::protocol_not_supported:
    return std::make_error_condition(std::errc::protocol_not_supported);
  case error::address_family_not_supported:
    return std::make_error_condition(std::errc::address_family_not_supported);
  case error::illegal_byte_sequence:
    return std::make_error_condition(std::errc::illegal_byte_sequence);
  case error::bad_message:
    return std::make_error_condition(std::errc::bad_message);
  case error::in_place_growth_failed:
  case error::empty_pointer:
  case error::pointer_expired:
  case error::no_owner:
  case error::invalid_owner:
  case error::still_locked:
  case error::not_locked:
  case error::not_initialized:
  case error::container_empty:
  case error::not_found:
  case error::invalid_state:
  case error::resource_exhausted:
  case error::page_fault:
    break;
  }
  return std::error_category::default_error_condition(ev);
}

RELOCO_API bool error_category_impl::same_name(const std::error_category &other) const noexcept {
  RELOCO_UNSAFE("name() of a std::error_category returns a NUL-terminated string that lives as long as the category") {
    return std::string_view(other.name()) == std::string_view(name());
  }
}

RELOCO_API bool error_category_impl::equivalent(const std::error_code &code, int condition) const noexcept {
  if (*this == code.category())
    return code.value() == condition;
  if (same_name(code.category()))
    return code.value() == condition;
  return default_error_condition(condition) == std::error_condition(code.value(), code.category());
}

RELOCO_API bool error_category_impl::equivalent(int code, const std::error_condition &condition) const noexcept {
  if (default_error_condition(code) == condition)
    return true;
  if (same_name(condition.category()))
    return code == condition.value();
  return false;
}

} // namespace detail

RELOCO_API const std::error_category &error_category() noexcept {
  static const detail::error_category_impl instance;
  return instance;
}

RELOCO_API std::error_code make_error_code(error e) noexcept { return {static_cast<int>(e), error_category()}; }

RELOCO_API std::error_condition make_error_condition(error e) noexcept {
  return {static_cast<int>(e), error_category()};
}
