// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file masked_pointer.ipp @brief Out-of-line cookie accessors of
 * security::sw_cookie_traits and security::sw_signed_cookie_traits (see
 * masked_pointer.hpp). Included from that header, inside namespace
 * reloco::security, guarded on RELOCO_SHARED_PROVIDE_DEFINITIONS and
 * !RELOCO_KERNEL. Never included directly.
 *
 * Under RELOCO_SHARED these bodies, and so the cookies' storage, exist only
 * in the RELOCO_SHARED_BUILD translation unit: a pointer masked in one
 * module unmasks in every other, on every platform. */

RELOCO_API uintptr_t sw_cookie_traits::cookie() noexcept {
  return g_cookie_.get_or_init([]() noexcept { return detail::generate_process_cookie(); });
}

RELOCO_API uintptr_t sw_signed_cookie_traits::obfuscation_cookie() noexcept {
  return g_obfuscation_cookie_.get_or_init([]() noexcept { return detail::generate_process_cookie(); });
}

RELOCO_API uintptr_t sw_signed_cookie_traits::sign_cookie() noexcept {
  return g_sign_cookie_.get_or_init([]() noexcept {
    return detail::generate_process_cookie(detail::avalanche_mix(
        // Intentional low-limb/bit extraction: wrap-around is the operation.
        static_cast<uint32_t>(detail::generate_weak_process_cookie() ^ UINT64_C(0x5c5c5c5c5c5c5c5c))));
  });
}
