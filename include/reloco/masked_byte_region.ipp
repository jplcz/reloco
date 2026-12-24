// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file masked_byte_region.ipp @brief Out-of-line body of
 * security::os_byte_region_cookie::byte_region_cookie (see
 * masked_byte_region.hpp). Included from that header, inside namespace
 * reloco::security, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS. Never
 * included directly. */

RELOCO_API uint64_t os_byte_region_cookie::byte_region_cookie() noexcept {
  RELOCO_UNSAFE("a once_lock is Sync (initialization is synchronized); the block is needed only because get_or_init is "
                "not const yet, so the static cannot be const") {
    return cookie.get_or_init([]() noexcept { return detail::generate_region_cookie(0); });
  }
}
