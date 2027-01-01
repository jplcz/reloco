// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file json_pointer.hpp
 * @brief Places in a `json` document named by text, and changes that are documents themselves.
 *
 * @code
 * auto port = reloco::json_at(config, "/servers/0/port");             // JSON Pointer, RFC 6901
 *
 * auto patch = reloco::json::parse(R"([{"op": "add", "path": "/tags/-", "value": "new"}])");
 * auto ok = reloco::json_patch(config, *patch);                       // JSON Patch, RFC 6902
 *
 * auto changes = reloco::json::parse(R"({"name": "b", "old": null})");
 * auto ok2 = reloco::json_merge_patch(config, *changes);              // JSON Merge Patch, RFC 7396
 * @endcode
 *
 * - A pointer is a `/` before each key or index. In a key `~1` stands for `/`, and `~0` for `~`. The empty one is the
 *   whole document. What `data_path` says about an error is one, too.
 * - A patch is applied as a whole or not at all: the changes are made to a copy.
 */

#include "detail/compat.hpp"
#include "detail/json_number.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief The value at @p pointer. `not_found` if there is none, `invalid_argument` if that is no pointer. */
[[nodiscard]] RELOCO_API result<const json &> json_at(const json &document RELOCO_LIFETIMEBOUND,
                                                      string_view pointer) noexcept;
[[nodiscard]] RELOCO_API result<json &> json_at(json &document RELOCO_LIFETIMEBOUND, string_view pointer) noexcept;

/**
 * @brief Applies @p patch, an array of operations, to @p document. `bad_message` if it is no patch, `not_found` if
 * there is nothing at a place that it names, `out_of_bounds` for a place after the end of an array, and `invalid_state`
 * if a `test` finds something else.
 */
[[nodiscard]] RELOCO_API result<void> json_patch(json &document, const json &patch) noexcept;

/** @brief Sets in @p document what is in @p changes, and removes what is null there. Fails only without memory. */
[[nodiscard]] RELOCO_API result<void> json_merge_patch(json &document, const json &changes) noexcept;

/** @brief Whether both say the same, whatever the order of keys and the types of numbers: 1 is 1.0. (`==` minds both.)
 * Of entries with the same key, only the last one counts, as for a lookup. */
[[nodiscard]] RELOCO_API bool json_equivalent(const json &a, const json &b) noexcept;

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "json_pointer.ipp"
#endif

} // namespace reloco
