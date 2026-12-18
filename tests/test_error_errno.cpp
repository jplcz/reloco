// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/error_errno.hpp>

#include <cerrno>

using reloco::error;
using reloco::to_errno;

TEST(ErrorErrnoTest, MapsCommonMembersToExpectedErrno) {
  EXPECT_EQ(to_errno(error::allocation_failed), ENOMEM);
  EXPECT_EQ(to_errno(error::invalid_argument), EINVAL);
  EXPECT_EQ(to_errno(error::out_of_range), ERANGE);
  EXPECT_EQ(to_errno(error::out_of_bounds), ERANGE);
  EXPECT_EQ(to_errno(error::already_exists), EEXIST);
  EXPECT_EQ(to_errno(error::deadlock), EDEADLK);
  EXPECT_EQ(to_errno(error::timed_out), ETIMEDOUT);
  EXPECT_EQ(to_errno(error::try_again), EAGAIN);
  EXPECT_EQ(to_errno(error::unsupported_operation), ENOTSUP);
  EXPECT_EQ(to_errno(error::capacity_exceeded), ENOBUFS);
  EXPECT_EQ(to_errno(error::permission_denied), EACCES);
  EXPECT_EQ(to_errno(error::security_violation), EACCES);
  EXPECT_EQ(to_errno(error::interrupted), EINTR);
  EXPECT_EQ(to_errno(error::busy), EBUSY);
  EXPECT_EQ(to_errno(error::still_locked), EBUSY);
  EXPECT_EQ(to_errno(error::io_error), EIO);
  EXPECT_EQ(to_errno(error::operation_canceled), ECANCELED);
  EXPECT_EQ(to_errno(error::integer_overflow), EOVERFLOW);
  EXPECT_EQ(to_errno(error::division_by_zero), EDOM);
  EXPECT_EQ(to_errno(error::not_found), ENOENT);
  EXPECT_EQ(to_errno(error::page_fault), EFAULT);
  EXPECT_EQ(to_errno(error::no_owner), EPERM);
  EXPECT_EQ(to_errno(error::invalid_owner), EPERM);
  EXPECT_EQ(to_errno(error::resource_exhausted), EAGAIN);
}

TEST(ErrorErrnoTest, ApproximatedMembersFallBackToInvalidArgument) {
  EXPECT_EQ(to_errno(error::empty_pointer), EINVAL);
  EXPECT_EQ(to_errno(error::not_locked), EINVAL);
  EXPECT_EQ(to_errno(error::not_initialized), EINVAL);
  EXPECT_EQ(to_errno(error::invalid_state), EINVAL);
  EXPECT_EQ(to_errno(error::container_empty), ENOENT);
  EXPECT_EQ(to_errno(error::in_place_growth_failed), ENOMEM);
}

TEST(ErrorErrnoTest, IsConstexprEvaluable) {
  constexpr int mapped = to_errno(error::invalid_argument);
  static_assert(mapped == EINVAL, "to_errno must be usable in a constant expression");
  EXPECT_EQ(mapped, EINVAL);
}

TEST(ErrorErrnoTest, EveryEnumeratorMapsToANonZeroErrno) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    constexpr error all_errors[] = {
        error::allocation_failed,
        error::in_place_growth_failed,
        error::unsupported_operation,
        error::out_of_range,
        error::invalid_argument,
        error::already_exists,
        error::empty_pointer,
        error::pointer_expired,
        error::no_owner,
        error::out_of_bounds,
        error::deadlock,
        error::invalid_owner,
        error::still_locked,
        error::not_locked,
        error::timed_out,
        error::try_again,
        error::not_initialized,
        error::container_empty,
        error::not_found,
        error::integer_overflow,
        error::division_by_zero,
        error::capacity_exceeded,
        error::invalid_state,
        error::permission_denied,
        error::interrupted,
        error::resource_exhausted,
        error::busy,
        error::io_error,
        error::operation_canceled,
        error::security_violation,
        error::page_fault,
        error::bad_file_descriptor,
        error::not_a_directory,
        error::is_a_directory,
        error::name_too_long,
        error::no_space,
        error::file_too_large,
        error::too_many_open_files,
        error::read_only_filesystem,
        error::directory_not_empty,
        error::cross_device_link,
        error::too_many_links,
        error::symlink_loop,
        error::text_file_busy,
        error::invalid_seek,
        error::not_a_tty,
        error::no_such_device,
        error::no_such_process,
        error::no_child_process,
        error::argument_list_too_long,
        error::executable_format_error,
        error::broken_pipe,
        error::owner_dead,
        error::state_not_recoverable,
        error::no_lock_available,
        error::identifier_removed,
        error::no_message,
        error::connection_refused,
        error::connection_reset,
        error::connection_aborted,
        error::not_connected,
        error::already_connected,
        error::address_in_use,
        error::address_not_available,
        error::host_unreachable,
        error::network_unreachable,
        error::network_down,
        error::operation_in_progress,
        error::message_too_large,
        error::not_a_socket,
        error::protocol_error,
        error::protocol_not_supported,
        error::address_family_not_supported,
        error::illegal_byte_sequence,
        error::bad_message,
    };

    for (error e : all_errors) {
      EXPECT_NE(to_errno(e), 0) << "error enumerator " << static_cast<int>(e) << " mapped to errno 0";
    }
  }
}

using reloco::from_errno;

TEST(ErrorErrnoTest, FromErrnoMapsCommonValues) {
  EXPECT_EQ(from_errno(ENOMEM), error::allocation_failed);
  EXPECT_EQ(from_errno(EINVAL), error::invalid_argument);
  EXPECT_EQ(from_errno(ENOENT), error::not_found);
  EXPECT_EQ(from_errno(EEXIST), error::already_exists);
  EXPECT_EQ(from_errno(EAGAIN), error::try_again);
  EXPECT_EQ(from_errno(EBUSY), error::busy);
  EXPECT_EQ(from_errno(ETIMEDOUT), error::timed_out);
  EXPECT_EQ(from_errno(EACCES), error::permission_denied);
  EXPECT_EQ(from_errno(EPERM), error::permission_denied);
  EXPECT_EQ(from_errno(EIO), error::io_error);
  EXPECT_EQ(from_errno(EFAULT), error::page_fault);
  EXPECT_EQ(from_errno(ENOTSUP), error::unsupported_operation);
}

TEST(ErrorErrnoTest, FromErrnoUnknownBecomesIoError) {
  EXPECT_EQ(from_errno(0), error::io_error);
  EXPECT_EQ(from_errno(-EINVAL), error::io_error); // callers negate first; a negative value is not an errno
  EXPECT_EQ(from_errno(99999), error::io_error);
}

TEST(ErrorErrnoTest, FromErrnoIsConstexprAndRoundTripsOwnedMembers) {
  static_assert(from_errno(ENOMEM) == error::allocation_failed, "from_errno must be constexpr");
  // Lossy in general, but members that own their errno survive the round trip.
  for (error e : {error::allocation_failed, error::invalid_argument, error::already_exists, error::timed_out,
                  error::try_again, error::not_found, error::interrupted, error::operation_canceled, error::page_fault,
                  error::busy, error::deadlock, error::integer_overflow}) {
    EXPECT_EQ(from_errno(to_errno(e)), e) << static_cast<int>(e);
  }
}

TEST(ErrorErrnoTest, PosixCodesRoundTripThroughErrno) {
  for (error e : {error::bad_file_descriptor,
                  error::not_a_directory,
                  error::is_a_directory,
                  error::name_too_long,
                  error::no_space,
                  error::file_too_large,
                  error::too_many_open_files,
                  error::read_only_filesystem,
                  error::directory_not_empty,
                  error::cross_device_link,
                  error::too_many_links,
                  error::symlink_loop,
                  error::text_file_busy,
                  error::invalid_seek,
                  error::not_a_tty,
                  error::no_such_device,
                  error::no_such_process,
                  error::no_child_process,
                  error::argument_list_too_long,
                  error::executable_format_error,
                  error::broken_pipe,
                  error::owner_dead,
                  error::state_not_recoverable,
                  error::no_lock_available,
                  error::identifier_removed,
                  error::no_message,
                  error::connection_refused,
                  error::connection_reset,
                  error::connection_aborted,
                  error::not_connected,
                  error::already_connected,
                  error::address_in_use,
                  error::address_not_available,
                  error::host_unreachable,
                  error::network_unreachable,
                  error::network_down,
                  error::operation_in_progress,
                  error::message_too_large,
                  error::not_a_socket,
                  error::protocol_error,
                  error::protocol_not_supported,
                  error::address_family_not_supported,
                  error::illegal_byte_sequence,
                  error::bad_message}) {
    EXPECT_EQ(from_errno(to_errno(e)), e) << static_cast<int>(e);
  }
  EXPECT_EQ(from_errno(ENFILE), error::resource_exhausted);
}
