// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flash_files.hpp
 * @brief Files with names in flash memory: a small file system that survives a loss of power at any moment.
 *
 * @code
 * reloco::array<reloco::flash_file_slot, 16> slots;         // one for each file
 * reloco::array<reloco::flash_file_extent, 200> extents;    // one for each piece of a file
 * auto fs = reloco::flash_files<my_flash>::open(my_flash(...), slots.as_span(), extents.as_span());
 *
 * auto log = fs->find("log.txt");                           // result<flash_file>; or fs->create("log.txt")
 * (void)fs->append(*log, line);
 * auto n = fs->read(*log, offset, buffer);                  // result<std::size_t>: less at the end of the file
 *
 * auto config = fs->create("config.new");                   // to replace a file:
 * (void)fs->append(*config, text);
 * (void)fs->rename(*config, "config");                      // from here on it is the new one, never half of it
 * @endcode
 *
 * The driver is that of `flash_store.hpp`, which is the better place for settings and other small values; for records
 * that push out the oldest there is `flash_log.hpp`. Files are written at their end and read anywhere.
 *
 * - When a function succeeds, what it did is there, also after a loss of power. If the power goes during `append`,
 *   there is all of it or nothing if it has up to `max_whole()` bytes, and a beginning of it otherwise. The others
 *   happen or not.
 * - The sectors are a ring that is written around, so all of them wear alike. When the next one is needed, what is
 *   still good in the oldest moves; this takes as long as the memory needs to erase and to copy a sector.
 * - One sector is always free. Keep more than that free if there is much to be written: the fuller the memory, the more
 *   has to move.
 * - Each `append` takes 20 bytes more than it has, rounded up to the program size, and an extent. Pieces of a file that
 *   are beside each other are joined when they move. Many small ones are better collected first.
 * - `open` reads through the headers of all pieces. Everything has CRCs: `read` fails with `bad_message` if the memory
 *   has lost something. A file whose name is damaged is gone.
 * - Names have 1 to 255 bytes, whatever they are, but not more than `max_whole()`. There are no
 *   directories, but `glob.hpp` finds "logs/" and the like.
 *
 * It allocates nothing. For several threads, put it into a `guarded_mutex`.
 */

#include "array.hpp"
#include "crc.hpp"
#include "detail/compat.hpp"
#include "detail/flash_access.hpp"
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
#include <utility>

namespace reloco {

/** @brief A file, whatever its name is or becomes. Functions say `not_found` when it is removed. */
struct flash_file {
  std::uint32_t id{0};

  friend constexpr bool operator==(flash_file a, flash_file b) noexcept { return a.id == b.id; }
  friend constexpr bool operator!=(flash_file a, flash_file b) noexcept { return a.id != b.id; }
};

/** @brief Memory for `flash_files`: what it knows about a file. */
struct flash_file_slot {
  std::uint32_t id{0};
  std::uint32_t size{0};
  std::uint32_t name_at{0};
  std::uint16_t name_size{0}; // 0: not known yet
  std::uint16_t name_sum{0};
};
/** @brief Memory for `flash_files`: where a piece of a file is. */
struct flash_file_extent {
  std::uint32_t file{0};
  std::uint32_t offset{0};
  std::uint32_t at{0};
  std::uint32_t size{0};
};

/** @brief A file as `next` gives it. */
struct RELOCO_POINTER flash_file_info {
  flash_file file{};
  std::uint32_t size{0};
  string_view name{};
};

/** @brief Files in a flash memory; see the file comment. */
template <typename Flash> class RELOCO_POINTER flash_files : detail::flash_access<Flash> {
  using base = detail::flash_access<Flash>;

public:
  static constexpr std::size_t max_name = 255;

  /** @brief Looks for the files. Reads only. `invalid_argument` if the geometry cannot be used, `capacity_exceeded` if
   * there are more files or pieces than @p slots or @p extents have room for. */
  [[nodiscard]] static result<flash_files> open(Flash flash, span<flash_file_slot> slots RELOCO_LIFETIMEBOUND,
                                                span<flash_file_extent> extents RELOCO_LIFETIMEBOUND) noexcept {
    flash_files out(std::move(flash), slots, extents);
    if (!out.is_possible() || out.shape_.sector_size < 256 ||
        out.shape_.sector_count > 0xFFFFFFFFU / out.shape_.sector_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto r = out.load(); !r) {
      return reloco::unexpected(r.error());
    }
    return out;
  }

  /** @brief The file with this name, or `not_found`. */
  [[nodiscard]] result<flash_file> find(string_view name) noexcept {
    if (auto r = ready(); !r) {
      return reloco::unexpected(r.error());
    }
    for (std::size_t i = 0; i < slot_count_; ++i) {
      const flash_file_slot &s = slots_[i];
      if (s.name_size != name.size() || s.name_sum != sum_of(name)) {
        continue;
      }
      const auto same = equals(s.name_at + record_header, name.as_bytes());
      if (!same) {
        return reloco::unexpected(same.error());
      }
      if (*same) {
        return flash_file{s.id};
      }
    }
    return reloco::unexpected(error::not_found);
  }
  /** @brief A new, empty file. `already_exists`; `invalid_argument` for a name that is empty or too long;
   * `capacity_exceeded` without a slot; `no_space`. */
  [[nodiscard]] result<flash_file> create(string_view name) noexcept {
    const auto there = find(name);
    if (there || there.error() != error::not_found) {
      return reloco::unexpected(there ? error::already_exists : there.error());
    }
    if (slot_count_ == slots_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const flash_file f{next_id_};
    if (auto r = write_name(f, name, 0); !r) {
      return reloco::unexpected(r.error());
    }
    return f;
  }
  /** @brief Gives @p f another name. If there is a file with that name already, it is removed in the same moment. */
  [[nodiscard]] result<void> rename(flash_file f, string_view name) noexcept {
    const auto there = find(name);
    if (!there && there.error() != error::not_found) {
      return reloco::unexpected(there.error());
    }
    if (!slot_of(f.id).has_value()) {
      return reloco::unexpected(error::not_found);
    }
    if (there && *there == f) {
      return {};
    }
    if (auto r = write_name(f, name, there ? there->id : 0U); !r) {
      return r;
    }
    if (there) {
      forget(there->id);
    }
    return {};
  }
  /** @brief Removes it. There is always room for that. */
  [[nodiscard]] result<void> remove(flash_file f) noexcept {
    if (auto r = ready(); !r) {
      return r;
    }
    if (!slot_of(f.id).has_value()) {
      return reloco::unexpected(error::not_found);
    }
    if (auto r = make_room(padded(record_header), false); !r) {
      return r;
    }
    if (const auto at = write({f.id, 0, 0, kind::removed, 0}, {}); !at) {
      return reloco::unexpected(at.error());
    }
    forget(f.id);
    return {};
  }

  [[nodiscard]] result<std::uint32_t> size(flash_file f) noexcept {
    if (auto r = ready(); !r) {
      return reloco::unexpected(r.error());
    }
    const auto i = slot_of(f.id);
    if (!i.has_value()) {
      return reloco::unexpected(error::not_found);
    }
    return slots_[*i].size;
  }
  /** @brief The next file after @p after, or the first one; in the order in which they were made. Files may come and go
   * meanwhile. The name goes into @p room, which needs `max_name` bytes, or as many as the longest name has
   * (`capacity_exceeded`). */
  [[nodiscard]] result<optional<flash_file_info>> next(flash_file after,
                                                       span<char> room RELOCO_LIFETIMEBOUND) noexcept {
    if (auto r = ready(); !r) {
      return reloco::unexpected(r.error());
    }
    optional<std::size_t> best;
    for (std::size_t i = 0; i < slot_count_; ++i) {
      if (slots_[i].id > after.id && (!best.has_value() || slots_[i].id < slots_[*best].id)) {
        best = i;
      }
    }
    if (!best.has_value()) {
      return optional<flash_file_info>();
    }
    const flash_file_slot &s = slots_[*best];
    if (s.name_size > room.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<char> name = room.first(s.name_size);
    if (auto r = flash_.read(s.name_at + record_header, name.as_writable_bytes()); !r) {
      return reloco::unexpected(r.error());
    }
    return optional<flash_file_info>(flash_file_info{flash_file{s.id}, s.size, string_view(name)});
  }

  /** @brief Copies what is at @p offset into @p out; how much: less than asked for at the end only, and 0 behind it.
   * `bad_message` if it is damaged. */
  [[nodiscard]] result<std::size_t> read(flash_file f, std::uint32_t offset, span<std::byte> out) noexcept {
    const auto all = size(f);
    if (!all) {
      return reloco::unexpected(all.error());
    }
    if (offset >= *all) {
      return std::size_t{0};
    }
    out = out.first(std::min<std::size_t>(out.size(), *all - offset));
    for (std::size_t done = 0; done < out.size();) {
      const auto at = offset + static_cast<std::uint32_t>(done);
      const std::size_t i = first_from(f.id, at + 1U); // the one behind it
      if (i == 0 || extents_[i - 1].file != f.id || at - extents_[i - 1].offset >= extents_[i - 1].size) {
        return reloco::unexpected(error::bad_message);
      }
      const flash_file_extent e = extents_[i - 1];
      if (checked_ != e.at) {
        const auto good = is_good(e.at);
        if (!good || !*good) {
          return reloco::unexpected(good ? error::bad_message : good.error());
        }
        checked_ = e.at;
      }
      const std::uint32_t skip = at - e.offset;
      const std::size_t n = std::min<std::size_t>(out.size() - done, e.size - skip);
      if (auto r = flash_.read(e.at + record_header + skip, out.subspan(done, n)); !r) {
        return reloco::unexpected(r.error());
      }
      done += n;
    }
    return out.size();
  }

  /** @brief Adds @p data to the end of the file. `no_space` if the memory is full, `capacity_exceeded` if there is no
   * extent for another piece, `io_error` if the memory did not keep it; `size` says how much of it is there. */
  [[nodiscard]] result<void> append(flash_file f, span<const std::byte> data) noexcept {
    const auto all = size(f);
    if (!all) {
      return reloco::unexpected(all.error());
    }
    if (data.size() > 0xFFFFFFFFU - *all) {
      return reloco::unexpected(error::message_too_large);
    }
    while (!data.empty()) {
      const bool whole = data.size() <= max_whole();
      if (auto r = free_extent(); !r) {
        return r;
      }
      if (auto r = make_room(padded(record_header + (whole ? data.size() : least_piece)), true); !r) {
        return r;
      }
      const std::size_t n = std::min(data.size(), std::min(limit() - end_, free_space()) - record_header);
      const auto i = slot_of(f.id); // it may have moved
      if (!i.has_value()) {
        return reloco::unexpected(error::bad_message);
      }
      const std::uint32_t offset = slots_[*i].size;
      const auto at = write({f.id, offset, static_cast<std::uint32_t>(n), kind::data, 0}, data.first(n));
      if (!at) {
        return reloco::unexpected(at.error());
      }
      (void)add(flash_file_extent{f.id, offset, *at, static_cast<std::uint32_t>(n)});
      slots_[*i].size += static_cast<std::uint32_t>(n);
      data = data.subspan(n);
    }
    return {};
  }
  /** @brief The most that `append` adds as a whole or not at all, if the power goes: a quarter of a sector or so. */
  [[nodiscard]] std::size_t max_whole() const noexcept { return (limit() - body_offset() - record_header) / 4; }

  /** @brief About how many bytes can be written, if it is in large pieces. */
  [[nodiscard]] std::size_t free_space() const noexcept {
    const std::size_t used = saturating_sum(live_bytes(), reserve());
    const std::size_t all = saturating_product(shape_.sector_count - 1U, capacity());
    return used < all ? all - used : 0;
  }
  [[nodiscard]] std::size_t file_count() const noexcept { return slot_count_; }
  /** @brief How many of the extents are in use. */
  [[nodiscard]] std::size_t extent_count() const noexcept { return extent_count_; }
  /** @brief How often a sector was begun, for an estimate of the wear: divide by the number of sectors. */
  [[nodiscard]] std::size_t sectors_begun() const noexcept { return sequence_; }

  /** @brief Reads all files once; `bad_message` if any is damaged. */
  [[nodiscard]] result<void> check() noexcept {
    if (auto r = ready(); !r) {
      return r;
    }
    for (std::size_t i = 0; i < extent_count_; ++i) {
      const auto good = is_good(extents_[i].at);
      if (!good || !*good) {
        return reloco::unexpected(good ? error::bad_message : good.error());
      }
    }
    for (std::size_t i = 0; i < slot_count_; ++i) {
      const auto good = is_good(slots_[i].name_at);
      if (!good || !*good || slots_[i].size != end_of(slots_[i].id)) {
        return reloco::unexpected(good ? error::bad_message : good.error());
      }
    }
    return {};
  }

  /** @brief Gives the flash back. */
  [[nodiscard]] Flash into_flash() && noexcept { return std::move(flash_); }

private:
  // In a sector: 12 bytes, padded: "rff1", its sequence number, and the CRC-32 of these. Then records, each padded: the
  // file, the offset, the size (3 bytes) and the kind, the CRC-32 of the data, the CRC-32 of these and the sector's
  // sequence number, the data. Numbers have their lowest byte first.
  //
  // The records are a history: what comes later counts. Sectors are given up in the order in which they were written,
  // so a record goes only after everything that was before it, and one that says "removed" is not needed any more when
  // its sector is the oldest. A name has, as its offset, the file that it takes the name from, or 0.
  //
  // To give up the oldest sector, what is good in it is written into a new one, and then "complete" at the very end of
  // that. If it is missing, the new one is ignored, and otherwise the oldest.
  //
  // Only the last record of a sector can be one that was cut short, for the sector is not used any more after one.
  static constexpr std::size_t sector_header_size = 12;
  static constexpr std::size_t record_header = 20;
  static constexpr std::size_t least_piece = 64;
  static constexpr std::uint32_t magic = 0x31666672;

  enum class kind : std::uint8_t { name = 1, data = 2, removed = 3, complete = 4 };
  struct record {
    std::uint32_t file;
    std::uint32_t offset;
    std::uint32_t size;
    kind what;
    std::uint32_t sum;
  };

  using base::each_piece;
  using base::equals;
  using base::flash_;
  using base::is_blank;
  using base::load_u32;
  using base::padded;
  using base::shape_;
  using base::store_u32;
  using writer = typename base::writer;

  flash_files(Flash flash, span<flash_file_slot> slots RELOCO_LIFETIMEBOUND,
              span<flash_file_extent> extents RELOCO_LIFETIMEBOUND) noexcept
      : base(std::move(flash)), slots_(slots), extents_(extents) {}

  [[nodiscard]] std::size_t body_offset() const noexcept { return padded(sector_header_size); }
  /** @brief Where records end: behind that is only "complete". */
  [[nodiscard]] std::size_t limit() const noexcept { return shape_.sector_size - padded(record_header); }
  /** @brief Of a sector, for records. */
  [[nodiscard]] std::size_t capacity() const noexcept { return limit() - body_offset(); }
  /** @brief So much stays free that at least one sector has room for "removed". */
  [[nodiscard]] std::size_t reserve() const noexcept { return shape_.sector_count * padded(record_header); }
  [[nodiscard]] std::size_t sector_at(std::size_t age) const noexcept {
    return (head_ + shape_.sector_count - age) % shape_.sector_count;
  }
  [[nodiscard]] static std::uint16_t sum_of(string_view name) noexcept {
    return crc16_ccitt_false::compute(name.as_bytes());
  }

  // ---- the tables ----

  [[nodiscard]] optional<std::size_t> slot_of(std::uint32_t id) const noexcept {
    for (std::size_t i = 0; i < slot_count_; ++i) {
      if (slots_[i].id == id) {
        return i;
      }
    }
    return nullopt;
  }
  /** @brief The first extent of @p file that begins at @p offset or behind it, or the first one of a later file. */
  [[nodiscard]] std::size_t first_from(std::uint32_t file, std::uint32_t offset) const noexcept {
    std::size_t low = 0;
    for (std::size_t n = extent_count_; n != 0;) {
      const std::size_t half = n / 2;
      const flash_file_extent &e = extents_[low + half];
      if (e.file < file || (e.file == file && e.offset < offset)) {
        low += half + 1;
        n -= half + 1;
      } else {
        n = half;
      }
    }
    return low;
  }
  void drop_extents(std::size_t from, std::size_t to) noexcept {
    for (std::size_t i = to; i < extent_count_; ++i) {
      extents_[from + (i - to)] = extents_[i];
    }
    extent_count_ -= to - from;
  }
  /** @brief Puts it into its place, instead of what it covers. */
  [[nodiscard]] result<void> add(const flash_file_extent &e) noexcept {
    const std::size_t i = first_from(e.file, e.offset);
    std::size_t behind = i;
    while (behind < extent_count_ && extents_[behind].file == e.file && extents_[behind].offset - e.offset < e.size) {
      ++behind;
    }
    if (behind != i) {
      extents_[i] = e;
      drop_extents(i + 1, behind);
      return {};
    }
    if (extent_count_ == extents_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t k = extent_count_; k > i; --k) {
      extents_[k] = extents_[k - 1];
    }
    extents_[i] = e;
    ++extent_count_;
    return {};
  }
  [[nodiscard]] std::uint32_t end_of(std::uint32_t file) const noexcept {
    const std::size_t i = first_from(file, 0xFFFFFFFFU);
    return i != 0 && extents_[i - 1].file == file ? extents_[i - 1].offset + extents_[i - 1].size : 0;
  }
  void forget(std::uint32_t id) noexcept {
    if (const auto i = slot_of(id); i.has_value()) {
      const flash_file_slot last = slots_[slot_count_ - 1];
      slots_[*i] = last;
      --slot_count_;
    }
    const std::size_t from = first_from(id, 0);
    std::size_t to = from;
    while (to < extent_count_ && extents_[to].file == id) {
      ++to;
    }
    drop_extents(from, to);
  }

  /** @brief What is needed of the records in @p sector, or in all. */
  [[nodiscard]] std::size_t live_bytes(optional<std::size_t> sector = nullopt) const noexcept {
    const auto counts = [this, sector](std::uint32_t at) noexcept {
      return !sector.has_value() || at / shape_.sector_size == *sector;
    };
    std::size_t sum = 0;
    for (std::size_t i = 0; i < slot_count_; ++i) {
      sum += counts(slots_[i].name_at) ? padded(record_header + slots_[i].name_size) : 0U;
    }
    for (std::size_t i = 0; i < extent_count_; ++i) {
      sum += counts(extents_[i].at) ? padded(record_header + extents_[i].size) : 0U;
    }
    return sum;
  }

  // ---- reading ----

  /** @brief 0 if it is not one of ours. */
  [[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> sector_sequence(std::size_t sector) noexcept {
    array<std::byte, sector_header_size> bytes{};
    const auto good = base::read(sector * shape_.sector_size, bytes.as_span());
    if (!good) {
      return reloco::unexpected(good.error());
    }
    const bool ours = *good && load_u32(bytes.as_span()) == magic &&
                      load_u32(bytes.as_span().subspan(8)) == crc32::compute(bytes.as_span().first(8));
    return ours ? load_u32(bytes.as_span().subspan(4)) : 0U;
  }
  [[nodiscard]] static std::uint32_t header_sum(span<const std::byte> sixteen, std::uint32_t sequence) noexcept {
    array<std::byte, 4> more{};
    store_u32(more.as_span(), sequence);
    crc32 sum;
    sum.update(sixteen);
    sum.update(more.as_span());
    return sum.value();
  }
  [[nodiscard]] std::uint32_t sequence_of(std::size_t sector) const noexcept {
    return sequence_ - static_cast<std::uint32_t>((head_ + shape_.sector_count - sector) % shape_.sector_count);
  }
  /** @brief The record at @p at, if there is one; its data may be damaged. */
  [[nodiscard]] RELOCO_NOINLINE result<optional<record>> record_at(std::size_t at) noexcept {
    array<std::byte, record_header> bytes{};
    const auto good = base::read(at, bytes.as_span());
    if (!good) {
      return reloco::unexpected(good.error());
    }
    const span<const std::byte> b = bytes.as_span();
    const std::uint32_t word = load_u32(b.subspan(8));
    const record r{load_u32(b), load_u32(b.subspan(4)), word & 0xFFFFFFU, static_cast<kind>(word >> 24U),
                   load_u32(b.subspan(12))};
    if (!*good || load_u32(b.subspan(16)) != header_sum(b.first(16), sequence_of(at / shape_.sector_size)) ||
        r.size > shape_.sector_size - at % shape_.sector_size - record_header) {
      return optional<record>();
    }
    return optional<record>(r);
  }
  /** @brief Adds the data of the record at @p at to @p all; whether it is as it was written. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> add_to_sum(std::size_t at, const record &r, crc32 &all) noexcept {
    crc32 own;
    const auto good = each_piece(at + record_header, r.size, [&own, &all](span<const std::byte> piece) noexcept {
      own.update(piece);
      all.update(piece);
      return true;
    });
    if (!good || !*good) {
      return good;
    }
    return own.value() == r.sum;
  }
  [[nodiscard]] result<optional<record>> record_before_end(std::size_t at) noexcept {
    return saturating_sum(at % shape_.sector_size, record_header) <= limit() && at % shape_.sector_size != 0
               ? record_at(at)
               : result<optional<record>>(optional<record>());
  }
  [[nodiscard]] result<bool> is_good(std::size_t at) noexcept {
    const auto r = record_at(at);
    if (!r) {
      return reloco::unexpected(r.error());
    }
    if (!r->has_value()) {
      return false;
    }
    crc32 unused;
    return add_to_sum(at, **r, unused);
  }

  [[nodiscard]] result<void> ready() noexcept { return good_ ? result<void>() : load(); }

  /** @brief Fills the tables from the memory: at the beginning, and after an error. */
  [[nodiscard]] result<void> load() noexcept {
    good_ = false;
    checked_ = none;
    slot_count_ = 0;
    extent_count_ = 0;
    sequence_ = 0;
    live_ = 0;
    if (auto r = find_sectors(); !r) {
      return r;
    }
    if (live_ == shape_.sector_count) { // the newest, or the oldest, is not to be used
      const auto last = record_at(head_ * shape_.sector_size + limit());
      if (!last) {
        return reloco::unexpected(last.error());
      }
      if (!last->has_value() || (*last)->what != kind::complete) {
        head_ = sector_at(1);
        --sequence_;
      }
      --live_;
    }
    for (std::size_t age = live_; age != 0;) {
      --age;
      const auto end = replay(sector_at(age));
      if (!end) {
        return reloco::unexpected(end.error());
      }
      end_ = *end;
    }
    for (std::size_t i = 0; i < slot_count_;) {
      if (slots_[i].name_size == 0) {
        forget(slots_[i].id); // its name was damaged
        continue;
      }
      slots_[i].size = end_of(slots_[i].id);
      ++i;
    }
    full_ = live_ == 0;
    if (!full_) {
      const auto blank = is_blank(head_ * shape_.sector_size + end_, limit() - end_);
      if (!blank) {
        return reloco::unexpected(blank.error());
      }
      full_ = !*blank;
    }
    good_ = true;
    return {};
  }
  [[nodiscard]] result<void> find_sectors() noexcept {
    const std::size_t count = shape_.sector_count;
    for (std::size_t s = 0; s < count; ++s) {
      const auto sequence = sector_sequence(s);
      if (!sequence) {
        return reloco::unexpected(sequence.error());
      }
      if (*sequence > sequence_) {
        sequence_ = *sequence;
        head_ = s;
      }
    }
    for (std::size_t age = 0; age < count && age < sequence_; ++age) { // there may be a damaged one among them
      const auto sequence = sector_sequence(sector_at(age));
      if (!sequence) {
        return reloco::unexpected(sequence.error());
      }
      if (*sequence + age == sequence_) {
        live_ = age + 1;
      }
    }
    return {};
  }
  /** @brief Goes through the records of a sector; where they end: behind one that was cut short comes nothing. */
  [[nodiscard]] result<std::size_t> replay(std::size_t sector) noexcept {
    const std::size_t begin = sector * shape_.sector_size;
    std::size_t at = begin + body_offset();
    auto r = record_before_end(at);
    while (r && r->has_value()) {
      const record now = **r;
      const std::size_t next = at + padded(record_header + now.size);
      r = record_before_end(next);
      if (r && !r->has_value()) { // the last one
        crc32 unused;
        const auto good = add_to_sum(at, now, unused);
        if (!good) {
          return reloco::unexpected(good.error());
        }
        if (!*good) {
          return limit();
        }
      }
      if (auto done = apply(at, now); !done) {
        return reloco::unexpected(done.error());
      }
      at = next;
    }
    if (!r) {
      return reloco::unexpected(r.error());
    }
    return at - begin;
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> apply(std::size_t at, const record &r) noexcept {
    // A name goes on removing the file that it was taken from, so that id must not come again either.
    next_id_ = std::max(next_id_, std::max(r.file, r.what == kind::name ? r.offset : 0U) + 1U);
    if (r.what == kind::removed) {
      forget(r.file);
      return {};
    }
    if (r.what != kind::data && (r.what != kind::name || r.size > max_name)) {
      return {}; // nothing that was written here
    }
    auto i = slot_of(r.file);
    if (!i.has_value()) {
      if (slot_count_ == slots_.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      slots_[slot_count_] = flash_file_slot{r.file, 0, 0, 0, 0};
      i = slot_count_;
      ++slot_count_;
    }
    if (r.what == kind::data) {
      return add(flash_file_extent{r.file, r.offset, static_cast<std::uint32_t>(at), r.size});
    }
    crc16_ccitt_false sum;
    const auto good = each_piece(at + record_header, r.size, [&sum](span<const std::byte> piece) noexcept {
      sum.update(piece);
      return true;
    });
    if (!good) {
      return reloco::unexpected(good.error());
    }
    slots_[*i] =
        flash_file_slot{r.file, 0, static_cast<std::uint32_t>(at), static_cast<std::uint16_t>(r.size), sum.value()};
    if (r.offset != 0) {
      forget(r.offset);
    }
    return {};
  }
  // ---- writing ----

  /** @brief After an error, what is in the memory is all that counts. */
  [[nodiscard]] reloco::unexpected<error> lost(error e) noexcept {
    good_ = false;
    return reloco::unexpected(e);
  }

  [[nodiscard]] RELOCO_NOINLINE array<std::byte, record_header> header_of(const record &r) const noexcept {
    array<std::byte, record_header> bytes{};
    const span<std::byte> b = bytes.as_span();
    store_u32(b, r.file);
    store_u32(b.subspan(4), r.offset);
    store_u32(b.subspan(8), r.size | static_cast<std::uint32_t>(r.what) << 24U);
    store_u32(b.subspan(12), r.sum);
    store_u32(b.subspan(16), header_sum(b.first(16), sequence_));
    return bytes;
  }
  /** @brief Writes a record: its header, and what @p data puts. */
  template <typename Data>
  [[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> put(const record &r, Data &&data) noexcept {
    const std::size_t at = head_ * shape_.sector_size + (r.what == kind::complete ? limit() : end_);
    writer w(*this, at);
    result<void> done = w.put(header_of(r).as_span());
    if (done) {
      done = data(w);
    }
    if (done) {
      done = w.finish();
    }
    if (!done) {
      return lost(done.error());
    }
    end_ += r.what == kind::complete ? 0U : padded(record_header + r.size);
    return static_cast<std::uint32_t>(at);
  }
  [[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> write(record r, span<const std::byte> data) noexcept {
    r.sum = crc32::compute(data);
    const auto at = put(r, [data](writer &w) noexcept { return w.put(data); });
    if (!at) {
      return at;
    }
    const auto kept = is_good(*at);
    if (!kept || !*kept) {
      return lost(kept ? error::io_error : kept.error());
    }
    return at;
  }
  [[nodiscard]] result<void> write_name(flash_file f, string_view name, std::uint32_t instead_of) noexcept {
    if (name.empty() || name.size() > std::min(max_name, max_whole())) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto r = make_room(padded(record_header + name.size()), true); !r) {
      return r;
    }
    const auto at = write({f.id, instead_of, static_cast<std::uint32_t>(name.size()), kind::name, 0}, name.as_bytes());
    if (!at) {
      return reloco::unexpected(at.error());
    }
    auto i = slot_of(f.id);
    if (!i.has_value()) {
      if (f.id != next_id_) {
        return reloco::unexpected(error::bad_message); // it was damaged, and is gone
      }
      slots_[slot_count_] = flash_file_slot{f.id, 0, 0, 0, 0};
      i = slot_count_;
      ++slot_count_;
      next_id_ = f.id + 1U;
    }
    slots_[*i].name_at = *at;
    slots_[*i].name_size = static_cast<std::uint16_t>(name.size());
    slots_[*i].name_sum = sum_of(name);
    return {};
  }

  /** @brief Whether there would be fewer pieces if a sector moved. */
  [[nodiscard]] bool can_join() const noexcept {
    for (std::size_t i = 1; i < extent_count_; ++i) {
      if (are_neighbours(extents_[i - 1], extents_[i])) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] bool are_neighbours(const flash_file_extent &a, const flash_file_extent &b) const noexcept {
    return a.file == b.file && a.offset + a.size == b.offset && a.at / shape_.sector_size == b.at / shape_.sector_size;
  }
  /** @brief Makes the head have @p size bytes free. */
  [[nodiscard]] result<void> make_room(std::size_t size, bool keep_reserve) noexcept {
    for (std::size_t i = 0; keep_reserve && saturating_sum(live_bytes(), reserve(), size) >
                                                saturating_product(shape_.sector_count - 1U, capacity());
         ++i) {
      if (i == shape_.sector_count || !can_join()) {
        return reloco::unexpected(error::no_space);
      }
      if (auto r = begin_sector(); !r) {
        return r;
      }
    }
    if (full_ || saturating_sum(end_, size) > limit()) {
      bool possible = live_ + 1 < shape_.sector_count;
      for (std::size_t age = 0; age < live_ && !possible; ++age) {
        possible = capacity() - live_bytes(sector_at(age)) >= size;
      }
      if (!possible) {
        return reloco::unexpected(error::no_space);
      }
    }
    for (std::size_t i = 0; full_ || saturating_sum(end_, size) > limit(); ++i) {
      if (i > shape_.sector_count) {
        return reloco::unexpected(error::no_space);
      }
      if (auto r = begin_sector(); !r) {
        return r;
      }
    }
    return {};
  }
  /** @brief Makes the table have room, by joining pieces. */
  [[nodiscard]] result<void> free_extent() noexcept {
    for (std::size_t i = 0; i < shape_.sector_count && extent_count_ == extents_.size() && can_join(); ++i) {
      if (auto r = begin_sector(); !r) {
        return r;
      }
    }
    return extent_count_ == extents_.size() ? result<void>(reloco::unexpected(error::capacity_exceeded))
                                            : result<void>();
  }

  /** @brief Erases the sector after the newest and begins it, with what is good in the oldest one if it was the last.
   */
  [[nodiscard]] result<void> begin_sector() noexcept {
    if (sequence_ == 0xFFFFFFFFU) {
      return reloco::unexpected(error::no_space); // no flash can be erased this often
    }
    const std::size_t sector = live_ == 0 ? 0 : (head_ + 1U) % shape_.sector_count;
    checked_ = none;
    if (auto r = flash_.erase(sector); !r) {
      return lost(r.error());
    }
    if (auto r = write_sector_header(sector); !r) {
      return lost(r.error());
    }
    head_ = sector;
    ++sequence_;
    ++live_;
    end_ = body_offset();
    full_ = false;
    if (live_ < shape_.sector_count) {
      return {};
    }
    const std::size_t oldest = sector_at(live_ - 1U);
    if (auto r = move_names(oldest); !r) {
      return lost(r.error());
    }
    if (auto r = move_data(oldest); !r) {
      return lost(r.error());
    }
    if (const auto at = write({0, 0, 0, kind::complete, 0}, {}); !at) {
      return reloco::unexpected(at.error());
    }
    --live_;
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> write_sector_header(std::size_t sector) noexcept {
    array<std::byte, sector_header_size> bytes{};
    store_u32(bytes.as_span(), magic);
    store_u32(bytes.as_span().subspan(4), sequence_ + 1U);
    store_u32(bytes.as_span().subspan(8), crc32::compute(bytes.as_span().first(8)));
    writer w(*this, sector * shape_.sector_size);
    if (auto r = w.put(bytes.as_span()); !r) {
      return r;
    }
    return w.finish();
  }

  /** @brief Copies a record to the head; nothing if it is damaged. */
  [[nodiscard]] result<optional<std::uint32_t>> move(std::uint32_t from) noexcept {
    const auto good = is_good(from);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    const auto r = record_at(from);
    if (!r) {
      return reloco::unexpected(r.error());
    }
    if (!*good || !r->has_value()) {
      return optional<std::uint32_t>();
    }
    const std::uint32_t size = (*r)->size;
    const auto at = put(**r, [from, size](writer &w) noexcept { return w.copy(from + record_header, size); });
    if (!at) {
      return reloco::unexpected(at.error());
    }
    return optional<std::uint32_t>(*at);
  }
  [[nodiscard]] result<void> move_names(std::size_t sector) noexcept {
    for (std::size_t i = 0; i < slot_count_;) {
      if (slots_[i].name_at / shape_.sector_size == sector) {
        const auto at = move(slots_[i].name_at);
        if (!at) {
          return reloco::unexpected(at.error());
        }
        if (!at->has_value()) {
          forget(slots_[i].id); // nobody could find it
          continue;
        }
        slots_[i].name_at = **at;
      }
      ++i;
    }
    return {};
  }
  [[nodiscard]] result<void> move_data(std::size_t sector) noexcept {
    for (std::size_t i = 0; i < extent_count_;) {
      if (extents_[i].at / shape_.sector_size != sector) {
        ++i;
        continue;
      }
      std::size_t behind = i + 1;
      std::uint32_t size = extents_[i].size;
      while (behind < extent_count_ && are_neighbours(extents_[behind - 1], extents_[behind])) {
        size += extents_[behind].size;
        ++behind;
      }
      if (behind - i > 1) {
        const auto joined = join(i, behind, size);
        if (!joined) {
          return reloco::unexpected(joined.error());
        }
        if (*joined) {
          ++i;
          continue;
        }
      }
      const auto at = move(extents_[i].at);
      if (!at) {
        return reloco::unexpected(at.error());
      }
      if (at->has_value()) {
        extents_[i].at = **at;
        ++i;
      } else {
        drop_extents(i, i + 1); // reading says so
      }
    }
    return {};
  }
  /** @brief Writes the extents from @p i to @p behind as one, unless one of them is damaged. */
  [[nodiscard]] result<bool> join(std::size_t i, std::size_t behind, std::uint32_t size) noexcept {
    crc32 sum;
    for (std::size_t k = i; k < behind; ++k) {
      const auto r = record_at(extents_[k].at);
      if (!r) {
        return reloco::unexpected(r.error());
      }
      if (!r->has_value()) {
        return false;
      }
      const auto good = add_to_sum(extents_[k].at, **r, sum);
      if (!good || !*good) {
        return good;
      }
    }
    const span<const flash_file_extent> parts = span<const flash_file_extent>(extents_).subspan(i, behind - i);
    const record all{extents_[i].file, extents_[i].offset, size, kind::data, sum.value()};
    const auto at = put(all, [parts](writer &w) noexcept { return copy_parts(w, parts); });
    if (!at) {
      return reloco::unexpected(at.error());
    }
    extents_[i].at = *at;
    extents_[i].size = size;
    drop_extents(i + 1, behind);
    return true;
  }

  [[nodiscard]] static RELOCO_NOINLINE result<void> copy_parts(writer &w,
                                                               span<const flash_file_extent> parts) noexcept {
    for (const flash_file_extent &e : parts) {
      if (auto r = w.copy(e.at + record_header, e.size); !r) {
        return r;
      }
    }
    return {};
  }

  static constexpr std::uint32_t none = 0xFFFFFFFF;

  span<flash_file_slot> slots_;
  span<flash_file_extent> extents_; // sorted by file and offset
  std::size_t slot_count_{0};
  std::size_t extent_count_{0};
  std::size_t head_{0};       // the newest sector
  std::size_t live_{0};       // how many there are, with it
  std::size_t end_{0};        // of the records in it
  std::uint32_t sequence_{0}; // of it
  std::uint32_t next_id_{1};
  std::uint32_t checked_{none}; // the extent whose data was found to be good
  bool full_{true};             // the head is not to be used any more
  bool good_{false};            // the tables are right
};

} // namespace reloco
