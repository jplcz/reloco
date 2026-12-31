// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file qpack.hpp
 * @brief The headers of HTTP/3 as bytes (QPACK, RFC 9204). Most programs want `http3.hpp`, which uses this.
 *
 * @code
 * auto size = reloco::qpack::encode(first, rest, room);                  // result<size_t>
 * auto headers = reloco::qpack::decode(block, text.as_span(), list.as_span());      // result<http::header_list>
 * @endcode
 *
 * Text has a Huffman code, and what is in the table of the standard is sent as a number. These two functions remember
 * nothing of what was sent before, so no request waits for the headers of another, and nothing can be guessed from the
 * size of what is sent.
 *
 * With an `encoder` and a `decoder` for each connection, what was sent before is a number, too. What is new to the
 * table goes over streams of their own; `encoder` uses it only once the other side has said that it came, so still
 * nothing waits. Secrets never get into the table: `authorization`, `cookie`, `set-cookie` and `proxy-authorization`.
 */

#include "byte_cursor.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hpack.hpp"
#include "http.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {
namespace qpack {

/** @brief How large headers are by HTTP/3's own count (RFC 9114, 4.2.2); `encode` never makes more bytes than that, and
 * 2. */
[[nodiscard]] RELOCO_API std::size_t section_size(span<const http::header> list) noexcept;

/** @brief Writes @p first, then @p rest, names in small letters: how many bytes. `capacity_exceeded` without room. */
[[nodiscard]] RELOCO_API result<std::size_t> encode(span<const http::header> first, span<const http::header> rest,
                                                    span<std::byte> to) noexcept;

/** @brief Reads one block. The text of the headers is in @p text or constant, and good as long as that. `bad_message`,
 * or `capacity_exceeded` if there is no room. */
[[nodiscard]] RELOCO_API result<http::header_list> decode(span<const std::byte> block,
                                                          span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                          span<http::header> list RELOCO_LIFETIMEBOUND) noexcept;

/** @brief What both sides remember. The entries are counted from the first one that ever was, which is number 0. */
class RELOCO_POINTER table {
public:
  static constexpr std::size_t overhead = 32; ///< So much counts an entry besides its text.
  static constexpr std::size_t largest = 0xFFFF;

  /** @brief At first nothing may be remembered: see `set_limit`. */
  explicit table(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept
      : room_(room.first(room.size() < largest ? room.size() : largest)) {}

  [[nodiscard]] std::size_t capacity() const noexcept { return room_.size(); }
  [[nodiscard]] std::size_t limit() const noexcept { return limit_; }
  /** @brief How many entries there ever were. */
  [[nodiscard]] std::uint64_t inserted() const noexcept { return oldest_ + count_; }
  /** @brief The number of the first one that is still there. */
  [[nodiscard]] std::uint64_t oldest() const noexcept { return oldest_; }

  /** @brief Forgets the oldest until the others have room. */
  RELOCO_API void set_limit(std::size_t limit) noexcept;
  /** @brief Whether a header can be added if those from @p keep on have to stay. */
  [[nodiscard]] RELOCO_API bool has_room(const http::header &h, std::uint64_t keep) const noexcept;
  /** @brief Remembers a header, which may not be one of this table. False if it is too large. */
  [[nodiscard]] RELOCO_API bool add(const http::header &h) noexcept;
  [[nodiscard]] RELOCO_API optional<http::header> find(std::uint64_t number) const noexcept RELOCO_LIFETIMEBOUND;

  struct match {
    optional<std::uint64_t> name{};  ///< The newest one with this name.
    optional<std::uint64_t> whole{}; ///< And with this value.
  };
  /** @brief Looks among those below @p before. */
  [[nodiscard]] RELOCO_API match look_up(const http::header &h, std::uint64_t before) const noexcept;

private:
  // The lengths of the name and of the value, both, and the length of both together, in two bytes each: so one gets
  // from one to the next in both directions. That is less than `overhead`, so there is always room for what may be
  // there.
  static constexpr std::size_t head = 4;
  static constexpr std::size_t around = 6;

  [[nodiscard]] RELOCO_API std::size_t number_at(std::size_t at) const noexcept;
  [[nodiscard]] RELOCO_API http::header at(std::size_t begin) const noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API void make_room(std::size_t size) noexcept;

  span<std::byte> room_;
  std::size_t limit_{0};
  std::size_t begin_{0};
  std::size_t end_{0};
  std::size_t size_{0}; // as the standard counts
  std::uint64_t oldest_{0};
  std::uint64_t count_{0};
};

/** @brief Reads the headers that come over a connection. */
class RELOCO_POINTER decoder {
public:
  /** @brief The other side may use all of @p room, up to 64 KiB, once it was told so: `capacity`. */
  explicit decoder(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : table_(room) {}
  [[nodiscard]] std::size_t capacity() const noexcept { return table_.capacity(); }

  /** @brief Reads one line of the stream of the other encoder: how many bytes; 0 if it is not all there. @p scratch
   * should be as large as the table. */
  [[nodiscard]] RELOCO_API result<std::size_t> hear(span<const std::byte> in, span<char> scratch) noexcept;
  /** @brief Whether all that a block needs has come; if not, try again after `hear`. */
  [[nodiscard]] RELOCO_API result<bool> can_decode(span<const std::byte> block) const noexcept;
  /** @brief Reads such a block, as `qpack::decode`. */
  [[nodiscard]] RELOCO_API result<http::header_list> decode(span<const std::byte> block,
                                                            span<char> text RELOCO_LIFETIME_CAPTURE_BY(list),
                                                            span<http::header> list RELOCO_LIFETIMEBOUND) noexcept;

  // What the other encoder has to hear, on a stream for that.

  /** @brief Of a stream whose block was decoded, if @p block used the table: how many bytes, 10 at most. */
  [[nodiscard]] RELOCO_API std::size_t acknowledge(std::uint64_t stream, span<const std::byte> block,
                                                   span<std::byte> to) noexcept;
  /** @brief Of a stream that is not read to its end. */
  [[nodiscard]] RELOCO_API std::size_t give_up(std::uint64_t stream, span<std::byte> to) const noexcept;
  /** @brief That entries have come, if that was not said yet. */
  [[nodiscard]] RELOCO_API std::size_t report(span<std::byte> to) noexcept;

private:
  table table_;
  std::uint64_t told_{0};
};

/** @brief A block that uses the table and was not acknowledged. */
struct section {
  std::uint64_t stream{0};
  std::uint64_t needs{0}; // so many entries
  std::uint64_t first{0}; // the oldest one that it uses
};

/** @brief Writes the headers that go over a connection. */
class RELOCO_POINTER encoder {
public:
  /** @brief @p sections: as many blocks may be on their way and use the table. */
  encoder(span<std::byte> room RELOCO_LIFETIMEBOUND, span<section> sections RELOCO_LIFETIMEBOUND) noexcept
      : table_(room), sections_(sections) {}

  /** @brief How much the other side remembers, by its settings; once. */
  RELOCO_API void set_limit(std::uint64_t theirs) noexcept;

  struct encoded {
    std::size_t size{0};
    std::uint64_t needs{0};
    std::uint64_t first{0};
  };
  /** @brief As `qpack::encode`; up to 8 bytes more than `section_size`. What is new to the table goes to @p lines, as
   * far as there is room: send that on the stream of this encoder in any case. */
  [[nodiscard]] RELOCO_API result<encoded> encode(span<const http::header> first, span<const http::header> rest,
                                                  span<std::byte> to, byte_writer &lines) noexcept;
  /** @brief That block is sent on a stream, before any other is encoded. */
  RELOCO_API void sent(std::uint64_t stream, const encoded &block) noexcept;
  /** @brief Reads one line of the stream of the other decoder: how many bytes; 0 if it is not all there. */
  [[nodiscard]] RELOCO_API result<std::size_t> hear(span<const std::byte> in) noexcept;

private:
  /** @brief Those from here on are used by what is on its way, or may not have come. */
  [[nodiscard]] RELOCO_API std::uint64_t in_use(const encoded &now) const noexcept;
  RELOCO_API void add(const http::header &h, const encoded &now, byte_writer &lines) noexcept;
  [[nodiscard]] RELOCO_API result<void> encode_one(byte_writer &w, const http::header &h, encoded &now,
                                                   byte_writer &lines) noexcept;
  RELOCO_API void remove(std::size_t at) noexcept;

  table table_;
  span<section> sections_;
  std::size_t open_{0};    // sections
  std::uint64_t known_{0}; // so many entries have come
  std::uint64_t most_{0};  // entries that may be there at once
  bool limit_due_{false};
};

} // namespace qpack

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "qpack.ipp"
#endif

} // namespace reloco
