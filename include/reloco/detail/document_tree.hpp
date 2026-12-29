// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file document_tree.hpp
 * @brief What `toml.hpp` and `yaml.hpp` make of a text: values in a tree, and a reader that gives them as
 * `data_event`s.
 */

#include "../data_event.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../json.hpp"
#include "../lifetime.hpp"
#include "../mem.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../utf.hpp"
#include "../vector.hpp"
#include "../xxhash.hpp"
#include "compat.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief Where in a text an error is: both count from 1, the column in bytes. */
struct text_location {
  std::size_t line{0};
  std::size_t column{0};
};

namespace detail {

/** @brief Text of a document: in the source, or in the pool of decoded strings. */
struct document_text {
  std::uint32_t at{0};
  std::uint32_t size{0};
  bool pooled{false};
};

/** @brief How a table or array came to be, which decides what may still be added to it. */
enum class document_origin : std::uint8_t {
  implied, ///< A table named only on the way to another in a header.
  header,  ///< `[table]`, or an element of `[[array]]`.
  dotted,  ///< A table made by a dotted key.
  closed,  ///< `{...}` or `[...]`: complete as written.
  tables,  ///< The array of `[[array]]`.
};

/** @brief One value of a document. Links are indices; 0, the root, stands for none. */
struct document_node {
  data_kind kind{data_kind::begin_object};
  document_origin origin{document_origin::implied};
  bool open{false}; ///< Being read, in brackets.
  std::uint8_t depth{0};
  std::uint32_t parent{0};
  std::uint32_t first{0};
  std::uint32_t last{0};
  std::uint32_t next{0};
  std::uint32_t same_slot{0}; ///< The next node in the same slot of the key index.
  std::uint32_t hash{0};
  document_text key{};
  document_text text{};
  std::uint64_t value{0};
};

} // namespace detail

/** @brief Gives the content of a `toml_document` or `yaml_document` as `data_event`s, as `json_reader` does. See
 * `read_data`. */
class RELOCO_POINTER document_reader {
public:
  /** @brief The next event; `data_kind::end` after the last. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API result<data_event> next() noexcept;
  /** @brief Reads through the end of the innermost open array or table (nothing when none is open). */
  [[nodiscard]] RELOCO_API result<void> skip() noexcept;
  /** @brief Copies the string of a `text` event @p e into @p out. */
  [[nodiscard]] static RELOCO_API result<std::size_t> decode_string(const data_event &e, span<char> out) noexcept;
  /** @brief The value whose first event @p first was just read. */
  [[nodiscard]] result<json> read_json_value(const data_event &first,
                                             allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    return read_json_value_with(first, alloc, detail::json_default_float_parser);
  }
  [[nodiscard]] RELOCO_API result<json> read_json_value_with(const data_event &first,
                                                             allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                             detail::json_float_parser parse_float) noexcept;

private:
  friend class toml_document;
  friend class yaml_document;
  enum class state : std::uint8_t { start, inside, done };

  document_reader(span<const detail::document_node> nodes RELOCO_LIFETIMEBOUND, string_view source RELOCO_LIFETIMEBOUND,
                  string_view pool RELOCO_LIFETIMEBOUND) noexcept
      : nodes_(nodes), source_(source), pool_(pool) {}
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API data_event
      value_event(const detail::document_node &n) const noexcept;
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API data_event
      text_event(data_kind kind, const detail::document_text &t) const noexcept;

  span<const detail::document_node> nodes_;
  string_view source_ RELOCO_LT(input);
  string_view pool_ RELOCO_LT(input);
  std::uint32_t in_{0}; ///< The innermost open container.
  std::uint32_t at_{0}; ///< The value to give next; 0 at the end of the container.
  state state_{state::start};
  bool key_given_{false};
};

namespace detail {
/** @brief A reader for `read_toml` or `read_yaml`, whose result may view the text but not @p doc, which it outlives. */
template <typename Document> [[nodiscard]] document_reader reader_of_text(const Document &doc) noexcept {
  RELOCO_UNSAFE("the caller uses the reader while doc lives; a value keeps views only of strings that are not encoded, "
                "and the reader gives every string that is in the document, not in the text, as encoded") {
    return unsafe_unbound(doc.reader());
  }
}
} // namespace detail

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "document_tree.ipp"
#endif

} // namespace reloco
