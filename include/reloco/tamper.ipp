// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file tamper.ipp @brief Out-of-line accessors of
 * security::os_integer_region_cookie (see tamper.hpp). Included from that
 * header, inside namespace reloco::security, guarded on
 * RELOCO_SHARED_PROVIDE_DEFINITIONS and !RELOCO_KERNEL. Never included
 * directly. */

RELOCO_API uint64_t os_integer_region_cookie::integer_region_cookie() noexcept {
  RELOCO_UNSAFE("@@REASON@@") { return cookie.get_or_init(detail::generate_weak_region_cookie); }
}

RELOCO_API uint64_t os_integer_region_cookie::integer_region_cookie1() noexcept {
  RELOCO_UNSAFE("@@REASON@@") { return cookie1.get_or_init(detail::generate_weak_region_cookie); }
}

RELOCO_API uint64_t os_integer_region_cookie::integer_region_cookie2() noexcept {
  RELOCO_UNSAFE("@@REASON@@") { return cookie2.get_or_init(detail::generate_weak_region_cookie); }
}
