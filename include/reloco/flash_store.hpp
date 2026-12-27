// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file flash_store.hpp
 * @brief Settings in flash memory: values under short names, which survive a loss of power at any moment.
 *
 * @code
 * struct my_flash {                                                // what the store needs of the driver
 *   reloco::flash_geometry geometry() const noexcept;              // {sector size, how many, program size}
 *   reloco::result<void> read(std::size_t at, reloco::span<std::byte> out) noexcept;
 *   reloco::result<void> program(std::size_t at, reloco::span<const std::byte> data) noexcept;
 *   reloco::result<void> erase(std::size_t sector) noexcept;
 * };
 *
 * auto store = reloco::flash_store<my_flash>::open(my_flash(...));    // only reads
 * (void)store->put("wifi.ssid", ssid.as_bytes());
 * auto size = store->get("wifi.ssid", buffer);                        // result<std::size_t>; not_found if never put
 * (void)store->remove("wifi.ssid");
 * @endcode
 *
 * The sectors are a ring that new values are written around, so all of them wear alike. One is always spare: when the
 * newest is full, the store erases the spare one, copies what is still in use from the oldest into it, and writes its
 * header last. Until that header is there, the sector does not count and everything is as before; from then on, the
 * oldest is the spare one. So a value is, after a loss of power, either the one before `put` or the new one, and other
 * values are not touched. The same goes for a `put` that fails.
 *
 * - The program size (1 to 32 bytes, a power of two) is what the memory programs at once. The store programs each such
 *   unit once between two erases, as memory with error correction demands.
 * - Two sectors are enough. What is in use should be well below what all but one hold: the fuller the store is, the
 * more often it has to erase. A value fits if, after all the copying, there is a sector with room for it: `no_space` if
 *   not. A value being replaced counts until then. `remove` always has room.
 * - Putting the value that is already there writes nothing.
 * - There is no index in memory: `get` reads through the names in all sectors. This is for tens or hundreds of
 * settings.
 * - Values have a CRC. A damaged one is skipped, which shows the one before it, if it is still there.
 * - Sectors that hold something else are taken for unused ones, and erased when it is their turn.
 *
 * The store allocates nothing. It owns the flash, which may be an object that refers to the driver. For several
 * threads, put it into a `guarded_mutex`.
 */

#include "array.hpp"
#include "crc.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief How a flash memory is divided. */
struct flash_geometry {
  std::size_t sector_size{0};  ///< The bytes that are erased together.
  std::size_t sector_count{0}; ///< 2 at least. The store uses all of them.
  std::size_t program_size{1}; ///< The bytes that are programmed together; `program` gets multiples of it.
  std::byte erased{0xFF};      ///< What erased memory reads as.
};

/**
 * @brief Named values in a flash memory; see the file comment.
 *
 * `Flash` has the four functions shown there. Offsets count from the beginning of the first sector. `read` may be of
 * any size at any offset; if error correction finds damage, it fails with `error::bad_message`, which the store takes
 * for a damaged value and goes on. Any other error is passed on.
 */
template <typename Flash> class flash_store {
public:
  static constexpr std::size_t max_name = 64;
  static constexpr std::size_t max_program_size = 32;

  /** @brief Looks for the newest values. Reads only; `invalid_argument` if the geometry cannot be used. */
  [[nodiscard]] static result<flash_store> open(Flash flash) noexcept {
    flash_store out(std::move(flash));
    if (!out.usable()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (auto r = out.find_head(); !r) {
      return reloco::unexpected(r.error());
    }
    return out;
  }

  /** @brief Copies the value of @p name into @p out; its size. `not_found` if there is none, `capacity_exceeded` if
   * @p out is too small. */
  [[nodiscard]] result<std::size_t> get(string_view name, span<std::byte> out) noexcept {
    const auto found = find(name);
    if (!found) {
      return reloco::unexpected(found.error());
    }
    if (!found->has_value()) {
      return reloco::unexpected(error::not_found);
    }
    const record &r = **found;
    if (r.value_size > out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (auto done = flash_.read(r.value_at(), out.first(r.value_size)); !done) {
      return reloco::unexpected(done.error());
    }
    return r.value_size;
  }

  /** @brief The size of the value of @p name, or nothing if there is none. */
  [[nodiscard]] result<optional<std::size_t>> size_of(string_view name) noexcept {
    const auto found = find(name);
    if (!found) {
      return reloco::unexpected(found.error());
    }
    return found->has_value() ? optional<std::size_t>((*found)->value_size) : optional<std::size_t>();
  }

  /**
   * @brief Sets the value of @p name, of 1 to `max_name` bytes. `invalid_argument` for other names, `message_too_large`
   * if the value is larger than `max_value`, `no_space` if there is no room. `io_error` if the memory does not read as
   * what was written; the next `put` tries another sector.
   */
  [[nodiscard]] result<void> put(string_view name, span<const std::byte> value) noexcept {
    if (name.empty() || name.size() > max_name) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (value.size() > max_value(name.size())) {
      return reloco::unexpected(error::message_too_large);
    }
    const auto old = find(name);
    if (!old) {
      return reloco::unexpected(old.error());
    }
    if (old->has_value() && (*old)->value_size == value.size()) {
      const auto same = equals((*old)->value_at(), value);
      if (!same) {
        return reloco::unexpected(same.error());
      }
      if (*same) {
        return {};
      }
    }
    if (auto r = make_room(record_size(name.size(), value.size()) + reserve()); !r) {
      return r;
    }
    return append(kind::value, name, value);
  }

  /** @brief Removes @p name; whether it was there. */
  [[nodiscard]] result<bool> remove(string_view name) noexcept {
    const auto old = find(name);
    if (!old) {
      return reloco::unexpected(old.error());
    }
    if (!old->has_value()) {
      return false;
    }
    if (auto r = make_room(record_size(name.size(), 0)); !r) {
      return reloco::unexpected(r.error());
    }
    if (auto r = append(kind::removed, name, {}); !r) {
      return reloco::unexpected(r.error());
    }
    return true;
  }

  /** @brief Calls @p f(string_view name, std::size_t size) for each value, in no particular order. */
  template <typename F> [[nodiscard]] result<void> for_each(F &&f) noexcept {
    for (std::size_t age = 0; age < live_; ++age) {
      auto r = each_in_use(age, [&f](flash_store &, const record &found, string_view name) noexcept -> result<void> {
        f(name, found.value_size);
        return {};
      });
      if (!r) {
        return r;
      }
    }
    return {};
  }

  /** @brief The largest value that a name of @p name_size bytes can have. */
  [[nodiscard]] std::size_t max_value(std::size_t name_size) const noexcept {
    const std::size_t room = shape_.sector_size - body_offset() - reserve();
    const std::size_t whole = room - room % shape_.program_size;
    return std::min<std::size_t>(whole - header_size - name_size, 0xFFFF);
  }

  /** @brief How many times a sector has been begun; divided by the number of sectors, how often each was erased. */
  [[nodiscard]] std::size_t sectors_begun() const noexcept { return sequence_; }

  /** @brief Ends the store and gives the flash back. */
  [[nodiscard]] Flash into_flash() && noexcept { return std::move(flash_); }

private:
  // In a sector: 12 bytes, padded: "rkv1", its sequence number, and the CRC of both. Then records, each padded: the
  // kind, the size of the name, that of the value (2 bytes), the CRC of name and value, the CRC of these 8 bytes, the
  // name, the value. Numbers have their lowest byte first.
  static constexpr std::size_t header_size = 12;
  static constexpr std::uint32_t magic = 0x31766B72;
  using header_bytes = array<std::byte, header_size>;

  enum class kind : std::uint8_t { value = 0x5A, removed = 0xA5 };

  struct record {
    std::size_t at;
    kind what;
    std::size_t name_size;
    std::size_t value_size;
    std::uint32_t sum;

    [[nodiscard]] std::size_t name_at() const noexcept { return at + header_size; }
    [[nodiscard]] std::size_t value_at() const noexcept { return at + header_size + name_size; }
  };

  /** @brief Programs a stream of bytes in whole units, each once. */
  class RELOCO_POINTER writer {
  public:
    writer(flash_store &store RELOCO_LIFETIMEBOUND, std::size_t at) noexcept : store_(store), at_(at) {}

    [[nodiscard]] result<void> put(span<const std::byte> data) noexcept {
      while (!data.empty()) {
        const std::size_t n = std::min(data.size(), unit_.size() - size_);
        unit_.as_span().subspan(size_, n).copy_from(data.first(n));
        size_ += n;
        data = data.subspan(n);
        if (size_ == unit_.size()) {
          if (auto r = flush(); !r) {
            return r;
          }
        }
      }
      return {};
    }
    [[nodiscard]] result<void> copy(std::size_t from, std::size_t size) noexcept {
      array<std::byte, max_program_size> part{};
      for (std::size_t done = 0; done < size;) {
        const span<std::byte> piece = part.as_span().first(std::min(size - done, part.size()));
        if (auto r = store_.flash_.read(from + done, piece); !r) {
          return r;
        }
        if (auto r = put(piece); !r) {
          return r;
        }
        done += piece.size();
      }
      return {};
    }
    /** @brief Fills the last unit up. */
    [[nodiscard]] result<void> finish() noexcept {
      while (size_ % store_.shape_.program_size != 0) {
        unit_[size_] = store_.shape_.erased;
        ++size_;
      }
      return size_ == 0 ? result<void>() : flush();
    }

  private:
    [[nodiscard]] result<void> flush() noexcept {
      auto r = store_.flash_.program(at_, span<const std::byte>(unit_.as_span()).first(size_));
      at_ += size_;
      size_ = 0;
      return r;
    }

    flash_store &store_;
    std::size_t at_;
    std::size_t size_{0};
    array<std::byte, max_program_size> unit_{}; // a multiple of any program size
  };

  explicit flash_store(Flash flash) noexcept : flash_(std::move(flash)), shape_(flash_.geometry()) {}

  // ---- sizes ----

  [[nodiscard]] bool usable() const noexcept {
    const std::size_t unit = shape_.program_size;
    if (unit == 0 || unit > max_program_size || (unit & (unit - 1U)) != 0 || shape_.sector_count < 2 ||
        shape_.sector_size % unit != 0) {
      return false;
    }
    return shape_.sector_size >= body_offset() + 2U * reserve(); // so that any name can have a value
  }
  [[nodiscard]] std::size_t padded(std::size_t size) const noexcept {
    return (size + shape_.program_size - 1U) & ~(shape_.program_size - 1U);
  }
  [[nodiscard]] std::size_t body_offset() const noexcept { return padded(header_size); }
  [[nodiscard]] std::size_t record_size(std::size_t name, std::size_t value) const noexcept {
    return padded(header_size + name + value);
  }
  /** @brief What `put` leaves free in each sector, so that `remove` has room. */
  [[nodiscard]] std::size_t reserve() const noexcept { return record_size(max_name, 0); }
  [[nodiscard]] std::size_t sector_at(std::size_t age) const noexcept {
    return (head_ + shape_.sector_count - age) % shape_.sector_count;
  }

  // ---- reading ----

  static void store_u32(span<std::byte> out, std::uint32_t v) noexcept {
    for (std::size_t i = 0; i < 4; ++i) {
      out[i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
    }
  }
  [[nodiscard]] static std::uint32_t load_u32(span<const std::byte> in) noexcept {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      v |= std::to_integer<std::uint32_t>(in[i]) << (8U * i);
    }
    return v;
  }
  /** @brief Ends the 12 bytes with the CRC of the first 8. */
  static void seal(header_bytes &bytes) noexcept {
    store_u32(bytes.as_span().subspan(8), crc32::compute(bytes.as_span().first(8)));
  }

  /** @brief Reads; false if the memory says that this is damaged. */
  [[nodiscard]] result<bool> read(std::size_t at, span<std::byte> out) noexcept {
    if (auto r = flash_.read(at, out); !r) {
      if (r.error() == error::bad_message) {
        return false;
      }
      return reloco::unexpected(r.error());
    }
    return true;
  }
  /** @brief Reads 12 bytes that `seal` ended; false if they are not. */
  [[nodiscard]] result<bool> read_sealed(std::size_t at, header_bytes &out) noexcept {
    const auto good = read(at, out.as_span());
    if (!good || !*good) {
      return good;
    }
    return load_u32(out.as_span().subspan(8)) == crc32::compute(out.as_span().first(8));
  }

  /** @brief Calls @p f(bytes) for pieces of the memory while it returns true; whether it always did, and all of it
   * could be read. */
  template <typename F> [[nodiscard]] result<bool> each_piece(std::size_t at, std::size_t size, F &&f) noexcept {
    array<std::byte, 32> part{};
    while (size != 0) {
      const span<std::byte> piece = part.as_span().first(std::min(size, part.size()));
      const auto good = read(at, piece);
      if (!good || !*good) {
        return good;
      }
      if (!f(span<const std::byte>(piece))) {
        return false;
      }
      at += piece.size();
      size -= piece.size();
    }
    return true;
  }
  [[nodiscard]] result<bool> equals(std::size_t at, span<const std::byte> wanted) noexcept {
    return each_piece(at, wanted.size(), [&wanted](span<const std::byte> piece) noexcept {
      const bool same = std::equal(piece.begin(), piece.end(), wanted.begin());
      wanted = wanted.subspan(piece.size());
      return same;
    });
  }
  [[nodiscard]] result<bool> intact(const record &r) noexcept {
    crc32 sum;
    const auto good = each_piece(r.name_at(), r.name_size + r.value_size, [&sum](span<const std::byte> piece) noexcept {
      sum.update(piece);
      return true;
    });
    if (!good || !*good) {
      return good;
    }
    return sum.value() == r.sum;
  }

  /** @brief The record at @p offset of @p sector; nothing if the records end before it. */
  [[nodiscard]] result<optional<record>> record_at(std::size_t sector, std::size_t offset) noexcept {
    const std::size_t end = sector == head_ ? end_ : shape_.sector_size;
    if (offset > end || end - offset < header_size) {
      return optional<record>();
    }
    header_bytes bytes{};
    const std::size_t at = sector * shape_.sector_size + offset;
    const auto good = read_sealed(at, bytes);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    const auto what = static_cast<kind>(bytes[0]);
    const record out{at, what, std::to_integer<std::size_t>(bytes[1]),
                     std::to_integer<std::size_t>(bytes[2]) | std::to_integer<std::size_t>(bytes[3]) << 8U,
                     load_u32(bytes.as_span().subspan(4))};
    if (!*good || (what != kind::value && what != kind::removed) || out.name_size == 0 || out.name_size > max_name ||
        record_size(out.name_size, out.value_size) > end - offset) {
      return optional<record>();
    }
    return optional<record>(out);
  }

  /** @brief The newest record of @p name that is intact, among those after @p offset in the sector of @p age and those
   * in newer sectors. */
  [[nodiscard]] result<optional<record>> newest(string_view name, std::size_t age, std::size_t offset) noexcept {
    for (std::size_t at = 0; at <= age; ++at) { // from the newest sector on
      optional<record> found;
      for (std::size_t next = at == age ? offset : body_offset();;) {
        const auto r = record_at(sector_at(at), next);
        if (!r) {
          return r;
        }
        if (!r->has_value()) {
          break;
        }
        const record &seen = **r;
        next += record_size(seen.name_size, seen.value_size);
        if (seen.name_size != name.size()) {
          continue;
        }
        auto good = equals(seen.name_at(), name.as_bytes());
        if (good && *good) {
          good = intact(seen);
        }
        if (!good) {
          return reloco::unexpected(good.error());
        }
        if (*good) {
          found = seen;
        }
      }
      if (found.has_value()) {
        return found;
      }
    }
    return optional<record>();
  }
  [[nodiscard]] result<optional<record>> find(string_view name) noexcept {
    if (live_ == 0 || name.empty() || name.size() > max_name) {
      return optional<record>();
    }
    auto found = newest(name, live_ - 1U, body_offset());
    if (found && found->has_value() && (*found)->what == kind::removed) {
      return optional<record>();
    }
    return found;
  }

  /** @brief Calls @p f(*this, record, name) for the values in the sector of @p age that nothing newer replaced. */
  template <typename F> [[nodiscard]] result<void> each_in_use(std::size_t age, F &&f) noexcept {
    array<std::byte, max_name> storage{};
    for (std::size_t next = body_offset();;) {
      const auto r = record_at(sector_at(age), next);
      if (!r) {
        return reloco::unexpected(r.error());
      }
      if (!r->has_value()) {
        return {};
      }
      const record &seen = **r;
      next += record_size(seen.name_size, seen.value_size);
      if (seen.what != kind::value) {
        continue;
      }
      auto good = intact(seen);
      const span<std::byte> bytes = storage.as_span().first(seen.name_size);
      if (good && *good) {
        good = read(seen.name_at(), bytes);
      }
      if (!good) {
        return reloco::unexpected(good.error());
      }
      if (!*good) {
        continue;
      }
      const string_view name = string_view::from_bytes(bytes);
      const auto newer = newest(name, age, next);
      if (!newer) {
        return reloco::unexpected(newer.error());
      }
      if (!newer->has_value()) {
        if (auto done = f(*this, seen, name); !done) {
          return done;
        }
      }
    }
  }

  // ---- sectors ----

  /** @brief The sequence number of @p sector, or 0 if it has none. */
  [[nodiscard]] result<std::uint32_t> sequence_of(std::size_t sector) noexcept {
    header_bytes bytes{};
    const auto good = read_sealed(sector * shape_.sector_size, bytes);
    if (!good) {
      return reloco::unexpected(good.error());
    }
    return *good && load_u32(bytes.as_span()) == magic ? load_u32(bytes.as_span().subspan(4)) : 0U;
  }

  [[nodiscard]] result<void> find_head() noexcept {
    for (std::size_t s = 0; s < shape_.sector_count; ++s) {
      const auto sequence = sequence_of(s);
      if (!sequence) {
        return reloco::unexpected(sequence.error());
      }
      if (*sequence > sequence_) {
        sequence_ = *sequence;
        head_ = s;
      }
    }
    if (sequence_ == 0) {
      return {}; // never used
    }
    // The sectors before it, as far as they belong together. The last one is spare, whatever is in it.
    for (live_ = 1; live_ < shape_.sector_count - 1U; ++live_) {
      const auto sequence = sequence_of(sector_at(live_));
      if (!sequence) {
        return reloco::unexpected(sequence.error());
      }
      if (*sequence == 0 || *sequence + live_ != sequence_) {
        break;
      }
    }
    end_ = shape_.sector_size;
    std::size_t end = body_offset();
    for (;;) {
      const auto r = record_at(head_, end);
      if (!r) {
        return reloco::unexpected(r.error());
      }
      if (!r->has_value()) {
        break;
      }
      end += record_size((*r)->name_size, (*r)->value_size);
    }
    // If something was being written when the power went, nothing more can be written in this sector.
    const auto blank = each_piece(head_ * shape_.sector_size + end, shape_.sector_size - end,
                                  [erased = shape_.erased](span<const std::byte> piece) noexcept {
                                    return std::all_of(piece.begin(), piece.end(),
                                                       [erased](std::byte b) noexcept { return b == erased; });
                                  });
    if (!blank) {
      return reloco::unexpected(blank.error());
    }
    full_ = !*blank;
    end_ = end;
    return {};
  }

  /** @brief Begins sectors until the newest has @p size bytes left. Erases nothing if that would not help. */
  [[nodiscard]] result<void> make_room(std::size_t size) noexcept {
    if (has_room(size)) {
      return {};
    }
    if (live_ == shape_.sector_count - 1U) {
      bool will_fit = false;
      for (std::size_t age = live_; age != 0 && !will_fit;) {
        --age;
        std::size_t used = body_offset();
        auto r =
            each_in_use(age, [&used](flash_store &self, const record &found, string_view) noexcept -> result<void> {
              used += self.record_size(found.name_size, found.value_size);
              return {};
            });
        if (!r) {
          return r;
        }
        will_fit = shape_.sector_size - used >= size;
      }
      if (!will_fit) {
        return reloco::unexpected(error::no_space);
      }
    }
    while (!has_room(size)) {
      if (auto r = begin_sector(); !r) {
        return r;
      }
    }
    return {};
  }
  [[nodiscard]] bool has_room(std::size_t size) const noexcept {
    return live_ != 0 && !full_ && shape_.sector_size - end_ >= size;
  }

  /** @brief Makes the spare sector the newest, with what is in use in the oldest, which becomes the spare one. */
  [[nodiscard]] result<void> begin_sector() noexcept {
    if (sequence_ == 0xFFFFFFFFU) {
      return reloco::unexpected(error::no_space); // no flash can be erased this often
    }
    const std::size_t sector = live_ == 0 ? 0 : (head_ + 1U) % shape_.sector_count;
    const std::size_t begin = sector * shape_.sector_size;
    if (auto r = flash_.erase(sector); !r) {
      return r;
    }
    std::size_t end = body_offset();
    const bool all_live = live_ == shape_.sector_count - 1U;
    if (all_live) {
      auto r = each_in_use(live_ - 1U,
                           [begin, &end](flash_store &self, const record &found, string_view) noexcept -> result<void> {
                             const std::size_t size = self.record_size(found.name_size, found.value_size);
                             const record made{begin + end, found.what, found.name_size, found.value_size, found.sum};
                             end += size;
                             return self.write(made, [&found](writer &w) noexcept {
                               return w.copy(found.name_at(), found.name_size + found.value_size);
                             });
                           });
      if (!r) {
        return r;
      }
    }
    header_bytes bytes{};
    store_u32(bytes.as_span(), magic);
    store_u32(bytes.as_span().subspan(4), sequence_ + 1U);
    seal(bytes);
    writer w(*this, begin);
    if (auto r = w.put(bytes.as_span()); !r) {
      return r;
    }
    if (auto r = w.finish(); !r) {
      return r;
    }
    const auto same = equals(begin, bytes.as_span());
    if (!same) {
      return reloco::unexpected(same.error());
    }
    if (!*same) {
      return reloco::unexpected(error::io_error);
    }
    head_ = sector;
    ++sequence_;
    live_ += all_live ? 0U : 1U;
    end_ = end;
    full_ = false;
    return {};
  }

  // ---- writing ----

  /** @brief Writes a record whose name and value come from @p body(writer), and checks it. */
  template <typename Body> [[nodiscard]] result<void> write(const record &made, Body &&body) noexcept {
    header_bytes bytes{};
    bytes[0] = static_cast<std::byte>(made.what);
    bytes[1] = static_cast<std::byte>(made.name_size);
    bytes[2] = static_cast<std::byte>(made.value_size & 0xFFU);
    bytes[3] = static_cast<std::byte>(made.value_size >> 8U);
    store_u32(bytes.as_span().subspan(4), made.sum);
    seal(bytes);
    {
      writer w(*this, made.at);
      if (auto r = w.put(bytes.as_span()); !r) {
        return r;
      }
      if (auto r = body(w); !r) {
        return r;
      }
      if (auto r = w.finish(); !r) {
        return r;
      }
    }
    auto good = equals(made.at, bytes.as_span());
    if (good && *good) {
      good = intact(made);
    }
    if (!good) {
      return reloco::unexpected(good.error());
    }
    return *good ? result<void>() : result<void>(reloco::unexpected(error::io_error));
  }

  [[nodiscard]] result<void> append(kind what, string_view name, span<const std::byte> value) noexcept {
    crc32 sum;
    sum.update(name.as_bytes());
    sum.update(value);
    const record made{head_ * shape_.sector_size + end_, what, name.size(), value.size(), sum.value()};
    full_ = true; // unless all goes well
    auto r = write(made, [&](writer &w) noexcept {
      auto done = w.put(name.as_bytes());
      return done ? w.put(value) : done;
    });
    if (r) {
      full_ = false;
      end_ += record_size(name.size(), value.size());
    }
    return r;
  }

  Flash flash_;
  flash_geometry shape_;
  std::size_t head_{0};       // the newest sector
  std::uint32_t sequence_{0}; // its number; 0 before the first
  std::size_t live_{0};       // how many sectors have values: all but one at most
  std::size_t end_{0};        // where the records in head_ end
  bool full_{false};          // nothing more can be written in head_
};

} // namespace reloco
