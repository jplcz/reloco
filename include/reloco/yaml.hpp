// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file yaml.hpp
 * @brief Reads YAML 1.2 files into a `json` value, or straight into your own types.
 *
 * @code
 * struct settings {
 *   reloco::string name;
 *   std::uint16_t port = 80;
 * };
 * RELOCO_JSON_FIELDS_WITH_DEFAULTS(settings, name, port)
 *
 * settings s;
 * auto ok = reloco::read_yaml("name: web\nport: 8080\n", s, alloc);      // the types json_serialize.hpp describes
 *
 * reloco::text_location where;                                           // for a message to whoever wrote the file
 * for (reloco::string_view rest = text; !rest.empty();) {                // several documents in one file
 *   auto doc = reloco::yaml_document::parse(rest, alloc, where);
 *   if (!doc) return ...;
 *   use(doc->to_json(alloc));
 *   rest = doc->rest();
 * }
 * @endcode
 *
 * - There are mappings and sequences by indentation and in brackets, all kinds of strings, anchors and aliases, and the
 *   tags of the core schema (`!!str` and so on). What stands for null, a boolean or a number is as in YAML 1.2: `yes`,
 *   `on` and dates are strings, and `010` is ten.
 * - `unsupported_operation`: keys that are not plain or quoted strings (`? key`, `[a]: b`, `*a : b`, or with an anchor
 *   or a tag), `<<` to merge mappings, pairs in a sequence in brackets (`[a: b]`), and other tags.
 * - Integers have 64 bits. As for JSON, other numbers need `RELOCO_ENABLE_FLOAT`, except where they are read into a
 *   `fixed_point`.
 * - An alias becomes a copy. A file that grows a lot by them is `capacity_exceeded`, so that a small one cannot take
 *   all of the memory.
 * - Reading into a type that holds a `string_view` views the text; a string with escapes or line breaks is then
 *   `unsupported_operation`.
 *
 * Other errors: `bad_message` for text that is not YAML, `already_exists` for a key that is there twice, `out_of_range`
 * for an integer over 64 bits, `not_found` for an alias without an anchor, `capacity_exceeded` for nesting deeper than
 * `data_max_depth` or a text of 4 GiB. Nothing recurses. Memory comes only from the allocator given.
 */

#include "data_event.hpp"
#include "default_allocator.hpp"
#include "detail/document_tree.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "json.hpp"
#include "json_serialize.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "utf.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

using yaml_reader = document_reader;

namespace detail {
class yaml_parser;
}

/** @brief The first document of a YAML text, read and checked. It views the text, which must outlive it. */
class RELOCO_OWNER yaml_document {
public:
  [[nodiscard]] static result<yaml_document>
  parse(string_view text RELOCO_LIFETIMEBOUND,
        allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    text_location where;
    return parse(text, alloc, where);
  }
  /** @brief Also sets @p where to the place of an error. */
  [[nodiscard]] static RELOCO_API result<yaml_document>
  parse(string_view text RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND, text_location &where) noexcept;

  /** @brief The text after this document: empty, or the next one. */
  [[nodiscard]] string_view rest() const noexcept { return text_.substr(end_); }

  /** @brief A reader at the start of the document. */
  [[nodiscard]] yaml_reader reader() const & noexcept RELOCO_LIFETIMEBOUND {
    return yaml_reader(span<const detail::document_node>(nodes_), text_, pool_.view());
  }
  yaml_reader reader() const && = delete;

  /** @brief The document as a value of any kind; null if it is empty. */
  [[nodiscard]] result<json> to_json(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) const noexcept {
    yaml_reader r = reader();
    auto first = r.next();
    if (!first) {
      return reloco::unexpected(first.error());
    }
    return r.read_json_value(*first, alloc);
  }

private:
  friend class detail::yaml_parser;
  yaml_document(string_view text RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : text_(text), nodes_(alloc), pool_(alloc) {}

  string_view text_;
  vector<detail::document_node> nodes_;
  string pool_;
  std::size_t end_{0};
};

namespace detail {
/** @brief `unsupported_operation` if the text has more than one document. */
[[nodiscard]] inline result<yaml_document> only_yaml_document(string_view text RELOCO_LIFETIMEBOUND,
                                                              allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  auto doc = yaml_document::parse(text, alloc);
  if (doc && !doc->rest().empty()) {
    return reloco::unexpected(error::unsupported_operation);
  }
  return doc;
}
} // namespace detail

/** @brief The YAML document @p text, the only one in there, as a value. */
[[nodiscard]] inline result<json> parse_yaml(string_view text,
                                             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
  auto doc = detail::only_yaml_document(text, alloc);
  if (!doc) {
    return reloco::unexpected(doc.error());
  }
  return doc->to_json(alloc);
}

/** @brief Reads the YAML document @p text, the only one in there, into @p v, a type `json_serialize.hpp` can convert.
 */
template <typename T>
[[nodiscard]] result<void> read_yaml(string_view text, T &v, allocator_ref alloc = default_allocator()) noexcept {
  auto doc = detail::only_yaml_document(text, alloc);
  if (!doc) {
    return reloco::unexpected(doc.error());
  }
  yaml_reader r = detail::reader_of_text(*doc);
  return read_data(r, v, alloc);
}
/** @brief `read_yaml`, setting @p where to the place of a value that does not fit @p v, as a JSON Pointer. It stays
 * empty for an error in the text: use `yaml_document` for its line. */
template <typename T>
[[nodiscard]] result<void> read_yaml(string_view text, T &v, data_path &where,
                                     allocator_ref alloc = default_allocator()) noexcept {
  where.clear();
  auto doc = detail::only_yaml_document(text, alloc);
  if (!doc) {
    return reloco::unexpected(doc.error());
  }
  yaml_reader r = detail::reader_of_text(*doc);
  return read_data(r, v, where, alloc);
}

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "yaml.ipp"
#endif

} // namespace reloco
