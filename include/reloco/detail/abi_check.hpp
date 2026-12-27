// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file detail/abi_check.hpp
 * @brief Link-time guard against mixing `RELOCO_SHARED` modules built with different reloco configurations.
 *
 * Some configuration macros change object layout without changing any mangled name: `RELOCO_SSO_STRING_CAPACITY`
 * (`sso_string`), the mutex and thread backends (`mutex`, `thread`), `RELOCO_TLS_MAX_SLOTS`, and whether fault
 * injection is compiled in. A consumer built with one value and a reloco shared library built with another would
 * link fine and corrupt memory at run time.
 *
 * `RELOCO_DETAIL_ABI_CHECK(setting)` turns that into a link error. In the `RELOCO_SHARED_BUILD` translation unit
 * (reloco_compile.hpp) it defines an exported marker function `reloco_abi_<setting>`; in every `RELOCO_SHARED`
 * consumer translation unit that includes the header using it, it keeps a reference to that marker. A mismatch then
 * fails when linking (`undefined reference to reloco_abi_sso_string_capacity_23`), or when a plugin is loaded
 * (`undefined symbol: ...`), naming the setting that differs. Header-only builds (no `RELOCO_SHARED`) compile reloco
 * into each module and do nothing here.
 *
 * Settings that are free to differ across modules have no marker: the TLS and per-CPU models (reloco's own
 * thread-local state sits behind `RELOCO_API` functions; a user slot shared through `*_DECLARE`/`*_DEFINE` already
 * fails to link on a mismatch) and the futex backend (same functions, same layout).
 *
 * Off by default: the markers become part of the shared library's exported interface, and a library built with the
 * check cannot be used by consumers built without it (or the other way round) once a distribution mixes packages.
 * Set `RELOCO_ENABLE_ABI_CHECK` to 1 (in `reloco_user_config.hpp` or with `-D`) for the library and every consumer
 * alike to turn it on.
 */

#include "../lifetime.hpp"
#include "compat.hpp"

#if !defined(RELOCO_ENABLE_ABI_CHECK)
#define RELOCO_ENABLE_ABI_CHECK 0
#endif

#define RELOCO_DETAIL_ABI_CAT_(a, b) a##b
#define RELOCO_DETAIL_ABI_CAT(a, b) RELOCO_DETAIL_ABI_CAT_(a, b)
#define RELOCO_DETAIL_ABI_STR_(x) #x
#define RELOCO_DETAIL_ABI_STR(x) RELOCO_DETAIL_ABI_STR_(x)

// Keeps the consumer's reference to the marker through optimization and --gc-sections.
#if defined(__GNUC__) || defined(__clang__)
#if defined(__ELF__) && defined(__has_attribute)
#if __has_attribute(retain)
#define RELOCO_DETAIL_ABI_KEEP __attribute__((used, retain))
#endif
#endif
#if !defined(RELOCO_DETAIL_ABI_KEEP)
#define RELOCO_DETAIL_ABI_KEEP __attribute__((used))
#endif
#else
#define RELOCO_DETAIL_ABI_KEEP
#endif

// The import symbol MSVC's `/include:` must name for a dllimport'ed marker (x86 C names carry a leading
// underscore). Also used by microfmt's own abi_check.hpp.
#if defined(_M_IX86)
#define RELOCO_DETAIL_ABI_IMPORT_PREFIX "__imp__"
#else
#define RELOCO_DETAIL_ABI_IMPORT_PREFIX "__imp_"
#endif

#define RELOCO_DETAIL_ABI_MARKER                                                                                       \
  RELOCO_UNSAFE_ATTR("a marker with a reloco_abi_ name, which only this check declares and the shared library "        \
                     "defines")

#if !RELOCO_ENABLE_ABI_CHECK
#define RELOCO_DETAIL_ABI_CHECK(setting) static_assert(true, "require a semicolon")
#elif defined(RELOCO_SHARED) && defined(RELOCO_SHARED_BUILD)
/** @brief Defines the exported marker for @p setting (build translation unit). Use at global scope. */
#define RELOCO_DETAIL_ABI_CHECK(setting)                                                                               \
  extern "C" RELOCO_DETAIL_ABI_MARKER RELOCO_API void RELOCO_DETAIL_ABI_CAT(reloco_abi_, setting)() noexcept {}        \
  static_assert(true, "require a semicolon")
#elif defined(RELOCO_SHARED) && defined(_MSC_VER) && !defined(__clang__)
// MSVC has no `used`; force the import instead (see RELOCO_DETAIL_ABI_IMPORT_PREFIX).
#define RELOCO_DETAIL_ABI_CHECK(setting)                                                                               \
  extern "C" RELOCO_DETAIL_ABI_MARKER RELOCO_API void RELOCO_DETAIL_ABI_CAT(reloco_abi_, setting)() noexcept;          \
  __pragma(comment(linker, "/include:" RELOCO_DETAIL_ABI_IMPORT_PREFIX RELOCO_DETAIL_ABI_STR(RELOCO_DETAIL_ABI_CAT(    \
                               reloco_abi_, setting)))) static_assert(true, "require a semicolon")
#elif defined(RELOCO_SHARED)
/** @brief References the marker for @p setting (consumer translation unit). Use at global scope. */
#define RELOCO_DETAIL_ABI_CHECK(setting)                                                                               \
  extern "C" RELOCO_DETAIL_ABI_MARKER RELOCO_API void RELOCO_DETAIL_ABI_CAT(reloco_abi_, setting)() noexcept;          \
  namespace {                                                                                                          \
  [[maybe_unused]] RELOCO_DETAIL_ABI_KEEP void (*const RELOCO_DETAIL_ABI_CAT(reloco_abi_ref_, setting))() noexcept =   \
      &RELOCO_DETAIL_ABI_CAT(reloco_abi_, setting);                                                                    \
  }                                                                                                                    \
  static_assert(true, "require a semicolon")
#else
#define RELOCO_DETAIL_ABI_CHECK(setting) static_assert(true, "require a semicolon")
#endif
