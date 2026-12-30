// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cpio.hpp
 * @brief Reads and writes cpio archives of the format "newc", that of Linux's initramfs, without allocating.
 *
 * @code
 * reloco::cpio_reader r(archive);
 * for (;;) {
 *   auto entry = r.next();                                       // result<optional<cpio_entry>>
 *   if (!entry) return entry.error();
 *   if (!*entry) break;                                          // that was all
 *   if ((*entry)->name == "init") run((*entry)->data);
 * }
 *
 * reloco::cpio_writer w(sink);                                   // a function that gets the bytes, or a buffer_sink
 * auto ok = w.add({"init", reloco::cpio_mode::file | 0755U}, program);
 * auto end = w.finish();
 * @endcode
 *
 * - Several archives in a row, with zeros between them, are read as one, as Linux does. Compressed ones have to be
 *   unpacked first.
 * - Files with more than one name (hard links) have the same `inode`, and only the last has the data.
 * - The data of a symbolic link is where it leads.
 * - Do not use a name before `is_safe_archive_name` has seen it, unless the archive is your own.
 */

#include "archive_name.hpp"
#include "array.hpp"
#include "data_event.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The kinds of `cpio_entry::mode & cpio_mode::kind`. */
namespace cpio_mode {
inline constexpr std::uint32_t kind = 0170000;
inline constexpr std::uint32_t file = 0100000;
inline constexpr std::uint32_t directory = 0040000;
inline constexpr std::uint32_t symbolic_link = 0120000;
inline constexpr std::uint32_t character_device = 0020000;
inline constexpr std::uint32_t block_device = 0060000;
inline constexpr std::uint32_t fifo = 0010000;
inline constexpr std::uint32_t socket = 0140000;
} // namespace cpio_mode

struct RELOCO_POINTER cpio_entry {
  string_view name{};
  std::uint32_t mode{cpio_mode::file | 0644U};
  std::uint32_t inode{0}; ///< A writer that gets 0 counts them itself.
  std::uint32_t links{1};
  std::uint32_t user{0};
  std::uint32_t group{0};
  std::uint32_t modified{0};     ///< Seconds since 1970.
  std::uint32_t device_major{0}; ///< Of a device.
  std::uint32_t device_minor{0};
  span<const std::byte> data{};
};

namespace detail::cpio {
inline constexpr std::size_t header_size = 110;
inline constexpr string_view trailer = "TRAILER!!!";
[[nodiscard]] constexpr std::size_t padding(std::size_t size) noexcept { return (0 - size) % 4; }

/** @brief Number @p i of those in a header, 8 hexadecimal digits each. */
[[nodiscard]] constexpr optional<std::uint32_t> field(span<const std::byte> header, std::size_t i) noexcept {
  std::uint32_t v = 0;
  for (const std::byte b : header.subspan(6).nth_chunk(i, 8)) {
    const auto c = std::to_integer<unsigned>(b);
    const unsigned little = c | 0x20U;
    if ((c < '0' || c > '9') && (little < 'a' || little > 'f')) {
      return nullopt;
    }
    v = v << 4U | (c <= '9' ? c - '0' : little - 'a' + 10U);
  }
  return v;
}
} // namespace detail::cpio

/** @brief Goes through the entries of an archive in memory; see the file comment. */
class RELOCO_POINTER cpio_reader {
public:
  explicit cpio_reader(span<const std::byte> archive RELOCO_LIFETIMEBOUND) noexcept : all_(archive) {}

  /** @brief The next entry; none at the end. `bad_message` if the archive is damaged or ends too early. */
  [[nodiscard]] RELOCO_LT_RETURN(archive) result<optional<cpio_entry>> next() noexcept {
    for (;;) {
      if (ended_) {
        while (at_ < all_.size() && all_[at_] == std::byte{0}) {
          ++at_;
        }
        if (at_ == all_.size()) {
          return optional<cpio_entry>();
        }
      }
      const auto e = read();
      if (!e) {
        return reloco::unexpected(e.error());
      }
      ended_ = e->name == detail::cpio::trailer;
      if (!ended_) {
        return optional<cpio_entry>(*e);
      }
    }
  }

private:
  [[nodiscard]] RELOCO_LT_RETURN(archive) RELOCO_NOINLINE result<cpio_entry> read() noexcept {
    const span<const std::byte> rest = all_.subspan(at_);
    if (rest.size() < detail::cpio::header_size) {
      return reloco::unexpected(error::bad_message);
    }
    const string_view magic = string_view::from_bytes(rest.first(6));
    if (magic != "070701" && magic != "070702") {
      return reloco::unexpected(error::bad_message);
    }
    array<std::uint32_t, 13> f{};
    for (std::size_t i = 0; i < f.size(); ++i) {
      const auto v = detail::cpio::field(rest, i);
      if (!v) {
        return reloco::unexpected(error::bad_message);
      }
      f[i] = *v;
    }
    const std::size_t size = f[6];
    const std::size_t name = f[11]; // with a NUL
    const std::size_t left = rest.size() - detail::cpio::header_size;
    if (name < 2 || name > left || rest[detail::cpio::header_size + name - 1] != std::byte{0}) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t start = name + detail::cpio::padding(detail::cpio::header_size + name);
    if (size != 0 && (start > left || size > left - start)) {
      return reloco::unexpected(error::bad_message);
    }
    cpio_entry e;
    e.name = string_view::from_bytes(rest.subspan(detail::cpio::header_size, name - 1));
    e.inode = f[0];
    e.mode = f[1];
    e.user = f[2];
    e.group = f[3];
    e.links = f[4];
    e.modified = f[5];
    e.device_major = f[9];
    e.device_minor = f[10];
    e.data = size == 0 ? span<const std::byte>() : rest.subspan(detail::cpio::header_size + start, size);
    if (magic == "070702") {
      std::uint32_t sum = 0;
      for (const std::byte b : e.data) {
        sum += std::to_integer<std::uint32_t>(b);
      }
      if (sum != f[12]) {
        return reloco::unexpected(error::bad_message);
      }
    }
    const std::size_t end = detail::cpio::header_size + start + size;
    at_ += std::min(end + detail::cpio::padding(end), rest.size());
    return e;
  }

  span<const std::byte> all_ RELOCO_LT(archive);
  std::size_t at_{0};
  bool ended_{false};
};

/** @brief Writes an archive to a `data_sink`; see the file comment. */
class RELOCO_POINTER cpio_writer {
public:
  explicit cpio_writer(data_sink sink RELOCO_LIFETIMEBOUND) noexcept : sink_(sink) {}

  /** @brief `invalid_argument` for a name that is empty, has a NUL in it or is that of the end, and for more than
   * 4 GiB of data; else what the sink says. */
  [[nodiscard]] result<void> add(const cpio_entry &e) noexcept {
    if (e.name.empty() || e.name.find('\0') != string_view::npos || e.name == detail::cpio::trailer ||
        e.data.size() > 0xFFFFFFFFU || e.name.size() > 0xFFFFU) {
      return reloco::unexpected(error::invalid_argument);
    }
    ++count_;
    return put(e, e.inode == 0 ? count_ : e.inode);
  }
  [[nodiscard]] result<void> add(cpio_entry e, span<const std::byte> data) noexcept {
    e.data = data;
    return add(e);
  }
  /** @brief The end of the archive. */
  [[nodiscard]] result<void> finish() noexcept {
    cpio_entry end;
    end.name = detail::cpio::trailer;
    end.mode = 0;
    return put(end, 0);
  }

private:
  [[nodiscard]] result<void> put(const cpio_entry &e, std::uint32_t inode) noexcept {
    const array<std::uint32_t, 13> f{{inode, e.mode, e.user, e.group, e.links, e.modified,
                                      static_cast<std::uint32_t>(e.data.size()), 0, 0, e.device_major, e.device_minor,
                                      static_cast<std::uint32_t>(e.name.size() + 1), 0}};
    constexpr string_view digits = "0123456789ABCDEF";
    array<char, detail::cpio::header_size> header{{'0', '7', '0', '7', '0', '1'}};
    for (std::size_t i = 0; i < 8 * f.size(); ++i) {
      header[6 + i] = digits[f[i / 8] >> (28U - 4U * (i % 8)) & 15U];
    }
    constexpr array<std::byte, 4> zeros{};
    RELOCO_RETURN_IF_ERROR(sink_(span<const char>(header.as_span()).as_bytes()));
    RELOCO_RETURN_IF_ERROR(sink_(e.name.as_bytes()));
    RELOCO_RETURN_IF_ERROR(sink_(zeros.as_span().first(1 + detail::cpio::padding(header.size() + e.name.size() + 1))));
    if (!e.data.empty()) {
      RELOCO_RETURN_IF_ERROR(sink_(e.data));
      if (const std::size_t n = detail::cpio::padding(e.data.size()); n != 0) {
        return sink_(zeros.as_span().first(n));
      }
    }
    return {};
  }

  data_sink sink_;
  std::uint32_t count_{0};
};

} // namespace reloco
