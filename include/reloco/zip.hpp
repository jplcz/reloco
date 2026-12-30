// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file zip.hpp
 * @brief Reads and writes ZIP archives, without allocating.
 *
 * @code
 * auto zip = reloco::zip_reader::open(archive);                  // in memory, or mapped
 * if (auto e = zip->find("firmware.bin"); e && e->size <= room.size())
 *   auto n = zip->extract(*e, room, work);                       // checked; work: an inflate_workspace
 * auto entries = zip->entries();
 * while (auto e = entries.next()) ...                            // optional<zip_entry>
 *
 * reloco::array<reloco::zip_slot, 20> slots;                     // one for each file
 * reloco::zip_writer w(sink, slots);                             // a function that gets the bytes, or a buffer_sink
 * auto ok = w.add("log.txt", log, scratch, deflate_work);        // compressed, if that makes it smaller
 * auto end = w.finish();
 * @endcode
 *
 * - Files that are stored or compressed with DEFLATE can be extracted, which is what everybody writes. For others,
 *   `contents` gives the bytes as they are. Encrypted ones are `unsupported_operation`.
 * - `size` is what the archive says, and may be a lie: `extract` writes no more than there is room for.
 * - ZIP64 is read, not written: no file and no archive may have more than 4 GiB. Archives in several parts are not
 * read.
 * - There may be something in front of an archive, as in one that unpacks itself.
 * - Do not use a name before `is_safe_archive_name` has seen it. It may also be there twice; `find` gives the last one.
 */

#include "archive_name.hpp"
#include "array.hpp"
#include "civil_time.hpp"
#include "crc.hpp"
#include "data_event.hpp"
#include "deflate.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "inflate.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

enum class zip_method : std::uint16_t { stored = 0, deflated = 8, zstd = 93 };

/** @brief A file in an archive that is read. */
struct RELOCO_POINTER zip_entry {
  string_view name{};
  std::uint64_t size{0};
  std::uint64_t compressed_size{0};
  zip_method method{zip_method::stored};
  std::uint32_t crc{0};
  std::uint32_t mode{0};     ///< As in Unix, with the kind of file; 0 if it does not say.
  std::uint32_t dos_time{0}; ///< See `modified`.
  bool encrypted{false};
  std::uint64_t offset{0}; ///< Of its own header.

  [[nodiscard]] constexpr bool is_directory() const noexcept { return name.ends_with('/'); }
  /** @brief To 2 seconds, in the time zone of whoever made the archive. */
  [[nodiscard]] result<civil_time> modified() const noexcept {
    const std::uint32_t t = dos_time;
    return civil_time::from_parts(static_cast<int>(1980 + (t >> 25U)), t >> 21U & 15U, t >> 16U & 31U, t >> 11U & 31U,
                                  t >> 5U & 63U, (t & 31U) * 2);
  }
};

namespace detail::zip {
inline constexpr std::uint32_t local_magic = 0x04034B50;
inline constexpr std::uint32_t entry_magic = 0x02014B50;
inline constexpr std::uint32_t end_magic = 0x06054B50;
inline constexpr std::uint32_t end64_magic = 0x06064B50;
inline constexpr std::uint32_t locator_magic = 0x07064B50;
inline constexpr std::size_t local_size = 30;
inline constexpr std::size_t entry_size = 46;
inline constexpr std::size_t end_size = 22;

[[nodiscard]] constexpr std::uint64_t load(span<const std::byte> from, std::size_t at, std::size_t size) noexcept {
  std::uint64_t v = 0;
  for (std::size_t i = size; i-- != 0;) {
    v = v << 8U | std::to_integer<std::uint64_t>(from[at + i]);
  }
  return v;
}
[[nodiscard]] constexpr std::uint32_t load32(span<const std::byte> from, std::size_t at) noexcept {
  return static_cast<std::uint32_t>(load(from, at, 4));
}
[[nodiscard]] constexpr std::size_t load16(span<const std::byte> from, std::size_t at) noexcept {
  return static_cast<std::size_t>(load(from, at, 2));
}

/** @brief Little-endian numbers, one after another. */
template <std::size_t Size> struct record {
  array<std::byte, Size> bytes{};
  std::size_t at{0};
  constexpr record &put(std::uint64_t v, std::size_t size) noexcept RELOCO_LIFETIMEBOUND {
    for (std::size_t i = 0; i < size; ++i, ++at) {
      bytes[at] = static_cast<std::byte>(v >> (8 * i) & 0xFFU);
    }
    return *this;
  }
};

/** @brief The entry at @p at of the directory, and where the next one is; none if it is damaged. */
struct RELOCO_POINTER read_entry_result {
  zip_entry entry{};
  std::size_t next{0};
};
[[nodiscard]] inline optional<read_entry_result> read_entry(span<const std::byte> directory RELOCO_LIFETIMEBOUND,
                                                            std::size_t at) noexcept {
  if (directory.size() - at < entry_size) {
    return nullopt;
  }
  const span<const std::byte> d = directory.subspan(at);
  const std::size_t name = load16(d, 28);
  const std::size_t extra = load16(d, 30);
  const std::size_t whole = saturating_sum(entry_size, name, extra, load16(d, 32));
  if (load32(d, 0) != entry_magic || whole > d.size()) {
    return nullopt;
  }
  read_entry_result r;
  r.next = at + whole;
  zip_entry &e = r.entry;
  e.name = string_view::from_bytes(d.subspan(entry_size, name));
  e.encrypted = (load16(d, 8) & 1U) != 0;
  e.method = static_cast<zip_method>(load16(d, 10));
  e.dos_time = load32(d, 12);
  e.crc = load32(d, 16);
  e.compressed_size = load32(d, 20);
  e.size = load32(d, 24);
  e.mode = load16(d, 4) >> 8U == 3 ? load32(d, 38) >> 16U : 0;
  e.offset = load32(d, 42);
  for (span<const std::byte> x = d.subspan(entry_size).subspan(name, extra); x.size() >= 4;) {
    const std::size_t size = load16(x, 2);
    if (size > x.size() - 4) {
      break; // some programs leave junk here
    }
    if (load16(x, 0) == 1) { // ZIP64: those that did not fit above, in this order
      std::size_t from = 4;
      for (const bool wanted : {e.size == 0xFFFFFFFFU, e.compressed_size == 0xFFFFFFFFU, e.offset == 0xFFFFFFFFU}) {
        if (wanted && from + 8 > 4 + size) {
          return nullopt;
        }
        from += wanted ? 8U : 0U;
      }
      from = 4;
      if (e.size == 0xFFFFFFFFU) {
        e.size = load(x, from, 8);
        from += 8;
      }
      if (e.compressed_size == 0xFFFFFFFFU) {
        e.compressed_size = load(x, from, 8);
        from += 8;
      }
      if (e.offset == 0xFFFFFFFFU) {
        e.offset = load(x, from, 8);
      }
      break;
    }
    x = x.subspan(4 + size);
  }
  return r;
}
} // namespace detail::zip

/** @brief The files of an archive, one after another. */
class RELOCO_POINTER zip_entries {
public:
  explicit zip_entries(span<const std::byte> directory RELOCO_LIFETIMEBOUND) noexcept : directory_(directory) {}
  [[nodiscard]] RELOCO_LT_RETURN(archive) optional<zip_entry> next() noexcept {
    const auto r = detail::zip::read_entry(directory_, at_);
    if (!r) {
      return nullopt;
    }
    at_ = r->next;
    return r->entry;
  }

private:
  span<const std::byte> directory_ RELOCO_LT(archive);
  std::size_t at_{0};
};

/** @brief An archive in memory; see the file comment. */
class RELOCO_POINTER zip_reader {
public:
  /** @brief `bad_message` if it is none, or its directory is damaged; `unsupported_operation` for a part of one. */
  [[nodiscard]] static result<zip_reader> open(span<const std::byte> archive RELOCO_LIFETIMEBOUND) noexcept {
    const auto end = find_end(archive);
    if (!end) {
      return reloco::unexpected(error::bad_message);
    }
    std::uint64_t count = detail::zip::load(archive, *end + 10, 2);
    std::uint64_t size = detail::zip::load(archive, *end + 12, 4);
    std::uint64_t offset = detail::zip::load(archive, *end + 16, 4);
    std::size_t after = *end; // the directory ends here, whatever was put in front of the archive
    if (*end >= 20 && detail::zip::load32(archive, *end - 20) == detail::zip::locator_magic) {
      const auto at = end64(archive, *end);
      if (!at) {
        return reloco::unexpected(error::bad_message);
      }
      count = detail::zip::load(archive, *at + 32, 8);
      size = detail::zip::load(archive, *at + 40, 8);
      offset = detail::zip::load(archive, *at + 48, 8);
      after = *at;
    } else if (detail::zip::load(archive, *end + 4, 4) != 0) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (size > after || offset > after - size) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t start = after - static_cast<std::size_t>(size);
    zip_reader r(archive.subspan(start - static_cast<std::size_t>(offset)),
                 archive.subspan(start, static_cast<std::size_t>(size)));
    zip_entries all = r.entries();
    while (all.next()) {
      ++r.count_;
    }
    return r.count_ == count ? result<zip_reader>(r) : reloco::unexpected(error::bad_message);
  }

  [[nodiscard]] std::size_t size() const noexcept { return count_; }
  [[nodiscard]] RELOCO_LT_RETURN(archive) zip_entries entries() const noexcept { return zip_entries(directory_); }
  /** @brief The file of this very name. */
  [[nodiscard]] RELOCO_LT_RETURN(archive) optional<zip_entry> find(string_view name) const noexcept {
    optional<zip_entry> found;
    zip_entries all = entries();
    while (const auto e = all.next()) {
      if (e->name == name) {
        found = e;
      }
    }
    return found;
  }
  /** @brief The bytes of @p e as they are in the archive. `bad_message` if they are not. */
  [[nodiscard]] RELOCO_LT_RETURN(archive) result<span<const std::byte>> contents(const zip_entry &e) const noexcept {
    if (e.offset > archive_.size() || archive_.size() - e.offset < detail::zip::local_size) {
      return reloco::unexpected(error::bad_message);
    }
    const span<const std::byte> local = archive_.subspan(static_cast<std::size_t>(e.offset));
    const std::size_t start =
        saturating_sum(detail::zip::local_size, detail::zip::load16(local, 26), detail::zip::load16(local, 28));
    if (detail::zip::load32(local, 0) != detail::zip::local_magic || start > local.size() ||
        e.compressed_size > local.size() - start) {
      return reloco::unexpected(error::bad_message);
    }
    return local.subspan(start, static_cast<std::size_t>(e.compressed_size));
  }
  /**
   * @brief Writes the file @p e to @p out; how many bytes. `bad_message` if it is damaged, `capacity_exceeded` if
   * @p out is too small, `unsupported_operation` if it is encrypted or compressed in another way.
   */
  [[nodiscard]] result<std::size_t> extract(const zip_entry &e, span<std::byte> out,
                                            inflate_workspace &work) const noexcept {
    if (e.encrypted || (e.method != zip_method::stored && e.method != zip_method::deflated)) {
      return reloco::unexpected(error::unsupported_operation);
    }
    const auto from = contents(e);
    if (!from) {
      return reloco::unexpected(from.error());
    }
    if (e.size > out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<std::byte> to = out.first(static_cast<std::size_t>(e.size));
    if (e.method == zip_method::stored) {
      if (from->size() != to.size()) {
        return reloco::unexpected(error::bad_message);
      }
      to.copy_from(*from);
    } else {
      const auto r = inflate(*from, to, work);
      if (!r || r->produced != to.size() || r->consumed != from->size()) {
        return reloco::unexpected(error::bad_message); // also if there is more than it said
      }
    }
    return crc32::compute(span<const std::byte>(to)) == e.crc ? result<std::size_t>(to.size())
                                                              : reloco::unexpected(error::bad_message);
  }

private:
  zip_reader(span<const std::byte> archive RELOCO_LIFETIMEBOUND,
             span<const std::byte> directory RELOCO_LIFETIMEBOUND) noexcept
      : archive_(archive), directory_(directory) {}

  /** @brief The last record that reaches the end of the archive with its comment, of up to 64 KiB. */
  [[nodiscard]] static optional<std::size_t> find_end(span<const std::byte> archive) noexcept {
    for (std::size_t back = detail::zip::end_size; back <= archive.size() && back <= detail::zip::end_size + 0xFFFF;
         ++back) {
      const std::size_t at = archive.size() - back;
      if (detail::zip::load32(archive, at) == detail::zip::end_magic &&
          detail::zip::load16(archive, at + 20) == back - detail::zip::end_size) {
        return at;
      }
    }
    return nullopt;
  }
  /** @brief That of ZIP64, which is just before its locator. */
  [[nodiscard]] static optional<std::size_t> end64(span<const std::byte> archive, std::size_t end) noexcept {
    const std::size_t locator = end - 20;
    const std::uint64_t said = detail::zip::load(archive, locator + 8, 8);
    for (const std::uint64_t at : {said, std::uint64_t{locator} - 56}) { // with something in front, it is elsewhere
      if (locator >= 56 && at <= locator - 56 &&
          detail::zip::load32(archive, static_cast<std::size_t>(at)) == detail::zip::end64_magic) {
        return static_cast<std::size_t>(at);
      }
    }
    return nullopt;
  }

  span<const std::byte> archive_ RELOCO_LT(archive);
  span<const std::byte> directory_ RELOCO_LT(archive);
  std::size_t count_{0};
};

/** @brief What a `zip_writer` keeps of each file for the end of the archive. */
struct RELOCO_POINTER zip_slot {
  string_view name{};
  std::uint32_t crc{0};
  std::uint32_t size{0};
  std::uint32_t compressed_size{0};
  std::uint32_t offset{0};
  std::uint32_t dos_time{0};
  std::uint32_t mode{0};
  zip_method method{zip_method::stored};
};

struct zip_file_options {
  std::uint32_t mode{0100644};     ///< As in Unix. For a directory, whose name ends with `/`: `040755`.
  optional<civil_time> modified{}; ///< The beginning of 1980 if there is none.
};

/** @brief Writes an archive to a `data_sink`; see the file comment. The names must stay where they are until
 * `finish`. After an error, the archive is of no use. */
class RELOCO_POINTER zip_writer {
public:
  zip_writer(data_sink sink RELOCO_LIFETIMEBOUND, span<zip_slot> slots RELOCO_LIFETIMEBOUND) noexcept
      : sink_(sink), slots_(slots) {}

  /** @brief A file as it is. `invalid_argument` for a name that is empty or longer than 64 KiB; `capacity_exceeded` if
   * all slots are used or something is larger than 4 GiB. */
  [[nodiscard]] result<void> add(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, span<const std::byte> data,
                                 const zip_file_options &options = {}) noexcept {
    return add_compressed(name, zip_method::stored, data, data.size(), crc32::compute(data), options);
  }
  /** @brief A file, compressed with the help of @p scratch if that makes it smaller, or else as it is. @p scratch needs
   * no more room than the data has. */
  [[nodiscard]] result<void> add(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, span<const std::byte> data,
                                 span<std::byte> scratch, detail::deflate_space work,
                                 const zip_file_options &options = {}) noexcept {
    const auto n = deflate(data, scratch.first(std::min(scratch.size(), data.size())), work);
    return n && *n < data.size() ? add_compressed(name, zip_method::deflated, scratch.first(*n), data.size(),
                                                  crc32::compute(data), options)
                                 : add(name, data, options);
  }
  /** @brief A file that is compressed already: of @p size bytes with the CRC-32 @p crc. */
  [[nodiscard]] result<void> add_compressed(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, zip_method method,
                                            span<const std::byte> compressed, std::uint64_t size, std::uint32_t crc,
                                            const zip_file_options &options = {}) noexcept {
    if (name.empty() || name.size() > 0xFFFF) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (count_ == slots_.size() || count_ == 0xFFFE || size >= 0xFFFFFFFFU || compressed.size() >= 0xFFFFFFFFU ||
        at_ + compressed.size() + detail::zip::local_size + name.size() >= 0xFFFFFFFFU) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    zip_slot s;
    s.name = name;
    s.crc = crc;
    s.size = static_cast<std::uint32_t>(size);
    s.compressed_size = static_cast<std::uint32_t>(compressed.size());
    s.offset = static_cast<std::uint32_t>(at_);
    s.dos_time = dos_time(options.modified);
    s.mode = options.mode;
    s.method = method;
    slots_[count_] = s;
    ++count_;
    detail::zip::record<detail::zip::local_size> r;
    r.put(detail::zip::local_magic, 4);
    put_common(r, s);
    r.put(0, 2);
    RELOCO_RETURN_IF_ERROR(put(r.bytes.as_span()));
    RELOCO_RETURN_IF_ERROR(put(name.as_bytes()));
    return put(compressed);
  }
  /** @brief The end of the archive. `capacity_exceeded` if it has grown larger than 4 GiB. */
  [[nodiscard]] result<void> finish() noexcept {
    const std::uint64_t start = at_;
    for (const zip_slot &s : slots_.first(count_)) {
      detail::zip::record<detail::zip::entry_size> r;
      r.put(detail::zip::entry_magic, 4).put(3U << 8U | 20U, 2);
      put_common(r, s);
      r.put(0, 8).put(std::uint64_t{s.mode} << 16U | (s.name.ends_with('/') ? 0x10U : 0U), 4).put(s.offset, 4);
      RELOCO_RETURN_IF_ERROR(put(r.bytes.as_span()));
      RELOCO_RETURN_IF_ERROR(put(s.name.as_bytes()));
    }
    if (at_ >= 0xFFFFFFFFU) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    detail::zip::record<detail::zip::end_size> r;
    r.put(detail::zip::end_magic, 4).put(0, 4).put(count_, 2).put(count_, 2).put(at_ - start, 4).put(start, 4);
    return put(r.bytes.as_span());
  }

private:
  /** @brief What a file has in common in front of it and at the end of the archive. */
  template <std::size_t Size> static void put_common(detail::zip::record<Size> &r, const zip_slot &s) noexcept {
    bool ascii = true;
    for (const char c : s.name) {
      ascii = ascii && static_cast<unsigned char>(c) < 0x80;
    }
    r.put(20, 2).put(ascii ? 0U : 0x800U, 2).put(static_cast<std::uint16_t>(s.method), 2).put(s.dos_time, 4);
    r.put(s.crc, 4).put(s.compressed_size, 4).put(s.size, 4).put(s.name.size(), 2);
  }
  [[nodiscard]] static std::uint32_t dos_time(const optional<civil_time> &t) noexcept {
    if (!t || t->year() < 1980 || t->year() > 2107) {
      return 1U << 21U | 1U << 16U;
    }
    return static_cast<std::uint32_t>(t->year() - 1980) << 25U | t->month() << 21U | t->day() << 16U |
           t->hour() << 11U | t->minute() << 5U | t->second() / 2;
  }
  [[nodiscard]] result<void> put(span<const std::byte> bytes) noexcept {
    at_ += bytes.size();
    return bytes.empty() ? result<void>() : sink_(bytes);
  }

  data_sink sink_;
  span<zip_slot> slots_;
  std::size_t count_{0};
  std::uint64_t at_{0};
};

} // namespace reloco
