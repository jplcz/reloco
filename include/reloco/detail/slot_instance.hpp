// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file slot_instance.hpp
 * @brief Shared building blocks of the declare/define macro pairs that give
 * one `tls_provider<T, Tag>` (`RELOCO_TLS_DECLARE`/`RELOCO_TLS_DEFINE`, see
 * tls_provider.hpp) or `per_cpu_provider<T, Tag>` (`RELOCO_PER_CPU_DECLARE`/
 * `RELOCO_PER_CPU_DEFINE`, see per_cpu_provider.hpp) slot a single owning
 * module, so every shared object of a program binds to one slot instead of
 * keeping its own hidden copy. Also the building blocks a
 * `RELOCO_TLS_MODEL_OS`/`RELOCO_PER_CPU_MODEL_OS` port may use in its own
 * `*_MODEL_OS_DECLARE`/`*_MODEL_OS_DEFINE` hooks.
 *
 * Why the attribute sits on the declaration only: GCC accepts a
 * `visibility` attribute on the *first* explicit instantiation declaration
 * of a specialization and rejects (`-Wattributes`, "type attributes
 * ignored after type is already defined") one on any later explicit
 * instantiation -- including the owner's own definition, which always
 * follows the header's declaration. The plain definition then inherits the
 * declaration's default visibility on both GCC and Clang, regardless of
 * `-fvisibility=hidden`/`-fvisibility-inlines-hidden` or the template
 * arguments' own visibility.
 *
 * Because a definition that did *not* see the declaration first would
 * silently come out hidden, every declaration also specializes
 * `detail::slot_declared<Provider>`, and every definition
 * `static_assert`s on it.
 */

#include "compat.hpp"

#include <type_traits>

namespace reloco::detail {

/** @brief `true` once a `*_DECLARE` macro has declared `Provider`'s slot in
 * this translation unit; checked by the matching `*_DEFINE`. */
template <typename Provider> struct slot_declared : std::false_type {};

} // namespace reloco::detail

#if RELOCO_HAS_ATTRIBUTE(visibility)
#define RELOCO_DETAIL_SLOT_VISIBILITY __attribute__((visibility("default")))
#else
#define RELOCO_DETAIL_SLOT_VISIBILITY
#endif

/** @brief Records that the slot of provider type `...` was declared. */
#define RELOCO_DETAIL_SLOT_MARK_DECLARED(...)                                                                          \
  template <> struct reloco::detail::slot_declared<__VA_ARGS__> : std::true_type {}

/** @brief Explicit instantiation declaration, with default visibility, of
 * one class template specialization holding slot state. */
#define RELOCO_DETAIL_SLOT_EXTERN(...) extern template struct RELOCO_DETAIL_SLOT_VISIBILITY __VA_ARGS__

/** @brief The matching explicit instantiation definition (inherits the
 * declaration's visibility -- see this file's docs). */
#define RELOCO_DETAIL_SLOT_INSTANTIATE(...) template struct __VA_ARGS__

/** @brief Fails to compile unless the slot of provider type `...` was
 * declared earlier in this translation unit. @p macro names the calling
 * macro, as a string literal, for the diagnostic. */
#define RELOCO_DETAIL_SLOT_REQUIRE_DECLARED(macro, ...)                                                                \
  static_assert(::reloco::detail::slot_declared<__VA_ARGS__>::value,                                                   \
                macro " must follow the matching *_DECLARE in the same translation unit (include the header that "     \
                      "declares the slot first), or the owner's definition would not be exported")
