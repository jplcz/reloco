// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file toml.hpp
 * @brief Reads TOML 1.1 configuration files (and so TOML 1.0) into a `json` value, or straight into your own types, and
 * writes them.
 *
 * @code
 * struct settings {
 *   reloco::string name;
 *   std::uint16_t port = 80;
 * };
 * RELOCO_JSON_FIELDS_WITH_DEFAULTS(settings, name, port)
 *
 * settings s;
 * auto ok = reloco::read_toml("name = 'web'\nport = 8080\n", s, alloc);   // the types json_serialize.hpp describes
 *
 * reloco::toml_location where;                                           // for a message to whoever wrote the file
 * auto doc = reloco::toml_document::parse(text, alloc, where);
 * if (!doc)
 *   log("line %zu, column %zu: %s", where.line, where.column, reloco::error_name(doc.error()));
 * auto config = doc->to_json(alloc);
 *
 * reloco::string text(alloc);
 * auto saved = reloco::write_toml(s, text, alloc);                       // for people to read, and TOML 1.0
 * @endcode
 *
 * - Tables become objects, in the order in which they first appear. Dates and times become strings, as they are
 *   written.
 * - Integers have 64 bits. As for JSON, other numbers need `RELOCO_ENABLE_FLOAT`, except where they are read into a
 *   `fixed_point`.
 * - Reading into a type that holds a `string_view` views the text; a string with escapes, or one over several lines
 *   with a line break to drop, is then `error::unsupported_operation`.
 *
 * Errors: `error::bad_message` for text that is not TOML, `error::already_exists` for a key or table defined twice,
 * `error::out_of_range` for an integer over 64 bits, `error::capacity_exceeded` for nesting deeper than
 * `data_max_depth` or a text of 4 GiB. Nothing recurses. Memory comes only from the allocator given.
 *
 * `write_toml` writes a type or a `json` object as TOML 1.0: simple values first, then `[tables]` and `[[arrays of
 * tables]]`, in their order. Arrays with anything but tables in them go on one line.
 *
 * - TOML has no null: an entry that is null, such as an empty `optional`, is left out. In an array it is
 *   `error::unsupported_operation`.
 * - Bytes become base64url text, as in JSON. Dates that were read come back as strings.
 * - Comments and layout of a file that was read are not kept.
 * - Integers over 2^63 - 1 are written, and read by reloco, but other programs may refuse them.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "base64.hpp"
#include "data_event.hpp"
#include "default_allocator.hpp"
#include "detail/document_tree.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json.hpp"
#include "json_serialize.hpp"
#include "lifetime.hpp"
#include "mem.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "utf.hpp"
#include "vector.hpp"
#include "xxhash.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

using toml_location = text_location;
using toml_reader = document_reader;

namespace detail {
class toml_parser;
}

/** @brief A TOML text that was read and checked. It views the text, which must outlive it. */
class RELOCO_OWNER toml_document {
public:
  [[nodiscard]] static result<toml_document>
  parse(string_view text RELOCO_LIFETIMEBOUND,
        allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    toml_location where;
    return parse(text, alloc, where);
  }
  /** @brief Also sets @p where to the place of an error. */
  [[nodiscard]] static RELOCO_API result<toml_document>
  parse(string_view text RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND, toml_location &where) noexcept;

  /** @brief A reader at the start of the document. */
  [[nodiscard]] toml_reader reader() const & noexcept RELOCO_LIFETIMEBOUND {
    return toml_reader(span<const detail::document_node>(nodes_), text_, pool_.view());
  }
  toml_reader reader() const && = delete;

  /** @brief The document as an object. */
  [[nodiscard]] result<json> to_json(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept {
    toml_reader r = reader();
    auto first = r.next();
    if (!first) {
      return reloco::unexpected(first.error());
    }
    return r.read_json_value(*first, alloc);
  }

private:
  friend class detail::toml_parser;
  toml_document(string_view text RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : text_(text), nodes_(alloc), pool_(alloc) {}

  string_view text_;
  vector<detail::document_node> nodes_;
  string pool_;
};

/** @brief The TOML document @p text as an object. */
[[nodiscard]] inline result<json> parse_toml(string_view text,
                                             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
  auto doc = toml_document::parse(text, alloc);
  if (!doc) {
    return reloco::unexpected(doc.error());
  }
  return doc->to_json(alloc);
}

/** @brief Reads the TOML document @p text into @p v, a type `json_serialize.hpp` can convert. */
template <typename T>
[[nodiscard]] result<void> read_toml(string_view text, T &v, allocator_ref alloc = default_allocator()) noexcept {
  auto doc = toml_document::parse(text, alloc);
  if (!doc) {
    return reloco::unexpected(doc.error());
  }
  toml_reader r = detail::reader_of_text(*doc);
  return read_data(r, v, alloc);
}
/** @brief `read_toml`, setting @p where to the place of a value that does not fit @p v, as a JSON Pointer. It stays
 * empty for an error in the text: use `toml_document` for its line. */
template <typename T>
[[nodiscard]] result<void> read_toml(string_view text, T &v, data_path &where,
                                     allocator_ref alloc = default_allocator()) noexcept {
  where.clear();
  auto doc = toml_document::parse(text, alloc);
  if (!doc) {
    return reloco::unexpected(doc.error());
  }
  toml_reader r = detail::reader_of_text(*doc);
  return read_data(r, v, where, alloc);
}

namespace detail {
[[nodiscard]] RELOCO_API result<void> write_toml_document(const json &root, data_sink out,
                                                          json_float_formatter format_float) noexcept;

template <typename T> [[nodiscard]] result<void> write_toml_to(const T &v, data_sink out, allocator_ref work) noexcept {
  if constexpr (std::is_same_v<T, json>) {
    return write_toml_document(v, out, json_default_float_formatter);
  } else {
    const auto tree = json::try_from(v, work);
    if (!tree) {
      return reloco::unexpected(tree.error());
    }
    return write_toml_document(*tree, out, json_default_float_formatter);
  }
}
} // namespace detail

/**
 * @brief Appends @p v, a `json` object or a type `json_serialize.hpp` can convert to one, to @p out as a TOML document.
 * `invalid_argument` if it is not an object, or has text that is not UTF-8. For a type, @p work holds a `json` of it
 * meanwhile.
 */
template <typename T>
[[nodiscard]] result<void> write_toml(const T &v, string &out, allocator_ref work = default_allocator()) noexcept {
  string_sink sink(out);
  return detail::write_toml_to(v, sink, work);
}
/** @brief Writes it into @p out; its length, or `capacity_exceeded`. */
template <typename T>
[[nodiscard]] result<std::size_t> write_toml(const T &v, span<char> out,
                                             allocator_ref work = default_allocator()) noexcept {
  buffer_sink sink(out.as_writable_bytes());
  if (auto r = detail::write_toml_to(v, sink, work); !r) {
    return reloco::unexpected(r.error());
  }
  return sink.size();
}

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "toml.ipp"
#endif

} // namespace reloco
