// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file tamper.ipp @brief Out-of-line accessors of
 * security::os_integer_region_cookie (see tamper.hpp). Included from that
 * header, inside namespace reloco::security, guarded on
 * RELOCO_SHARED_PROVIDE_DEFINITIONS and !RELOCO_KERNEL. Never included
 * directly. */

RELOCO_API uint64_t os_integer_region_cookie::integer_region_cookie() noexcept {
  return cookie.get_or_init([]() noexcept { return detail::generate_region_cookie(UINT64_C(0x9e3779b97f4a7c15)); });
}

RELOCO_API uint64_t os_integer_region_cookie::integer_region_cookie1() noexcept {
  return cookie1.get_or_init([]() noexcept { return detail::generate_region_cookie(UINT64_C(0xbf58476d1ce4e5b9)); });
}

RELOCO_API uint64_t os_integer_region_cookie::integer_region_cookie2() noexcept {
  return cookie2.get_or_init([]() noexcept { return detail::generate_region_cookie(UINT64_C(0x94d049bb133111eb)); });
}
