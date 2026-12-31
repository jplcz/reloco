// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_message.hpp
 * @brief What HTTP/2 and HTTP/3 have in common: which headers a message may have. For `http2.hpp` and `http3.hpp`.
 */

#include "../http.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "compat.hpp"

#include <cstdint>

namespace reloco {
namespace http {
namespace detail {

/** @brief What the headers that begin with ':' say. */
struct RELOCO_POINTER pseudo_headers {
  unsigned status{0};
  string_view method{};
  string_view target{};
  string_view authority{};
  string_view scheme{};
};

/** @brief Whether these may be the regular headers of a message: names in small letters, and nothing about the
 * connection. */
[[nodiscard]] RELOCO_API bool all_allowed(span<const header> list) noexcept;
/** @brief Whether this may be a target, a method, a scheme or an authority. */
[[nodiscard]] RELOCO_API bool is_target(string_view text) noexcept;
/** @brief Takes the headers that begin with ':' into @p e; false if they are not those of such a message. */
[[nodiscard]] RELOCO_API bool read_pseudo(span<const header> list, bool response, pseudo_headers &e) noexcept;
/** @brief The size of the body, or -1 if it is not said; nothing if what is said makes no sense. */
[[nodiscard]] RELOCO_API optional<std::int64_t> read_length(header_list headers) noexcept;

} // namespace detail
} // namespace http

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "http_message.ipp"
#endif

} // namespace reloco
