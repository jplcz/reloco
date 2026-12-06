// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file error.ipp @brief Out-of-line body for `reloco::error_name()` (see error.hpp). Included from error.hpp
 * itself, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS (see reloco/detail/compat.hpp). Never included directly.
 * Keeping the 30-case switch out of line means it is emitted once per program, not once per use.
 */

RELOCO_API const char *RELOCO_STATIC_STR error_name(error e) noexcept {
  switch (e) {
  case error::allocation_failed:
    return "allocation_failed";
  case error::in_place_growth_failed:
    return "in_place_growth_failed";
  case error::unsupported_operation:
    return "unsupported_operation";
  case error::out_of_range:
    return "out_of_range";
  case error::invalid_argument:
    return "invalid_argument";
  case error::already_exists:
    return "already_exists";
  case error::empty_pointer:
    return "empty_pointer";
  case error::pointer_expired:
    return "pointer_expired";
  case error::no_owner:
    return "no_owner";
  case error::out_of_bounds:
    return "out_of_bounds";
  case error::deadlock:
    return "deadlock";
  case error::invalid_owner:
    return "invalid_owner";
  case error::still_locked:
    return "still_locked";
  case error::not_locked:
    return "not_locked";
  case error::timed_out:
    return "timed_out";
  case error::try_again:
    return "try_again";
  case error::not_initialized:
    return "not_initialized";
  case error::container_empty:
    return "container_empty";
  case error::not_found:
    return "not_found";
  case error::integer_overflow:
    return "integer_overflow";
  case error::division_by_zero:
    return "division_by_zero";
  case error::capacity_exceeded:
    return "capacity_exceeded";
  case error::invalid_state:
    return "invalid_state";
  case error::permission_denied:
    return "permission_denied";
  case error::interrupted:
    return "interrupted";
  case error::resource_exhausted:
    return "resource_exhausted";
  case error::busy:
    return "busy";
  case error::io_error:
    return "io_error";
  case error::operation_canceled:
    return "operation_canceled";
  case error::security_violation:
    return "security_violation";
  case error::page_fault:
    return "page_fault";
  }
  return "unknown";
}
