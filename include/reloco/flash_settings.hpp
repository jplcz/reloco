// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flash_settings.hpp
 * @brief Values of your own types in a `flash_store`, as CBOR.
 *
 * @code
 * struct wifi { reloco::inline_string<32> ssid; std::uint8_t channel = 1; };
 * RELOCO_JSON_FIELDS_WITH_DEFAULTS(wifi, ssid, channel)
 *
 * reloco::array<std::byte, 128> work;                              // room for the largest of them
 * wifi w;                                                          // with its defaults
 * (void)reloco::load_setting(store, "wifi", w, work, alloc);       // result<bool>: false if it was never saved
 * w.channel = 6;
 * (void)reloco::save_setting(store, "wifi", w, work, alloc);       // writes nothing if nothing changed
 * @endcode
 *
 * With `RELOCO_JSON_FIELDS_WITH_DEFAULTS`, a program can add members later: the ones that an older version did not save
 * keep the values they had. It should not change what a name means; use another name. Members with strings and vectors
 * allocate from `alloc`, others allocate nothing.
 *
 * Names can form groups, such as "net.wifi" and "net.mqtt": `for_each_setting(store, "net.", f)`.
 */

#include "allocator.hpp"
#include "convert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "flash_store.hpp"
#include "json_serialize.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief Saves @p value under @p name. `capacity_exceeded` if @p work is too small for it; else as `put`. */
template <typename Flash, typename T>
[[nodiscard]] result<void> save_setting(flash_store<Flash> &store, string_view name, const T &value,
                                        span<std::byte> work, allocator_ref alloc) noexcept {
  const auto size = write_cbor(value, work, alloc);
  if (!size) {
    return reloco::unexpected(size.error());
  }
  return store.put(name, work.first(*size));
}

/**
 * @brief Reads what was saved under @p name into @p value; whether there was anything. If not, @p value stays as it is.
 * After an error, which says that something else was saved there, @p value may have changed in part.
 */
template <typename Flash, typename T>
[[nodiscard]] result<bool> load_setting(flash_store<Flash> &store, string_view name, T &value, span<std::byte> work,
                                        allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(value)) noexcept {
  static_assert(!is_borrowing<T>::value, "load_setting: this type would refer to the working memory");
  const auto size = store.get(name, work);
  if (!size) {
    return size.error() == error::not_found ? result<bool>(false) : reloco::unexpected(size.error());
  }
  if (auto r = read_cbor(span<const std::byte>(work.first(*size)), value, alloc); !r) {
    return reloco::unexpected(r.error());
  }
  return true;
}

/** @brief Calls @p f(string_view name, std::size_t size) for each value whose name begins with @p group. */
template <typename Flash, typename F>
[[nodiscard]] result<void> for_each_setting(flash_store<Flash> &store, string_view group, F &&f) noexcept {
  return store.for_each([&group, &f](string_view name, std::size_t size) noexcept {
    if (name.starts_with(group)) {
      f(name, size);
    }
  });
}

} // namespace reloco
