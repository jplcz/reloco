// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file hpack.hpp
 * @brief The headers of HTTP/2 as bytes (HPACK, RFC 7541). Most programs want `http2.hpp`, which uses this.
 *
 * Headers that were sent before are remembered by both sides and sent as a number, and text has a Huffman code. There
 * is no allocation: what is remembered lies in memory of yours, and so does what is read.
 *
 * @code
 * reloco::array<std::byte, 8192> room;                                  // twice what the table may hold is best
 * reloco::hpack::decoder in(room.as_span());                            // one for all blocks of a connection
 * reloco::array<char, 8192> text;
 * reloco::array<reloco::http::header, 64> list;
 * auto headers = in.decode(block, text.as_span(), list.as_span());      // result<http::header_list>
 * @endcode
 *
 * - A block that cannot be decoded, also for lack of room, ends the connection: the table is not that of the other side
 *   any more.
 * - The encoder never lets secrets into a table, where their length could be guessed: `authorization`, `cookie`,
 *   `set-cookie` and `proxy-authorization` are sent as they are.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "http.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {
namespace hpack {

/** @brief What both sides begin with, in bytes as HPACK counts them: 32 for a header besides its text. */
inline constexpr std::size_t default_table = 4096;

/** @brief How many bytes the Huffman code of @p text has. */
[[nodiscard]] RELOCO_API std::size_t huffman_size(string_view text) noexcept;
/** @brief Writes that code. */
[[nodiscard]] RELOCO_API result<void> huffman_encode(string_view text, byte_writer &to) noexcept;
/** @brief Reads it into @p out: how long the text is. `bad_message`, or `capacity_exceeded` if it has no room. */
[[nodiscard]] RELOCO_API result<std::size_t> huffman_decode(span<const std::byte> code, span<char> out) noexcept;

/** @brief The headers that both sides remember; the newest is the first. For `decoder` and `encoder`. */
class RELOCO_POINTER table {
public:
  explicit table(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept
      : room_(room), limit_(std::min(room.size(), default_table)) {}

  [[nodiscard]] std::size_t capacity() const noexcept { return room_.size(); }
  [[nodiscard]] std::size_t limit() const noexcept { return limit_; }
  /** @brief Forgets the oldest until the others have room. */
  RELOCO_API void set_limit(std::size_t limit) noexcept;
  /** @brief The header with this number, counted from the static ones on, which have 1 to 61. */
  [[nodiscard]] RELOCO_API optional<http::header> find(std::uint64_t number) const noexcept RELOCO_LIFETIMEBOUND;
  /** @brief Remembers a header; it may not be one of this table. One that is too large only empties the table. */
  RELOCO_API void add(const http::header &h) noexcept;

  struct match {
    std::uint32_t number{0}; ///< 0: there is none.
    bool whole{false};       ///< The value, too.
  };
  [[nodiscard]] RELOCO_API match look_up(const http::header &h) const noexcept;

private:
  static constexpr std::size_t tail = 4; // after the text of each: the length of its name and that of its value

  [[nodiscard]] RELOCO_API http::header last_before(std::size_t end) const noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API void make_room(std::size_t size) noexcept;

  span<std::byte> room_;
  std::size_t limit_;
  std::size_t begin_{0}; // the oldest
  std::size_t end_{0};
  std::size_t count_{0};
  std::size_t size_{0}; // as HPACK counts
};

/** @brief Reads the headers of one direction of a connection. */
class RELOCO_POINTER decoder {
public:
  /** @brief The other side may use up to 4096 bytes from the beginning, unless a setting says less: a @p room for
   * less is only good after such a setting was agreed on. */
  explicit decoder(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : table_(room), allowed_(table_.limit()) {}

  /** @brief Reads one block. The text of the headers is in @p text or constant, and good as long as that. */
  [[nodiscard]] RELOCO_API result<http::header_list> decode(span<const std::byte> block,
                                                            span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                            span<http::header> list RELOCO_LIFETIMEBOUND) noexcept;

private:
  /** @brief How many headers there are. */
  [[nodiscard]] RELOCO_API result<std::size_t> read_all(span<const std::byte> block,
                                                        span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                        span<http::header> list) noexcept;
  table table_;
  std::size_t allowed_;
};

/** @brief Writes the headers of one direction of a connection. */
class RELOCO_POINTER encoder {
public:
  explicit encoder(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : table_(room) { note_limit(table_.limit()); }

  /** @brief How much the other side remembers, by its settings. The next block tells it how much of that is used. */
  void set_limit(std::size_t theirs) noexcept { note_limit(std::min(theirs, table_.capacity())); }
  /** @brief Before the first header of each block. */
  [[nodiscard]] RELOCO_API result<void> begin(byte_writer &to) noexcept;
  /** @brief Writes a header; the name in small letters. If that fails the block is of no use, and the connection
   * neither: ask `most` first. */
  [[nodiscard]] RELOCO_API result<void> add(byte_writer &to, const http::header &h) noexcept;
  /** @brief A header has no more bytes than this. */
  [[nodiscard]] static constexpr std::size_t most(const http::header &h) noexcept {
    return h.name.size() + h.value.size() + 12;
  }
  static constexpr std::size_t most_to_begin = 12;

private:
  void note_limit(std::size_t limit) noexcept {
    if (limit != table_.limit() || limit != told_) {
      lowest_ = std::min({lowest_, limit, table_.limit()});
      table_.set_limit(limit);
      changed_ = true;
    }
  }
  table table_;
  std::size_t told_{default_table};
  std::size_t lowest_{default_table};
  bool changed_{false};
};

} // namespace hpack

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "hpack.ipp"
#endif

} // namespace reloco
