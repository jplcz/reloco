// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tar.hpp
 * @brief Reads and writes tar archives, without allocating.
 *
 * @code
 * reloco::array<char, 256> room;                                 // for names that are in two pieces
 * reloco::tar_reader r(archive, room);
 * for (;;) {
 *   auto entry = r.next();                                       // result<optional<tar_entry>>
 *   if (!entry) return entry.error();
 *   if (!*entry) break;                                          // that was all
 *   if ((*entry)->type == reloco::tar_type::file && reloco::is_safe_archive_name((*entry)->name))
 *     save((*entry)->name, (*entry)->data);
 * }
 *
 * reloco::tar_writer w(sink);                                    // a function that gets the bytes, or a buffer_sink
 * auto ok = w.add({"etc/motd"}, text);                           // or begin(), and write() for each piece
 * auto end = w.finish();
 * @endcode
 *
 * - Read are the old format, that of POSIX (ustar and pax) and that of GNU, with long names in all of them. Sparse
 * files are `unsupported_operation`.
 * - Written is ustar, and pax for a name that is too long for that. Everything understands it.
 * - The archive has to be in memory, or mapped (`memory_map.hpp`). Of one that comes in pieces, read each header with
 *   `read_tar_header`; the data follows it, and zeros up to a multiple of 512 bytes. Compressed ones have to be
 *   unpacked first (`inflate.hpp`, `zstd.hpp`, `xz.hpp`).
 * - A name from an archive may be `../../etc/passwd`. Do not use it before `is_safe_archive_name` has seen it.
 */

#include "archive_name.hpp"
#include "array.hpp"
#include "data_event.hpp"
#include "detail/assert.hpp"
#include "detail/text_out.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

inline constexpr std::size_t tar_block_size = 512;

enum class tar_type : std::uint8_t {
  file,
  hard_link,
  symbolic_link,
  character_device,
  block_device,
  directory,
  fifo,
  other, ///< Something this does not know. The data is there.
};

struct RELOCO_POINTER tar_entry {
  string_view name{};
  tar_type type{tar_type::file};
  std::uint32_t mode{0644};
  string_view link{}; ///< Where a link leads.
  std::uint32_t user{0};
  std::uint32_t group{0};
  std::int64_t modified{0}; ///< Seconds since 1970.
  std::uint64_t size{0};    ///< Of the data. A writer needs it only for `begin`.
  span<const std::byte> data{};
};

namespace detail::tar {

inline constexpr array<char, 8> type_letters{{'0', '1', '2', '3', '4', '5', '6', '\0'}};

/** @brief The text of a field, up to the first NUL. */
[[nodiscard]] inline string_view text(span<const std::byte> field RELOCO_LIFETIMEBOUND) noexcept {
  std::size_t n = 0;
  while (n < field.size() && field[n] != std::byte{0}) {
    ++n;
  }
  return string_view::from_bytes(field.first(n));
}
/** @brief Octal digits, or GNU's binary form for what is larger. */
[[nodiscard]] inline result<std::uint64_t> number(span<const std::byte> field) noexcept {
  std::uint64_t v = 0;
  const auto first = std::to_integer<unsigned>(field[0]);
  if (first >= 0x80) {
    v = first & 0x7FU; // negative ones begin with 0xFF, and are too large for all we read
    for (const std::byte b : field.subspan(1)) {
      if (v >> 55U != 0) {
        return reloco::unexpected(error::bad_message);
      }
      v = v << 8U | std::to_integer<std::uint64_t>(b);
    }
    return v;
  }
  bool ended = false;
  bool begun = false;
  for (const std::byte b : field) {
    const auto c = std::to_integer<unsigned>(b);
    if (c >= '0' && c <= '7' && !ended && v >> 60U == 0) {
      v = v << 3U | (c - '0');
      begun = true;
    } else if (c == ' ' || c == 0) {
      ended = begun;
    } else {
      return reloco::unexpected(error::bad_message);
    }
  }
  return v;
}
/** @brief Of a header, whose own field counts as spaces. */
[[nodiscard]] constexpr std::uint32_t checksum(span<const std::byte> header) noexcept {
  std::uint32_t sum = 8 * std::uint32_t{' '};
  for (std::size_t i = 0; i < tar_block_size; ++i) {
    sum += i >= 148 && i < 156 ? 0U : std::to_integer<std::uint32_t>(header[i]);
  }
  return sum;
}
constexpr void put_number(span<std::byte> field, std::uint64_t v) noexcept {
  const std::size_t digits = field.size() - 1; // and a NUL
  if (digits < 21 && v >> (3 * digits) != 0) {
    for (std::size_t i = field.size(); i-- != 0; v >>= 8U) {
      field[i] = static_cast<std::byte>(v & 0xFFU);
    }
    field[0] |= std::byte{0x80};
    return;
  }
  for (std::size_t i = digits; i-- != 0; v >>= 3U) {
    field[i] = static_cast<std::byte>('0' + (v & 7U));
  }
}
constexpr void put_text(span<std::byte> field, string_view text) noexcept {
  for (std::size_t i = 0; i < text.size() && i < field.size(); ++i) {
    field[i] = static_cast<std::byte>(text[i]);
  }
}
/** @brief Where to divide a name into a prefix and 100 bytes: at a slash; npos if it cannot be. */
[[nodiscard]] constexpr std::size_t split(string_view name) noexcept {
  for (std::size_t i = std::min(name.size(), std::size_t{156}); i-- != 0;) {
    if (name[i] == '/' && i != 0 && name.size() - i - 1 <= 100 && i + 1 != name.size()) {
      return i;
    }
  }
  return string_view::npos;
}
[[nodiscard]] constexpr std::size_t padding(std::uint64_t size) noexcept {
  return static_cast<std::size_t>((0 - size) % tar_block_size);
}

/** @brief What pax records or GNU's long names say about the next entry. */
struct RELOCO_POINTER extension {
  optional<string_view> name{};
  optional<string_view> link{};
  optional<std::uint64_t> size{};
  optional<std::uint64_t> user{};
  optional<std::uint64_t> group{};
  optional<std::int64_t> modified{};
  bool sparse{false};

  /** @brief Reads `length key=value\n`, again and again. */
  [[nodiscard]] result<void> read(span<const std::byte> records RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    string_view rest = string_view::from_bytes(records);
    while (!rest.empty() && rest[0] != '\0') {
      const std::size_t space = rest.find(' ');
      const auto length = rest.substr(0, std::min(space, rest.size())).try_parse<std::uint32_t>();
      if (!length || *length > rest.size() || *length < saturating_sum(space, 2U) || rest[*length - 1] != '\n') {
        return reloco::unexpected(error::bad_message);
      }
      const string_view record = rest.substr(space).substr(1, *length - space - 2);
      const std::size_t equals = record.find('=');
      if (equals == string_view::npos) {
        return reloco::unexpected(error::bad_message);
      }
      RELOCO_RETURN_IF_ERROR(set(record.substr(0, equals), record.substr(equals + 1)));
      rest = rest.substr(*length);
    }
    return {};
  }

private:
  [[nodiscard]] result<void> set(string_view key, string_view value RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (key == "path") {
      name = value;
    } else if (key == "linkpath") {
      link = value;
    } else if (key == "size") {
      return read_number(value, size);
    } else if (key == "uid") {
      return read_number(value, user);
    } else if (key == "gid") {
      return read_number(value, group);
    } else if (key == "mtime") {
      const auto seconds = value.substr(0, std::min(value.find('.'), value.size())).try_parse<std::int64_t>();
      if (!seconds) {
        return reloco::unexpected(error::bad_message);
      }
      modified = *seconds;
    } else if (key.starts_with("GNU.sparse.")) {
      sparse = true;
    }
    return {};
  }
  [[nodiscard]] static result<void> read_number(string_view value, optional<std::uint64_t> &out) noexcept {
    const auto v = value.try_parse<std::uint64_t>();
    if (!v) {
      return reloco::unexpected(error::bad_message);
    }
    out = *v;
    return {};
  }
};

struct RELOCO_POINTER header {
  tar_entry entry{};
  char letter{'0'};
};
[[nodiscard]] RELOCO_NOINLINE inline result<header> read_header(span<const std::byte> block RELOCO_LIFETIMEBOUND,
                                                                span<char> room RELOCO_LIFETIMEBOUND,
                                                                bool replaced = false) noexcept {
  if (block.size() < tar_block_size) {
    return reloco::unexpected(error::bad_message);
  }
  const auto sum = number(block.subspan(148, 8));
  const auto mode = number(block.subspan(100, 8));
  const auto user = number(block.subspan(108, 8));
  const auto group = number(block.subspan(116, 8));
  const auto size = number(block.subspan(124, 12));
  const auto modified = number(block.subspan(136, 12));
  if (!sum || *sum != checksum(block) || !mode || !size) {
    return reloco::unexpected(error::bad_message);
  }
  header h;
  h.letter = static_cast<char>(block[156]);
  tar_entry &e = h.entry;
  e.name = text(block.first(100));
  e.link = text(block.subspan(157, 100));
  e.mode = static_cast<std::uint32_t>(*mode & 07777U);
  e.user = static_cast<std::uint32_t>(user ? *user : 0); // some programs write nonsense here
  e.group = static_cast<std::uint32_t>(group ? *group : 0);
  e.modified = static_cast<std::int64_t>(modified ? *modified : 0);
  e.size = *size;
  const string_view prefix = text(block.subspan(345, 155));
  if (!replaced && !prefix.empty() && string_view::from_bytes(block.subspan(257, 6)) == string_view("ustar\0", 6)) {
    text_out joined(room);
    joined.put(prefix);
    joined.put("/");
    joined.put(e.name);
    RELOCO_ASSIGN_OR_RETURN(e.name, joined.finish());
  }
  e.type = tar_type::other;
  for (std::size_t i = 0; i < type_letters.size(); ++i) {
    if (h.letter == type_letters[i]) {
      e.type = static_cast<tar_type>(i % 7);
    }
  }
  e.type = h.letter == '7' ? tar_type::file : e.type;
  if (e.type != tar_type::file && e.type != tar_type::other) {
    e.size = 0; // whatever it says, nothing follows
  }
  if (e.type == tar_type::file && e.name.ends_with('/')) {
    e.type = tar_type::directory; // of the old format; if it has data, that does follow
  }
  return h;
}

} // namespace detail::tar

/**
 * @brief Reads the header at the start of @p block, for an archive that comes in pieces: what is in `data` is not
 * there yet. @p room is for a name that is in two pieces, of up to 256 bytes. None for a block of zeros,
 * which is the end. Extensions come as entries of the type `other`, and what they say is lost.
 */
[[nodiscard]] inline result<optional<tar_entry>> read_tar_header(span<const std::byte> block RELOCO_LIFETIMEBOUND,
                                                                 span<char> room RELOCO_LIFETIMEBOUND) noexcept {
  if (block.size() >= tar_block_size && block[0] == std::byte{0} && detail::tar::checksum(block) == 256) {
    return optional<tar_entry>();
  }
  const auto h = detail::tar::read_header(block, room);
  return h ? result<optional<tar_entry>>(optional<tar_entry>(h->entry)) : reloco::unexpected(h.error());
}

/** @brief Goes through the entries of an archive in memory; see the file comment. */
class RELOCO_POINTER tar_reader {
public:
  /** @brief @p room is for names that are in two pieces, of up to 256 bytes. */
  explicit tar_reader(span<const std::byte> archive RELOCO_LIFETIMEBOUND,
                      span<char> room RELOCO_LIFETIMEBOUND = {}) noexcept
      : rest_(archive), room_(room) {}

  /**
   * @brief The next entry, good until the next call; none at the end. `bad_message` if the archive is damaged or ends
   * too early, `capacity_exceeded` if a name does not fit in the room, and `unsupported_operation` for a sparse file.
   */
  [[nodiscard]] result<optional<tar_entry>> next() noexcept RELOCO_LIFETIMEBOUND {
    detail::tar::extension more;
    bool extended = false;
    while (!rest_.empty()) {
      if (rest_.size() >= tar_block_size && rest_[0] == std::byte{0} && detail::tar::checksum(rest_) == 256) {
        rest_ = {};
        break;
      }
      auto h = detail::tar::read_header(rest_, room_, more.name.has_value());
      if (!h) {
        return reloco::unexpected(h.error());
      }
      tar_entry &e = h->entry;
      const bool extension = h->letter == 'x' || h->letter == 'g' || h->letter == 'L' || h->letter == 'K';
      if (!extension && more.size && !(h->letter >= '1' && h->letter <= '6')) {
        e.size = *more.size;
      }
      if (e.size > rest_.size() - tar_block_size) {
        return reloco::unexpected(error::bad_message);
      }
      const auto size = static_cast<std::size_t>(e.size);
      e.data = rest_.subspan(tar_block_size, size);
      const std::size_t whole = size + detail::tar::padding(size);
      rest_ = rest_.subspan(tar_block_size + std::min(whole, rest_.size() - tar_block_size));
      extended = extended || extension;
      if (extension) {
        if (h->letter == 'x') {
          RELOCO_RETURN_IF_ERROR(more.read(e.data));
        } else if (h->letter == 'L') {
          more.name = detail::tar::text(e.data);
        } else if (h->letter == 'K') {
          more.link = detail::tar::text(e.data);
        }
        continue; // 'g' is about all that follow, which never is a name
      }
      if (h->letter == 'S' || more.sparse) {
        return reloco::unexpected(error::unsupported_operation);
      }
      e.name = more.name ? *more.name : e.name;
      e.link = more.link ? *more.link : e.link;
      e.user = more.user ? static_cast<std::uint32_t>(*more.user) : e.user;
      e.group = more.group ? static_cast<std::uint32_t>(*more.group) : e.group;
      e.modified = more.modified ? *more.modified : e.modified;
      return optional<tar_entry>(e);
    }
    return extended ? result<optional<tar_entry>>(reloco::unexpected(error::bad_message)) : optional<tar_entry>();
  }

private:
  span<const std::byte> rest_;
  span<char> room_;
};

/** @brief Writes an archive to a `data_sink`; see the file comment. The first error stays, and `finish` gives it. */
class RELOCO_POINTER tar_writer {
public:
  explicit tar_writer(data_sink sink RELOCO_LIFETIMEBOUND) noexcept : sink_(sink) {}

  /** @brief An entry with all its data; only a file has any. */
  [[nodiscard]] result<void> add(tar_entry entry, span<const std::byte> data = {}) noexcept {
    entry.size = data.size();
    RELOCO_RETURN_IF_ERROR(begin(entry));
    return write(data);
  }
  /** @brief An entry of `entry.size` bytes, which are to be written next; `invalid_state` if that of the last one are
   * not all there, `invalid_argument` for a name with a NUL in it, an empty one, one of a file that
   * ends with a slash, or data for what is no file. */
  [[nodiscard]] result<void> begin(const tar_entry &entry) noexcept {
    if (left_ != 0) {
      return fail(error::invalid_state);
    }
    const auto bad = [](string_view s) noexcept { return s.find('\0') != string_view::npos; };
    if (entry.name.empty() || bad(entry.name) || bad(entry.link) || entry.type == tar_type::other ||
        (entry.type == tar_type::file && entry.name.ends_with('/')) ||
        (entry.size != 0 && entry.type != tar_type::file)) {
      return fail(error::invalid_argument);
    }
    const bool splits = entry.name.size() > 100 && detail::tar::split(entry.name) != string_view::npos;
    const string_view name = entry.name.size() <= 100 || splits ? string_view() : entry.name;
    const string_view link = entry.link.size() <= 100 ? string_view() : entry.link;
    if (!name.empty() || !link.empty()) {
      tar_entry more;
      more.name = "././@PaxHeader";
      more.size = record_size("path", name) + record_size("linkpath", link);
      put_header(more, 'x');
      put_record("path", name);
      put_record("linkpath", link);
      put_zeros(detail::tar::padding(more.size));
    }
    put_header(entry, detail::tar::type_letters[static_cast<std::size_t>(entry.type)]);
    left_ = entry.size;
    padding_ = detail::tar::padding(entry.size);
    return status();
  }
  /** @brief Data of the entry that was begun; `out_of_range` if it is more than was said. */
  [[nodiscard]] result<void> write(span<const std::byte> data) noexcept {
    if (data.size() > left_) {
      return fail(error::out_of_range);
    }
    put(data);
    left_ -= data.size();
    if (left_ == 0) {
      put_zeros(padding_);
      padding_ = 0;
    }
    return status();
  }
  /** @brief The end of the archive. */
  [[nodiscard]] result<void> finish() noexcept {
    if (left_ != 0) {
      return fail(error::invalid_state);
    }
    put_zeros(tar_block_size);
    put_zeros(tar_block_size);
    return status();
  }

private:
  [[nodiscard]] result<void> status() const noexcept {
    return failed_ ? result<void>(reloco::unexpected(*failed_)) : result<void>();
  }
  [[nodiscard]] result<void> fail(error e) noexcept {
    failed_ = failed_ ? failed_ : optional<error>(e);
    return status();
  }
  void put(span<const std::byte> bytes) noexcept {
    if (!failed_ && !bytes.empty()) {
      if (const auto ok = sink_(bytes); !ok) {
        failed_ = ok.error();
      }
    }
  }
  void put_block(std::size_t size) noexcept {
    if (!failed_ && size != 0) {
      if (const auto ok = sink_(block_.as_span().first(size)); !ok) {
        failed_ = ok.error();
      }
    }
  }
  void put_zeros(std::size_t size) noexcept {
    block_ = {};
    put_block(size);
  }
  void put_header(const tar_entry &e, char letter) noexcept {
    block_ = {};
    const span<std::byte> b = block_.as_span();
    const std::size_t cut = e.name.size() > 100 ? detail::tar::split(e.name) : string_view::npos;
    if (cut != string_view::npos) {
      detail::tar::put_text(b.subspan(345, 155), e.name.substr(0, cut));
      detail::tar::put_text(b.first(100), e.name.substr(cut + 1));
    } else {
      detail::tar::put_text(b.first(100), e.name);
    }
    detail::tar::put_number(b.subspan(100, 8), e.mode & 07777U);
    detail::tar::put_number(b.subspan(108, 8), e.user);
    detail::tar::put_number(b.subspan(116, 8), e.group);
    detail::tar::put_number(b.subspan(124, 12), e.size);
    detail::tar::put_number(b.subspan(136, 12), static_cast<std::uint64_t>(std::max(e.modified, std::int64_t{0})));
    b[156] = static_cast<std::byte>(letter);
    detail::tar::put_text(b.subspan(157, 100), e.link);
    detail::tar::put_text(b.subspan(257, 8), string_view("ustar\00000", 8));
    detail::tar::put_number(b.subspan(148, 7), detail::tar::checksum(b));
    b[155] = std::byte{' '};
    put_block(tar_block_size);
  }
  [[nodiscard]] static constexpr std::size_t digits_of(std::size_t v) noexcept {
    std::size_t n = 1;
    while (v >= 10) {
      v /= 10;
      ++n;
    }
    return n;
  }
  /** @brief With the digits of the size itself; 0 for nothing. */
  [[nodiscard]] static constexpr std::size_t record_size(string_view key, string_view value) noexcept {
    const std::size_t rest = key.size() + value.size() + 3;
    const std::size_t guess = rest + digits_of(rest);
    return value.empty() ? 0 : rest + digits_of(guess);
  }
  void put_record(string_view key, string_view value) noexcept {
    if (value.empty()) {
      return;
    }
    array<char, 20> digits{};
    std::size_t n = digits.size();
    for (std::size_t v = record_size(key, value); v != 0; v /= 10) {
      digits[--n] = static_cast<char>('0' + v % 10);
    }
    put(span<const char>(digits.as_span()).subspan(n).as_bytes());
    put(string_view(" ").as_bytes());
    put(key.as_bytes());
    put(string_view("=").as_bytes());
    put(value.as_bytes());
    put(string_view("\n").as_bytes());
  }

  data_sink sink_;
  std::uint64_t left_{0};
  std::size_t padding_{0};
  optional<error> failed_{};
  array<std::byte, tar_block_size> block_{};
};

} // namespace reloco
