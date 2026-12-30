// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flash_log.hpp
 * @brief A log in flash memory: records that survive a loss of power at any moment, the newest in place of the oldest
 * when it is full.
 *
 * @code
 * auto log = reloco::flash_log<my_flash>::open(my_flash(...));   // the driver is that of flash_store.hpp; only reads
 * auto number = log->append(event);                              // result<std::uint64_t>: 0, 1, 2...
 *
 * reloco::flash_log_position at;                                 // the oldest record; or log->find(number)
 * for (;;) {
 *   auto r = log->next(at, buffer);                              // result<optional<flash_log_entry>>
 *   if (!r || !r->has_value()) break;                            // nothing newer, for now: go on from `at` later
 *   send((*r)->number, (*r)->data);
 * }
 * @endcode
 *
 * The sectors are a ring that records are written around, so all of them wear alike. When the newest sector is full,
 * the oldest is erased, with all its records. That takes as long as the memory needs to erase, in `append`.
 *
 * - When `append` succeeds, the record is there, also after a loss of power. One that was cut short is not, and what
 *   was there before stays.
 * - Each record has the number after the one before it, also after `clear` and a restart. Some may be missing: those
 *   that were cut short, or damaged. If `next` was so slow that records went before it came to them, it goes on with
 *   the oldest that is there, and the numbers show how many are gone.
 * - To send a log somewhere, keep the number after the last record that was received in a `flash_store`, and begin
 *   with `find(number)` after a restart.
 * - The program size (1 to 32 bytes, a power of two) is what the memory programs at once. The log programs each such
 *   unit once between two erases, as memory with error correction demands.
 * - A record takes 8 bytes more than it has, rounded up to the program size, and is in one sector. Records have
 *   CRCs.
 * - Sectors that hold something else are taken for unused ones, and erased when it is their turn.
 *
 * The log allocates nothing, and has nothing of the records in memory. It owns the flash, which may be an object that
 * refers to the driver. For several threads, put it into a `guarded_mutex`.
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

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief Where `next` goes on. It stays good whatever happens to the log. */
struct flash_log_position {
  std::uint32_t sequence{0}; ///< Of the sector; the log knows what to do if it is gone.
  std::size_t offset{0};
  std::uint64_t number{0}; ///< Of the record that is there, or that will be.
};

/** @brief A record as `next` gives it. */
struct RELOCO_POINTER flash_log_entry {
  std::uint64_t number{0};
  std::size_t size{0};          ///< Of the whole record.
  span<const std::byte> data{}; ///< As much of it as there was room for.
};

/** @brief Numbered records in a flash memory; see the file comment. If the memory's error correction finds damage,
 * `read` fails with `error::bad_message`, and the log takes it for a damaged record. Any other error is passed on. */
template <typename Flash> class flash_log : detail::flash_access<Flash> {
  using base = detail::flash_access<Flash>;

public:
  static constexpr std::size_t max_program_size = base::max_program_size;

  /** @brief Looks for the newest record. Reads only; `invalid_argument` if the geometry cannot be used. */
  [[nodiscard]] static result<flash_log> open(Flash flash) noexcept {
    flash_log out(std::move(flash));
    if (!out.is_possible() ||
        out.shape_.sector_size < saturating_sum(out.body_offset(), out.padded(record_header + 1))) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto r = out.find_head(); !r) {
      return reloco::unexpected(r.error());
    }
    return out;
  }

  /** @brief Writes a record of 1 to `max_record` bytes; its number. `invalid_argument` if it is empty,
   * `message_too_large` if it has more, `io_error` if the memory did not keep it. */
  [[nodiscard]] result<std::uint64_t> append(span<const std::byte> data) noexcept {
    if (data.empty() || data.size() > max_record()) {
      return reloco::unexpected(data.empty() ? error::invalid_argument : error::message_too_large);
    }
    const std::size_t size = padded(record_header + data.size());
    if (live_ == 0 || full_ || shape_.sector_size - end_ < size) {
      if (auto r = begin_sector(); !r) {
        return reloco::unexpected(r.error());
      }
    }
    const std::uint64_t number = next_;
    ++next_;      // also if this fails: it may be there nevertheless
    full_ = true; // unless all goes well
    if (auto r = write(head_ * shape_.sector_size + end_, data); !r) {
      return reloco::unexpected(r.error());
    }
    full_ = false;
    kept_ = true;
    end_ += size;
    return number;
  }

  /** @brief Copies the record at @p at, or the first one after it that is there, into @p out, and moves @p at behind
   * it. Nothing if there is none yet. If @p out is too small, `size` says so. */
  [[nodiscard]] result<optional<flash_log_entry>> next(flash_log_position &at,
                                                       span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    for (;;) {
      const auto found = seek(at);
      if (!found) {
        return reloco::unexpected(found.error());
      }
      if (!found->has_value()) {
        return optional<flash_log_entry>();
      }
      const record r = **found;
      const std::uint64_t number = at.number;
      const auto good = copy(r, out);
      if (!good) {
        return reloco::unexpected(good.error());
      }
      step(at, r);
      if (*good) {
        flash_log_entry entry;
        entry.number = number;
        entry.size = r.size;
        entry.data = out.first(std::min(out.size(), r.size));
        return optional<flash_log_entry>(entry);
      }
    }
  }

  /** @brief Where the record @p number is, or if it is gone, the oldest after it; for a number that is not there yet,
   * the end. */
  [[nodiscard]] result<flash_log_position> find(std::uint64_t number) noexcept {
    flash_log_position at;
    for (std::size_t age = live_; age != 0;) { // the last sector that begins with it or before
      --age;
      const auto sector = sector_header(sector_at(age));
      if (!sector) {
        return reloco::unexpected(sector.error());
      }
      if (sector->sequence == 0) {
        continue; // damaged since it was found
      }
      if (at.sequence != 0 && sector->first > number) {
        break;
      }
      at = beginning(*sector);
    }
    while (at.number < number) {
      const auto found = seek(at);
      if (!found) {
        return reloco::unexpected(found.error());
      }
      if (!found->has_value()) {
        break;
      }
      if (at.number < number) {
        step(at, **found);
      }
    }
    return at;
  }

  /** @brief The number that the next record gets. */
  [[nodiscard]] std::uint64_t next_number() const noexcept { return next_; }
  /** @brief The most bytes in a record: 65534, or what a sector has room for. */
  [[nodiscard]] std::size_t max_record() const noexcept {
    return std::min<std::size_t>(0xFFFE, shape_.sector_size - body_offset() - record_header);
  }
  /** @brief How often a sector was begun, for an estimate of the wear: divide by the number of sectors. */
  [[nodiscard]] std::size_t sectors_begun() const noexcept { return sequence_; }

  /** @brief Erases all records; numbers go on. If the power goes, the newest of them may still be there. */
  [[nodiscard]] result<void> clear() noexcept {
    if (live_ == 0) {
      return {};
    }
    if (auto r = begin_sector(); !r) { // which knows the next number
      return r;
    }
    for (; live_ > 1; --live_) {
      if (auto r = flash_.erase(sector_at(live_ - 1U)); !r) {
        return r;
      }
    }
    return {};
  }

  /** @brief Ends the log and gives the flash back. */
  [[nodiscard]] Flash into_flash() && noexcept { return std::move(flash_); }

private:
  // In a sector: 20 bytes, padded: "rlg1", its sequence number, the number of its first record (8 bytes), and the
  // CRC-32 of these. Then records, each padded: the size (2 bytes), the CRC-16 of the size and the sector's sequence
  // number, the CRC-32 of the data, the data. Numbers have their lowest byte first.
  static constexpr std::size_t sector_header_size = 20;
  static constexpr std::size_t record_header = 8;
  static constexpr std::uint32_t magic = 0x31676C72;

  struct sector_info {
    std::uint32_t sequence{0}; // 0: not one of the log
    std::uint64_t first{0};
  };
  struct record {
    std::size_t data_at;
    std::size_t size;
    std::uint32_t sum;
  };

  using base::each_piece;
  using base::equals;
  using base::flash_;
  using base::is_blank;
  using base::load_u32;
  using base::padded;
  using base::read;
  using base::shape_;
  using base::store_u32;
  using writer = typename base::writer;

  explicit flash_log(Flash flash) noexcept : base(std::move(flash)) {}

  [[nodiscard]] std::size_t body_offset() const noexcept { return padded(sector_header_size); }
  [[nodiscard]] std::size_t sector_at(std::size_t age) const noexcept {
    return (head_ + shape_.sector_count - age) % shape_.sector_count;
  }
  [[nodiscard]] flash_log_position beginning(const sector_info &sector) const noexcept {
    return {sector.sequence, body_offset(), sector.first};
  }
  void step(flash_log_position &at, const record &r) const noexcept {
    at.offset += padded(record_header + r.size);
    ++at.number;
  }

  // ---- reading ----

  [[nodiscard]] RELOCO_NOINLINE result<sector_info> sector_header(std::size_t sector) noexcept {
    array<std::byte, sector_header_size> bytes{};
    const auto good = read(sector * shape_.sector_size, bytes.as_span());
    if (!good) {
      return reloco::unexpected(good.error());
    }
    sector_info out;
    if (*good && load_u32(bytes.as_span()) == magic &&
        load_u32(bytes.as_span().subspan(16)) == crc32::compute(bytes.as_span().first(16))) {
      out.sequence = load_u32(bytes.as_span().subspan(4));
      out.first = load_u32(bytes.as_span().subspan(8)) | std::uint64_t{load_u32(bytes.as_span().subspan(12))} << 32U;
    }
    return out;
  }

  /** @brief The CRC of a record's header. */
  [[nodiscard]] static std::uint16_t header_sum(std::size_t size, std::uint32_t sequence) noexcept {
    array<std::byte, 6> bytes{static_cast<std::byte>(size & 0xFFU), static_cast<std::byte>(size >> 8U)};
    store_u32(bytes.as_span().subspan(2), sequence);
    return crc16_ccitt_false::compute(bytes.as_span());
  }
  /** @brief The record at @p offset in @p sector, if there is one; its data may be damaged. */
  [[nodiscard]] RELOCO_NOINLINE result<optional<record>> record_at(std::size_t sector, std::uint32_t sequence,
                                                                   std::size_t offset) noexcept {
    if (shape_.sector_size - offset <= record_header) {
      return optional<record>();
    }
    const std::size_t at = sector * shape_.sector_size + offset;
    array<std::byte, record_header> bytes{};
    const auto good = read(at, bytes.as_span());
    if (!good) {
      return reloco::unexpected(good.error());
    }
    const std::uint32_t head = load_u32(bytes.as_span());
    const std::size_t size = head & 0xFFFFU;
    if (!*good || size == 0 || size > shape_.sector_size - offset - record_header || size > max_record() ||
        head >> 16U != header_sum(size, sequence)) {
      return optional<record>();
    }
    return optional<record>(record{at + record_header, size, load_u32(bytes.as_span().subspan(4))});
  }

  /** @brief Moves @p at to the next record, in another sector if need be. */
  [[nodiscard]] result<optional<record>> seek(flash_log_position &at) noexcept {
    while (live_ != 0) {
      const std::uint32_t oldest = sequence_ - static_cast<std::uint32_t>(live_ - 1U);
      std::uint32_t enter = 0;
      if (at.sequence < oldest || at.sequence > sequence_) {
        enter = oldest;
      } else {
        const std::size_t end = at.sequence == sequence_ ? end_ : shape_.sector_size;
        if (at.offset < end) {
          const auto r = record_at(sector_at(sequence_ - at.sequence), at.sequence, at.offset);
          if (!r || r->has_value()) {
            return r;
          }
        }
        if (at.sequence == sequence_) {
          return optional<record>();
        }
        enter = at.sequence + 1U;
      }
      const auto sector = sector_header(sector_at(sequence_ - enter));
      if (!sector) {
        return reloco::unexpected(sector.error());
      }
      // If its header was damaged since, its records have no numbers: on to the next one.
      at = sector->sequence == enter ? beginning(*sector) : flash_log_position{enter, shape_.sector_size, at.number};
    }
    return optional<record>();
  }

  /** @brief Copies what fits of the data; false if it is damaged. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> copy(const record &r, span<std::byte> out) noexcept {
    const std::size_t fits = std::min(out.size(), r.size);
    const auto good = read(r.data_at, out.first(fits));
    if (!good || !*good) {
      return good;
    }
    crc32 sum;
    sum.update(span<const std::byte>(out.first(fits)));
    const auto rest = each_piece(r.data_at + fits, r.size - fits, [&sum](span<const std::byte> piece) noexcept {
      sum.update(piece);
      return true;
    });
    if (!rest || !*rest) {
      return rest;
    }
    return sum.value() == r.sum;
  }

  [[nodiscard]] result<void> find_head() noexcept {
    std::uint64_t first = 0;
    for (std::size_t s = 0; s < shape_.sector_count; ++s) {
      const auto sector = sector_header(s);
      if (!sector) {
        return reloco::unexpected(sector.error());
      }
      if (sector->sequence > sequence_) {
        sequence_ = sector->sequence;
        first = sector->first;
        head_ = s;
      }
    }
    if (sequence_ == 0) {
      return {}; // never used
    }
    for (live_ = 1; live_ < shape_.sector_count; ++live_) { // the sectors before it, as far as they belong together
      const auto sector = sector_header(sector_at(live_));
      if (!sector) {
        return reloco::unexpected(sector.error());
      }
      if (sector->sequence == 0 || sector->sequence + live_ != sequence_) {
        break;
      }
    }
    next_ = first;
    end_ = body_offset();
    for (;;) {
      const auto r = record_at(head_, sequence_, end_);
      if (!r) {
        return reloco::unexpected(r.error());
      }
      if (!r->has_value()) {
        break;
      }
      if (!kept_) {
        const auto good = copy(**r, {});
        if (!good) {
          return reloco::unexpected(good.error());
        }
        kept_ = *good;
      }
      // If the data was cut short, what comes behind it is untouched all the same.
      end_ += padded(record_header + (*r)->size);
      ++next_;
    }
    const auto blank = is_blank(head_ * shape_.sector_size + end_, shape_.sector_size - end_);
    if (!blank) {
      return reloco::unexpected(blank.error());
    }
    full_ = !*blank; // a record was cut short in its header, so nobody knows how far it went
    return {};
  }

  // ---- writing ----

  /** @brief Erases the oldest sector, or one that was not used, and makes it the newest. */
  [[nodiscard]] RELOCO_NOINLINE result<void> begin_sector() noexcept {
    if (sequence_ == 0xFFFFFFFFU) {
      return reloco::unexpected(error::no_space); // no flash can be erased this often
    }
    if (live_ > 1 && !kept_) { // the newest has nothing: use it again, or the oldest would go for nothing
      head_ = sector_at(1);
      --sequence_;
      --live_;
      end_ = shape_.sector_size;
      full_ = true;
      kept_ = true;
    }
    const std::size_t sector = live_ == 0 ? 0 : (head_ + 1U) % shape_.sector_count;
    live_ -= live_ == shape_.sector_count ? 1U : 0U;
    if (auto r = flash_.erase(sector); !r) {
      return r;
    }
    array<std::byte, sector_header_size> bytes{};
    store_u32(bytes.as_span(), magic);
    store_u32(bytes.as_span().subspan(4), sequence_ + 1U);
    store_u32(bytes.as_span().subspan(8), static_cast<std::uint32_t>(next_ & 0xFFFFFFFFU));
    store_u32(bytes.as_span().subspan(12), static_cast<std::uint32_t>(next_ >> 32U));
    store_u32(bytes.as_span().subspan(16), crc32::compute(bytes.as_span().first(16)));
    if (auto r = put(sector * shape_.sector_size, bytes.as_span(), {}); !r) {
      return r;
    }
    head_ = sector;
    ++sequence_;
    ++live_;
    end_ = body_offset();
    full_ = false;
    kept_ = false;
    return {};
  }

  [[nodiscard]] result<void> write(std::size_t at, span<const std::byte> data) noexcept {
    array<std::byte, record_header> bytes{};
    store_u32(bytes.as_span(),
              static_cast<std::uint32_t>(data.size()) | std::uint32_t{header_sum(data.size(), sequence_)} << 16U);
    store_u32(bytes.as_span().subspan(4), crc32::compute(data));
    return put(at, bytes.as_span(), data);
  }
  /** @brief Writes one after the other, and checks that they are there. */
  [[nodiscard]] result<void> put(std::size_t at, span<const std::byte> head, span<const std::byte> data) noexcept {
    if (auto r = program(at, head, data); !r) {
      return r;
    }
    auto same = equals(at, head);
    if (same && *same) {
      same = equals(at + head.size(), data);
    }
    if (!same) {
      return reloco::unexpected(same.error());
    }
    return *same ? result<void>() : result<void>(reloco::unexpected(error::io_error));
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> program(std::size_t at, span<const std::byte> head,
                                                     span<const std::byte> data) noexcept {
    writer w(*this, at);
    if (auto r = w.put(head); !r) {
      return r;
    }
    if (auto r = w.put(data); !r) {
      return r;
    }
    return w.finish();
  }

  std::size_t head_{0};       // the newest sector
  std::uint32_t sequence_{0}; // its number; 0 before the first
  std::size_t live_{0};       // how many sectors have records
  std::size_t end_{0};        // where the records in head_ end
  std::uint64_t next_{0};     // the number of the next record
  bool full_{false};          // nothing more can be written in head_
  bool kept_{false};          // head_ has a record
};

} // namespace reloco
