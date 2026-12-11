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
 * keeping its own hidden copy. The same mechanism backs
 * `RELOCO_SINGLETON_DECLARE`/`RELOCO_ATOMIC_SINGLETON_DECLARE`
 * (fallible_singleton.hpp) and `RELOCO_TLS_SLOT_INDEX_DECLARE`
 * (tls_slot_vector.hpp). Also the building blocks a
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

/** @brief `RELOCO_DETAIL_SLOT_EXTERN` for a class template declared with
 * class-key @p key (`class` or `struct`; a mismatch trips Clang's
 * `-Wmismatched-tags`). */
#define RELOCO_DETAIL_SLOT_EXTERN_KEY(key, ...) extern template key RELOCO_DETAIL_SLOT_VISIBILITY __VA_ARGS__
/** @brief `RELOCO_DETAIL_SLOT_INSTANTIATE` for class-key @p key. */
#define RELOCO_DETAIL_SLOT_INSTANTIATE_KEY(key, ...) template key __VA_ARGS__

/**
 * @brief Windows (PE/COFF) counterpart of `RELOCO_DETAIL_SLOT_EXTERN`: an
 * `extern template` declaration of one *member function* (the class's
 * out-of-line state accessor, given as a full declarator) carrying the
 * library's @p api (`__declspec(dllimport)` in modules using the slot,
 * `__declspec(dllexport)` in its owner).
 *
 * Only the accessor is exported, never the class: MSVC rejects a dll
 * interface on `thread_local` data (C2492), and MinGW does not export a
 * class's inline members from an explicit instantiation, so consumers
 * would fail to link. With the accessor alone, every module inlines the
 * class's own members as usual and calls the owner's accessor for the
 * state. The plain definition inherits @p api, but
 * `RELOCO_DETAIL_SLOT_INSTANTIATE_MEMBER` repeats it, as MSVC documents.
 */
#define RELOCO_DETAIL_SLOT_EXTERN_MEMBER(api, ...) extern template api __VA_ARGS__
/** @brief The matching explicit instantiation definition (Windows). */
#define RELOCO_DETAIL_SLOT_INSTANTIATE_MEMBER(api, ...) template api __VA_ARGS__

/**
 * @brief Complete declaration of one owned specialization `...` (class-key
 * @p key) whose state lives entirely in its own static members and is
 * reached only through out-of-line accessors: the marker plus the
 * attributed `extern template` (ELF only -- Windows callers use
 * `RELOCO_DETAIL_SLOT_EXTERN_MEMBER` on each accessor instead).
 */
#define RELOCO_DETAIL_SLOT_DECLARE(key, ...)                                                                           \
  RELOCO_DETAIL_SLOT_MARK_DECLARED(__VA_ARGS__);                                                                       \
  RELOCO_DETAIL_SLOT_EXTERN_KEY(key, __VA_ARGS__)
/**
 * @brief Complete definition matching `RELOCO_DETAIL_SLOT_DECLARE`; @p macro
 * names the public macro for the diagnostic.
 */
#define RELOCO_DETAIL_SLOT_DEFINE(key, macro, ...)                                                                     \
  RELOCO_DETAIL_SLOT_REQUIRE_DECLARED(macro, __VA_ARGS__);                                                             \
  RELOCO_DETAIL_SLOT_INSTANTIATE_KEY(key, __VA_ARGS__)
