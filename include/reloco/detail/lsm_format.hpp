// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lsm_format.hpp
 * @brief What `lsm_store.hpp` has in its sectors, and how it is written and read. All numbers are little endian.
 *
 * - **Sector:** a header (kind, and a stamp that no other one has ever had), then a part of a log, or one table.
 * - **Record:** a key with a value, or a note that it was removed. In memory, in batches and in logs.
 * - **Log:** records with a checksum each. The last one of a batch says so, and a batch without that does not count. It
 * goes on in another sector only if a mark says so.
 * - **Table:** keys in order, in blocks with a checksum each, where a key has only what is different from the one
 * before it. Then an index, with the shortest text that parts one block from the next, and a Bloom filter; both stay in
 * memory.
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../int_ops.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../vector.hpp"
#include "../xxhash.hpp"
#include "flash_access.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <utility>

namespace reloco::detail {

using lsm_bytes = span<const std::byte>;

inline void lsm_store32(span<std::byte> out, std::uint32_t v) noexcept {
  for (std::size_t i = 0; i < 4; ++i) {
    out[i] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
  }
}
[[nodiscard]] inline std::uint32_t lsm_load32(lsm_bytes in, std::size_t at) noexcept {
  const lsm_bytes b = in.subspan(at, 4);
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    v |= std::to_integer<std::uint32_t>(b[i]) << (8U * i);
  }
  return v;
}
/** @brief Appends; there is room for it. */
inline void lsm_add(vector<std::byte> &out, lsm_bytes b) noexcept { std::ignore = out.try_append(b); }
inline void lsm_add32(vector<std::byte> &out, std::uint32_t v) noexcept {
  array<std::byte, 4> b{};
  lsm_store32(b.as_span(), v);
  lsm_add(out, b.as_span());
}
inline void lsm_add_number(vector<std::byte> &out, std::uint64_t v) noexcept {
  while (v >= 0x80U) {
    std::ignore = out.try_push_back(static_cast<std::byte>((v & 0x7FU) | 0x80U));
    v >>= 7U;
  }
  std::ignore = out.try_push_back(static_cast<std::byte>(v));
}
/** @brief Reads a number of 32 bits, and moves @p at on. Nothing if it is longer than that, or than @p in. */
[[nodiscard]] inline optional<std::uint32_t> lsm_take_number(lsm_bytes in, std::size_t &at) noexcept {
  std::uint64_t v = 0;
  for (unsigned shift = 0; shift < 35U && at < in.size(); shift += 7U) {
    const auto b = std::to_integer<std::uint32_t>(in[at]);
    ++at;
    v |= std::uint64_t{b & 0x7FU} << shift;
    if (b < 0x80U) {
      return v <= ~std::uint32_t{0} ? optional<std::uint32_t>(static_cast<std::uint32_t>(v)) : nullopt;
    }
  }
  return nullopt;
}
/** @brief Below 0, 0 or above 0, by the values of the bytes. */
[[nodiscard]] inline int lsm_compare(lsm_bytes a, lsm_bytes b) noexcept { return a.compare(b); }
[[nodiscard]] inline std::size_t lsm_common(lsm_bytes a, lsm_bytes b) noexcept {
  const std::size_t n = std::min(a.size(), b.size());
  std::size_t i = 0;
  while (i < n && a[i] == b[i]) {
    ++i;
  }
  return i;
}
/** @brief Room in @p v for @p more, and for as much again as there is, so that it does not move each time. */
template <typename T> [[nodiscard]] result<void> lsm_make_room(vector<T> &v, std::size_t more) noexcept {
  if (more <= v.capacity() - v.size()) {
    return {};
  }
  return v.try_reserve(std::max(saturating_sum(v.size(), more), saturating_sum(v.size(), v.size())));
}

/** @brief A key and its value, or that it was removed. */
struct RELOCO_POINTER lsm_record {
  lsm_bytes key{};
  lsm_bytes value{};
  bool is_removed{false};
};

/** @brief Records one after the other: the size of the key and two flags for logs, the size of the value and whether it
 * was removed, and both. */
struct lsm_records {
  static constexpr std::size_t head = 8;
  static constexpr std::uint32_t last = 1U << 30U; // of a batch, in logs
  static constexpr std::uint32_t more = 1U << 31U; // not a record: the log goes on in another sector
  static constexpr std::size_t most = std::size_t{1} << 30U;

  [[nodiscard]] static std::size_t size(const lsm_record &r) noexcept { return head + r.key.size() + r.value.size(); }
  /** @brief Appends it; there is room for it. */
  static void add(vector<std::byte> &out, const lsm_record &r, std::uint32_t flags = 0) noexcept {
    lsm_add32(out, static_cast<std::uint32_t>(r.key.size()) | flags);
    lsm_add32(out, static_cast<std::uint32_t>(r.value.size()) << 1U | (r.is_removed ? 1U : 0U));
    lsm_add(out, r.key);
    lsm_add(out, r.value);
  }
  /** @brief The one at @p at, of records that were made here. */
  [[nodiscard]] static lsm_record at(lsm_bytes all RELOCO_LIFETIMEBOUND, std::size_t at) noexcept {
    const std::uint32_t value = lsm_load32(all, at + 4U);
    const lsm_bytes rest = all.subspan(at).subspan(head);
    const std::size_t key = lsm_load32(all, at) & (last - 1U);
    return {rest.first(key), rest.subspan(key, value >> 1U), (value & 1U) != 0};
  }
};

/** @brief What was changed last, in the order of the keys. */
class RELOCO_OWNER lsm_memory {
public:
  explicit lsm_memory(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : bytes_(alloc), order_(alloc) {}

  [[nodiscard]] std::size_t used() const noexcept { return bytes_.size(); }
  [[nodiscard]] std::size_t size() const noexcept { return order_.size(); }
  [[nodiscard]] lsm_record at(std::size_t i) const noexcept RELOCO_LIFETIMEBOUND {
    return lsm_records::at(lsm_bytes(bytes_), order_[i]);
  }
  /** @brief The first one that is not before @p key. */
  [[nodiscard]] std::size_t place_of(lsm_bytes key) const noexcept {
    std::size_t low = 0;
    std::size_t high = order_.size();
    while (low < high) {
      const std::size_t middle = low + (high - low) / 2U;
      if (lsm_compare(at(middle).key, key) < 0) {
        low = middle + 1U;
      } else {
        high = middle;
      }
    }
    return low;
  }
  [[nodiscard]] optional<lsm_record> find(lsm_bytes key) const noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t i = place_of(key);
    if (i < order_.size()) {
      const lsm_record r = at(i);
      if (lsm_compare(r.key, key) == 0) {
        return r;
      }
    }
    return nullopt;
  }
  [[nodiscard]] result<void> try_reserve(std::size_t bytes, std::size_t records) noexcept {
    RELOCO_RETURN_IF_ERROR(lsm_make_room(bytes_, bytes));
    return lsm_make_room(order_, records);
  }
  /** @brief Adds one for which there is room. What it replaces stays until `clear`. */
  void add(const lsm_record &r) noexcept {
    const auto where = static_cast<std::uint32_t>(bytes_.size());
    const std::size_t i = place_of(r.key);
    const bool is_there = i < order_.size() && lsm_compare(at(i).key, r.key) == 0;
    lsm_records::add(bytes_, r);
    if (is_there) {
      order_[i] = where;
    } else {
      std::ignore = order_.try_insert_at(i, where);
    }
  }
  void clear() noexcept {
    bytes_.clear();
    order_.clear();
  }

private:
  vector<std::byte> bytes_;
  vector<std::uint32_t> order_;
};

enum class lsm_kind : std::uint8_t { list = 1, log = 2, table = 3 };

struct lsm_header {
  lsm_kind kind{lsm_kind::table};
  std::uint64_t stamp{0};      // of this sector; rises with each one that is written
  std::uint64_t generation{0}; // of a log: the sectors that belong together
  std::uint32_t index{0};      // and which one it is

  static constexpr std::size_t size = 32;
  static constexpr std::uint32_t magic = 0x314D534CU; // "LSM1"
};
struct lsm_sector {
  std::uint32_t number{0};
  std::uint64_t stamp{0};
};

template <typename Flash, typename = void> struct lsm_syncs : std::false_type {};
template <typename Flash>
struct lsm_syncs<Flash, std::void_t<decltype(std::declval<Flash &>().sync())>> : std::true_type {};

/** @brief The flash memory, and which of its sectors are in use. */
template <typename Flash> class RELOCO_OWNER lsm_device {
public:
  lsm_device(Flash flash, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : flash_(std::move(flash)), shape_(flash_.geometry()), in_use_(alloc) {}

  [[nodiscard]] const flash_geometry &shape() const noexcept RELOCO_LIFETIMEBOUND { return shape_; }
  [[nodiscard]] std::size_t free() const noexcept { return shape_.sector_count - used_; }
  [[nodiscard]] bool is_broken() const noexcept { return broken_; }
  [[nodiscard]] std::uint64_t stamp() const noexcept { return stamp_; }
  [[nodiscard]] std::size_t padded(std::size_t size) const noexcept {
    return next_multiple_of<std::size_t>(size, shape_.program_size);
  }
  /** @brief Where the contents of a sector begin. */
  [[nodiscard]] std::size_t body() const noexcept { return padded(lsm_header::size); }
  [[nodiscard]] Flash into_flash() && noexcept { return std::move(flash_); }

  [[nodiscard]] result<void> prepare() noexcept { return in_use_.try_resize(shape_.sector_count); }

  [[nodiscard]] result<void> read(std::uint32_t sector, std::size_t at, span<std::byte> out) noexcept {
    return flash_.read(sector * shape_.sector_size + at, out);
  }
  /** @brief Writes whole units. After an error nobody knows what is there, so nothing else is written. */
  [[nodiscard]] result<void> program(std::uint32_t sector, std::size_t at, lsm_bytes data) noexcept {
    if (data.empty()) {
      return {};
    }
    return noted(flash_.program(sector * shape_.sector_size + at, data), broken_);
  }
  [[nodiscard]] result<void> sync() noexcept {
    if constexpr (lsm_syncs<Flash>::value) {
      return noted(flash_.sync(), broken_);
    } else {
      return {};
    }
  }

  /** @brief The header of a sector, if it has one. */
  [[nodiscard]] result<optional<lsm_header>> header(std::uint32_t sector) noexcept {
    array<std::byte, lsm_header::size> room{};
    if (const auto r = read(sector, 0, room.as_span()); !r) {
      if (r.error() == error::bad_message) { // the memory says that this is damaged
        return optional<lsm_header>();
      }
      return reloco::unexpected(r.error());
    }
    const lsm_bytes b = room.as_span();
    const auto kind = std::to_integer<std::uint8_t>(b[4]);
    if (lsm_load32(b, 0) != lsm_header::magic || kind < 1 || kind > 3 || b[5] != std::byte{1} ||
        lsm_load32(b, 28) != xxh32(b.first(28))) {
      return optional<lsm_header>();
    }
    lsm_header h;
    h.kind = static_cast<lsm_kind>(kind);
    h.stamp = lsm_load32(b, 8) | std::uint64_t{lsm_load32(b, 12)} << 32U;
    h.generation = lsm_load32(b, 16) | std::uint64_t{lsm_load32(b, 20)} << 32U;
    h.index = lsm_load32(b, 24);
    return optional<lsm_header>(h);
  }
  /** @brief The next stamp is higher than @p stamp, and the next sector that is taken comes after @p sector. */
  void go_on_after(std::uint64_t stamp, std::uint32_t sector) noexcept {
    stamp_ = stamp;
    next_ = sector + 1U;
  }

  /** @brief Takes a free sector, each in turn so that all wear alike, and writes its header. */
  [[nodiscard]] result<lsm_sector> take(lsm_kind kind, std::uint64_t generation, std::uint32_t index) noexcept {
    if (free() == 0) {
      return reloco::unexpected(error::no_space);
    }
    for (;; ++next_) {
      next_ = next_ < in_use_.size() ? next_ : 0;
      if (in_use_[next_] == 0) {
        break;
      }
    }
    const std::uint32_t sector = next_;
    ++next_;
    ++stamp_;
    array<std::byte, 64> room{};
    const span<std::byte> b = room.as_span().first(body());
    b.fill(shape_.erased);
    lsm_store32(b.subspan(0, 4), lsm_header::magic);
    b[4] = static_cast<std::byte>(kind);
    b[5] = std::byte{1};
    b[6] = b[7] = std::byte{0};
    lsm_store32(b.subspan(8, 4), static_cast<std::uint32_t>(stamp_ & 0xFFFFFFFFU));
    lsm_store32(b.subspan(12, 4), static_cast<std::uint32_t>(stamp_ >> 32U));
    lsm_store32(b.subspan(16, 4), static_cast<std::uint32_t>(generation & 0xFFFFFFFFU));
    lsm_store32(b.subspan(20, 4), static_cast<std::uint32_t>(generation >> 32U));
    lsm_store32(b.subspan(24, 4), index);
    lsm_store32(b.subspan(28, 4), xxh32(lsm_bytes(b).first(28)));
    RELOCO_RETURN_IF_ERROR(noted(flash_.erase(sector), broken_));
    RELOCO_RETURN_IF_ERROR(program(sector, 0, b));
    use(sector);
    return lsm_sector{sector, stamp_};
  }
  void use(std::uint32_t sector) noexcept {
    used_ += in_use_[sector] == 0 ? 1U : 0U;
    in_use_[sector] = 1;
  }
  [[nodiscard]] bool is_used(std::uint32_t sector) const noexcept { return in_use_[sector] != 0; }
  void give_back(std::uint32_t sector) noexcept {
    used_ -= in_use_[sector];
    in_use_[sector] = 0;
  }

private:
  [[nodiscard]] static result<void> noted(result<void> r, bool &broken) noexcept {
    broken = broken || !r;
    return r;
  }

  Flash flash_;
  flash_geometry shape_;
  vector<std::uint8_t> in_use_;
  std::size_t used_{0};
  std::uint64_t stamp_{0};
  std::uint32_t next_{0};
  bool broken_{false};
};

/** @brief The checksum of @p what at @p at in a sector, which is wrong for what was there before. */
[[nodiscard]] inline std::uint32_t lsm_sum(std::uint64_t stamp, std::size_t at, lsm_bytes what) noexcept {
  const std::uint64_t seed = (stamp + at) * 0x9E3779B97F4A7C15U + at;
  return xxh32(what, static_cast<std::uint32_t>(seed >> 32U));
}
/** @brief Takes what was written away from the front; what is left is shorter than that. */
inline void lsm_drop_front(vector<std::byte> &b, std::size_t size) noexcept {
  const std::size_t rest = b.size() - size;
  const span<std::byte> all(b);
  for (std::size_t i = 0; i < rest; ++i) {
    all[i] = all[size + i];
  }
  b.truncate(rest);
}

/** @brief Batches of records, in as many sectors as they need. */
class RELOCO_OWNER lsm_log {
public:
  lsm_log(lsm_kind kind, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : sectors_(alloc), buffer_(alloc), kind_(kind) {}

  static constexpr std::size_t sum_size = 4;
  static constexpr std::size_t overhead = sum_size + lsm_records::head;

  [[nodiscard]] span<const std::uint32_t> sectors() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::uint32_t>(sectors_);
  }
  [[nodiscard]] bool is_open() const noexcept { return !sectors_.empty(); }
  /** @brief How much was written since it began. */
  [[nodiscard]] std::uint64_t written() const noexcept { return written_; }
  /** @brief The next batch begins another generation; the sectors are no longer its own. */
  void close() noexcept {
    sectors_.clear();
    written_ = 0;
    at_ = 0;
  }

  /** @brief How many more sectors @p batch needs. */
  [[nodiscard]] std::size_t needs(std::size_t sector_size, std::size_t body, lsm_bytes batch) const noexcept {
    std::size_t n = 0;
    std::size_t at = is_open() ? at_ : sector_size;
    for (std::size_t i = 0; i < batch.size();) {
      const std::size_t size = lsm_records::size(lsm_records::at(batch, i));
      i += size;
      if (saturating_add(size, sum_size) > sector_size - at) {
        ++n;
        at = body;
      }
      at += size + sum_size;
    }
    return n;
  }
  /** @brief Writes @p batch, which has a record and for which there are sectors. Before it writes it makes sure that it
   * has memory, so an error while the device is not broken has changed nothing. */
  template <typename Flash>
  [[nodiscard]] result<void> append(lsm_device<Flash> &device, lsm_bytes batch, bool sync) noexcept {
    const std::size_t sector_size = device.shape().sector_size;
    const std::size_t more = needs(sector_size, device.body(), batch);
    if (more > device.free()) {
      return reloco::unexpected(error::no_space);
    }
    RELOCO_RETURN_IF_ERROR(lsm_make_room(sectors_, more));
    std::size_t largest = 0;
    for (std::size_t i = 0; i < batch.size();) {
      const std::size_t size = lsm_records::size(lsm_records::at(batch, i));
      largest = std::max(largest, size);
      i += size;
    }
    RELOCO_RETURN_IF_ERROR(buffer_.try_reserve(chunk + largest + 64U));
    buffer_.clear();
    for (std::size_t i = 0; i < batch.size();) {
      const lsm_record r = lsm_records::at(batch, i);
      const std::size_t size = saturating_add(lsm_records::size(r), sum_size);
      i += lsm_records::size(r);
      if (!is_open() || size > sector_size - at_ - buffer_.size()) {
        RELOCO_RETURN_IF_ERROR(go_on(device));
      }
      const std::size_t begin = buffer_.size();
      lsm_add32(buffer_, 0);
      lsm_records::add(buffer_, r, i == batch.size() ? lsm_records::last : 0);
      set_sum(begin);
      written_ += size;
      if (buffer_.size() >= chunk) {
        RELOCO_RETURN_IF_ERROR(
            write(device, buffer_.size() / device.shape().program_size * device.shape().program_size));
      }
    }
    RELOCO_RETURN_IF_ERROR(finish(device));
    return sync ? device.sync() : result<void>();
  }

  /**
   * @brief Calls `f(const lsm_record &, bool is_last)` for what is in @p sectors, which are of one generation and in
   * order; it returns `result<void>`. Whether it ended where the last batch does, or at something that is not good.
   */
  template <typename Flash, typename F>
  [[nodiscard]] static result<bool> replay(lsm_device<Flash> &device, span<const lsm_sector> sectors,
                                           vector<std::byte> &room, F &&f) noexcept {
    const std::size_t end = device.shape().sector_size;
    for (const lsm_sector &s : sectors) {
      bool goes_on = false;
      for (std::size_t at = device.body(); !goes_on;) {
        if (end - at < overhead) {
          goes_on = true;
          break;
        }
        RELOCO_RETURN_IF_ERROR(room.try_resize(overhead));
        RELOCO_RETURN_IF_ERROR(read(device, s.number, at, span<std::byte>(room)));
        const std::uint32_t key = lsm_load32(lsm_bytes(room), sum_size);
        const std::uint32_t value = lsm_load32(lsm_bytes(room), sum_size + 4U) >> 1U;
        const std::size_t size = (key & (lsm_records::last - 1U)) + std::size_t{value};
        if (size > end - at - overhead) {
          return false;
        }
        RELOCO_RETURN_IF_ERROR(room.try_resize(overhead + size));
        RELOCO_RETURN_IF_ERROR(read(device, s.number, at + overhead, span<std::byte>(room).subspan(overhead)));
        if (lsm_sum(s.stamp, at, lsm_bytes(room).subspan(sum_size)) != lsm_load32(lsm_bytes(room), 0)) {
          return false;
        }
        if ((key & lsm_records::more) != 0) {
          goes_on = true;
          break;
        }
        const bool is_last = (key & lsm_records::last) != 0;
        RELOCO_RETURN_IF_ERROR(f(lsm_records::at(lsm_bytes(room).subspan(sum_size), 0), is_last));
        at += overhead + size;
        at = is_last ? device.padded(at) : at;
      }
    }
    return true;
  }

private:
  static constexpr std::size_t chunk = 16384;

  /** @brief What is damaged is not good, but no error. */
  template <typename Flash>
  [[nodiscard]] static result<void> read(lsm_device<Flash> &device, std::uint32_t sector, std::size_t at,
                                         span<std::byte> out) noexcept {
    auto r = device.read(sector, at, out);
    if (!r && r.error() == error::bad_message) {
      out.fill(std::byte{0xFF}); // no record has such sizes
      return {};
    }
    return r;
  }
  void set_sum(std::size_t begin) noexcept {
    const std::uint32_t sum = lsm_sum(stamp_, at_ + begin, lsm_bytes(buffer_).subspan(begin).subspan(sum_size));
    lsm_store32(span<std::byte>(buffer_).subspan(begin, sum_size), sum);
  }
  template <typename Flash> [[nodiscard]] result<void> write(lsm_device<Flash> &device, std::size_t size) noexcept {
    RELOCO_RETURN_IF_ERROR(device.program(sectors_.back(), at_, lsm_bytes(buffer_).first(size)));
    at_ += size;
    lsm_drop_front(buffer_, size);
    return {};
  }
  template <typename Flash> [[nodiscard]] result<void> finish(lsm_device<Flash> &device) noexcept {
    RELOCO_RETURN_IF_ERROR(buffer_.try_resize(device.padded(buffer_.size()), device.shape().erased));
    return write(device, buffer_.size());
  }
  template <typename Flash> [[nodiscard]] result<void> go_on(lsm_device<Flash> &device) noexcept {
    if (is_open()) {
      if (device.shape().sector_size - at_ - buffer_.size() >= overhead) {
        const std::size_t begin = buffer_.size();
        lsm_add32(buffer_, 0);
        lsm_records::add(buffer_, {}, lsm_records::more);
        set_sum(begin);
      }
      RELOCO_RETURN_IF_ERROR(finish(device));
    } else {
      generation_ = device.stamp() + 1U;
    }
    const auto s = device.take(kind_, generation_, static_cast<std::uint32_t>(sectors_.size()));
    if (!s) {
      return reloco::unexpected(s.error());
    }
    std::ignore = sectors_.try_push_back(s->number);
    stamp_ = s->stamp;
    at_ = device.body();
    return {};
  }

  vector<std::uint32_t> sectors_;
  vector<std::byte> buffer_; // what is not written yet
  std::uint64_t generation_{0};
  std::uint64_t stamp_{0};
  std::uint64_t written_{0};
  std::size_t at_{0}; // where the buffer goes, in the last sector
  lsm_kind kind_;
};

/** @brief A Bloom filter of ten bits for each key and six places, which is wrong once in a hundred times. */
struct lsm_filter {
  static constexpr unsigned places = 6;
  [[nodiscard]] static std::size_t size(std::size_t keys) noexcept { return keys + keys / 4U + 8U; }
  template <typename F> static bool each(std::uint64_t hash, std::size_t bytes, F f) noexcept {
    const std::uint64_t step = (hash >> 32U) | 1U;
    for (unsigned i = 0; i < places; ++i) {
      if (!f(static_cast<std::size_t>(hash % (std::uint64_t{bytes} * 8U)))) {
        return false;
      }
      hash += step * 0x9E3779B97F4A7C15U;
    }
    return true;
  }
  static void add(span<std::byte> bits, std::uint64_t hash) noexcept {
    std::ignore = each(hash, bits.size(), [bits](std::size_t i) noexcept {
      bits[i / 8U] |= static_cast<std::byte>(1U << (i % 8U));
      return true;
    });
  }
  [[nodiscard]] static bool may_have(lsm_bytes bits, std::uint64_t hash) noexcept {
    return each(hash, bits.size(), [bits](std::size_t i) noexcept {
      return (std::to_integer<unsigned>(bits[i / 8U]) >> (i % 8U) & 1U) != 0;
    });
  }
};

/** @brief Where a table is. */
struct lsm_location {
  std::uint32_t sector{0};
  std::uint32_t run{0}; // of the first level: those of one have been written together
  std::uint64_t stamp{0};
  std::uint32_t about_at{0}; // what is about the table in its sector
  std::uint32_t about_size{0};
};

/** @brief A table, with what is about it: six numbers (blocks, records, removed ones, and the sizes of the separators
 * and of the first and last key), for each block where it and its separator end, those, both keys, and the filter. */
class RELOCO_OWNER lsm_table {
public:
  lsm_table(const lsm_location &where, vector<std::byte> about) noexcept : about_(std::move(about)), where_(where) {}

  static constexpr std::size_t head = 24;
  static constexpr std::size_t per_block = 8;

  [[nodiscard]] const lsm_location &where() const noexcept RELOCO_LIFETIMEBOUND { return where_; }
  /** @brief In all levels but the first one there are no runs. */
  void leave_run() noexcept { where_.run = 0; }
  [[nodiscard]] std::size_t blocks() const noexcept { return number(0); }
  [[nodiscard]] std::size_t removed() const noexcept { return number(2); }
  [[nodiscard]] lsm_bytes first() const noexcept RELOCO_LIFETIMEBOUND {
    return lsm_bytes(about_).subspan(names() + number(3), number(4));
  }
  [[nodiscard]] lsm_bytes last() const noexcept RELOCO_LIFETIMEBOUND {
    return lsm_bytes(about_).subspan(names() + number(3) + number(4), number(5));
  }
  [[nodiscard]] bool may_have(std::uint64_t hash) const noexcept {
    return lsm_filter::may_have(lsm_bytes(about_).subspan(names() + number(3) + number(4) + number(5)), hash);
  }
  [[nodiscard]] std::size_t block_begin(std::size_t i, std::size_t body) const noexcept {
    return i == 0 ? body : end_of(i - 1U);
  }
  [[nodiscard]] std::size_t block_end(std::size_t i) const noexcept { return end_of(i); }
  /** @brief The block that has @p key, if one does. */
  [[nodiscard]] std::size_t block_for(lsm_bytes key) const noexcept {
    std::size_t low = 0; // its separator is not behind the key; the first one is empty
    std::size_t high = blocks();
    while (high - low > 1U) {
      const std::size_t middle = low + (high - low) / 2U;
      (lsm_compare(separator(middle), key) <= 0 ? low : high) = middle;
    }
    return low;
  }
  /** @brief Whether all that is about it can be used, with blocks between @p body and where that begins. */
  [[nodiscard]] bool is_good(std::size_t body) const noexcept {
    if (about_.size() < head || blocks() == 0 || blocks() > (about_.size() - head) / per_block) {
      return false;
    }
    std::size_t rest = about_.size() - names();
    for (std::size_t i = 3; i < 6; ++i) {
      if (number(i) > rest) {
        return false;
      }
      rest -= number(i);
    }
    std::size_t at = body;
    std::size_t name = 0;
    for (std::size_t i = 0; i < blocks(); ++i) {
      if (end_of(i) < at || end_of(i) - at < 4 || end_of(i) > where_.about_at || name_end(i) < name ||
          name_end(i) > number(3)) {
        return false;
      }
      at = end_of(i);
      name = name_end(i);
    }
    return rest != 0 && name_end(0) == 0 && lsm_compare(first(), last()) <= 0;
  }

private:
  [[nodiscard]] std::size_t number(std::size_t i) const noexcept { return lsm_load32(lsm_bytes(about_), i * 4U); }
  [[nodiscard]] std::size_t names() const noexcept { return head + blocks() * per_block; }
  [[nodiscard]] std::size_t end_of(std::size_t i) const noexcept {
    return lsm_load32(lsm_bytes(about_), head + i * per_block);
  }
  [[nodiscard]] std::size_t name_end(std::size_t i) const noexcept {
    return lsm_load32(lsm_bytes(about_), head + i * per_block + 4U);
  }
  [[nodiscard]] lsm_bytes separator(std::size_t i) const noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t begin = name_end(i - 1U);
    return lsm_bytes(about_).subspan(names() + begin, name_end(i) - begin);
  }

  vector<std::byte> about_;
  lsm_location where_;
};

/** @brief Reads what is about a table. */
template <typename Flash>
[[nodiscard]] result<lsm_table> lsm_load_table(lsm_device<Flash> &device, const lsm_location &where,
                                               allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  const std::size_t end = device.shape().sector_size;
  vector<std::byte> about(alloc);
  if (where.about_at > end || where.about_size > end - where.about_at || where.about_size < 4) {
    return reloco::unexpected(error::bad_message);
  }
  RELOCO_RETURN_IF_ERROR(about.try_resize(where.about_size));
  RELOCO_RETURN_IF_ERROR(device.read(where.sector, where.about_at, span<std::byte>(about)));
  const std::size_t size = about.size() - 4U;
  const bool is_good =
      lsm_sum(where.stamp, where.about_at, lsm_bytes(about).first(size)) == lsm_load32(lsm_bytes(about), size);
  about.truncate(size);
  lsm_table t(where, std::move(about));
  if (!is_good || !t.is_good(device.body())) {
    return reloco::unexpected(error::bad_message);
  }
  return t;
}

/** @brief Reads a block, without its checksum. */
template <typename Flash>
[[nodiscard]] result<void> lsm_load_block(lsm_device<Flash> &device, const lsm_table &t, std::size_t block,
                                          vector<std::byte> &out) noexcept {
  const std::size_t begin = t.block_begin(block, device.body());
  const std::size_t size = t.block_end(block) - begin;
  out.clear();
  RELOCO_RETURN_IF_ERROR(out.try_resize(size));
  RELOCO_RETURN_IF_ERROR(device.read(t.where().sector, begin, span<std::byte>(out)));
  const bool is_good =
      lsm_sum(t.where().stamp, begin, lsm_bytes(out).first(size - 4U)) == lsm_load32(lsm_bytes(out), size - 4U);
  out.truncate(is_good ? size - 4U : 0);
  return is_good ? result<void>() : result<void>(reloco::unexpected(error::bad_message));
}

/** @brief The block that was read last. */
class RELOCO_OWNER lsm_block {
public:
  explicit lsm_block(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : bytes_(alloc) {}
  [[nodiscard]] lsm_bytes bytes() const noexcept RELOCO_LIFETIMEBOUND { return lsm_bytes(bytes_); }
  template <typename Flash>
  [[nodiscard]] result<void> load(lsm_device<Flash> &device, const lsm_table &t, std::size_t i) noexcept {
    if (stamp_ == t.where().stamp && number_ == i) {
      return {};
    }
    stamp_ = 0;
    RELOCO_RETURN_IF_ERROR(lsm_load_block(device, t, i, bytes_));
    stamp_ = t.where().stamp;
    number_ = i;
    return {};
  }

private:
  vector<std::byte> bytes_;
  std::uint64_t stamp_{0}; // of its sector; 0 for none
  std::size_t number_{0};
};

/** @brief A record in a block: how much its key has in common with the one before, the rest of it, and the value. */
struct RELOCO_POINTER lsm_cell {
  std::size_t common{0};
  lsm_bytes rest{};
  lsm_bytes value{};
  bool is_removed{false};
};
[[nodiscard]] inline result<lsm_cell> lsm_read_cell(lsm_bytes block RELOCO_LIFETIMEBOUND, std::size_t &at) noexcept {
  const auto common = lsm_take_number(block, at);
  const auto rest = lsm_take_number(block, at);
  const auto value = lsm_take_number(block, at);
  if (!common || !rest || !value || *rest > block.size() - at || (*value >> 1U) > block.size() - at - *rest) {
    return reloco::unexpected(error::bad_message);
  }
  const lsm_bytes key = block.subspan(at, *rest);
  at += *rest;
  const lsm_bytes v = block.subspan(at, *value >> 1U);
  at += v.size();
  return lsm_cell{*common, key, v, (*value & 1U) != 0};
}
/** @brief Finds @p key in a block, without putting the keys together: as they are in order, those that have more in
 * common with the one before than that has with @p key are still before it. What it gives has no key. */
[[nodiscard]] inline result<optional<lsm_record>> lsm_find_in(lsm_bytes block RELOCO_LIFETIMEBOUND,
                                                              lsm_bytes key) noexcept {
  std::size_t same = 0; // what the one before, which is less than the key, has in common with that
  for (std::size_t at = 0; at < block.size();) {
    RELOCO_ASSIGN_OR_RETURN(const lsm_cell c, lsm_read_cell(block, at));
    if (c.common > same) {
      continue;
    }
    if (c.common < same) {
      break;
    }
    const lsm_bytes wanted = key.subspan(same);
    const int order = lsm_compare(c.rest, wanted);
    if (order == 0) {
      return optional<lsm_record>(lsm_record{{}, c.value, c.is_removed});
    }
    if (order > 0) {
      break;
    }
    same += lsm_common(c.rest, wanted);
  }
  return optional<lsm_record>();
}

/** @brief Goes through tables that are one after the other. */
class RELOCO_OWNER lsm_cursor {
public:
  lsm_cursor(span<const lsm_table> tables RELOCO_LIFETIMEBOUND, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : tables_(tables), block_(alloc), key_(alloc) {}

  [[nodiscard]] bool has_record() const noexcept { return is_there_; }
  [[nodiscard]] lsm_record record() const noexcept RELOCO_LIFETIMEBOUND {
    return {lsm_bytes(key_), lsm_bytes(block_).subspan(value_at_, value_size_), is_removed_};
  }
  /** @brief Goes to the first record that is not before @p key. */
  template <typename Flash> [[nodiscard]] result<void> seek(lsm_device<Flash> &device, lsm_bytes key) noexcept {
    table_ = 0;
    while (table_ < tables_.size() && lsm_compare(tables_[table_].last(), key) < 0) {
      ++table_;
    }
    next_block_ = table_ < tables_.size() ? tables_[table_].block_for(key) : 0;
    block_.clear();
    at_ = 0;
    do {
      RELOCO_RETURN_IF_ERROR(next(device));
    } while (is_there_ && lsm_compare(lsm_bytes(key_), key) < 0);
    return {};
  }
  template <typename Flash> [[nodiscard]] result<void> next(lsm_device<Flash> &device) noexcept {
    is_there_ = false;
    while (at_ == block_.size()) {
      if (table_ < tables_.size() && next_block_ == tables_[table_].blocks()) {
        ++table_;
        next_block_ = 0;
      }
      if (table_ == tables_.size()) {
        return {};
      }
      RELOCO_RETURN_IF_ERROR(lsm_load_block(device, tables_[table_], next_block_, block_));
      ++next_block_;
      at_ = 0;
      key_.clear();
    }
    RELOCO_ASSIGN_OR_RETURN(const lsm_cell c, lsm_read_cell(lsm_bytes(block_), at_));
    if (c.common > key_.size()) {
      return reloco::unexpected(error::bad_message);
    }
    key_.truncate(c.common);
    RELOCO_RETURN_IF_ERROR(key_.try_append(c.rest));
    value_size_ = c.value.size();
    value_at_ = at_ - value_size_;
    is_removed_ = c.is_removed;
    is_there_ = true;
    return {};
  }

private:
  span<const lsm_table> tables_;
  vector<std::byte> block_;
  vector<std::byte> key_;
  std::size_t table_{0};
  std::size_t next_block_{0};
  std::size_t at_{0}; // of the next record in the block
  std::size_t value_at_{0};
  std::size_t value_size_{0};
  bool is_removed_{false};
  bool is_there_{false};
};

/** @brief Several of them at once, in order; of records with the same key, that of the first one. */
class RELOCO_OWNER lsm_merge {
public:
  explicit lsm_merge(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : parts_(alloc) {}

  /** @brief Adds tables, which are older than those before. */
  [[nodiscard]] result<void> try_add(span<const lsm_table> tables RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    return tables.empty() ? result<void>()
                          : parts_.try_push_back(part{lsm_cursor(tables, parts_.get_allocator()), true});
  }
  template <typename Flash> [[nodiscard]] result<void> seek(lsm_device<Flash> &device, lsm_bytes key) noexcept {
    for (part &p : parts_) {
      RELOCO_RETURN_IF_ERROR(p.at.seek(device, key));
      p.was_given = false;
    }
    return {};
  }
  /** @brief The next record that is before that of @p other, or has the same key, if there is one; none at the end.
   * Then
   * @p other is the one that counts. */
  template <typename Flash>
  [[nodiscard]] result<optional<lsm_record>> next(lsm_device<Flash> &device) noexcept RELOCO_LIFETIMEBOUND {
    for (part &p : parts_) {
      if (p.was_given) {
        RELOCO_RETURN_IF_ERROR(p.at.next(device));
        p.was_given = false;
      }
    }
    optional<std::size_t> least;
    for (std::size_t i = 0; i < parts_.size(); ++i) {
      if (parts_[i].at.has_record() &&
          (!least || lsm_compare(parts_[i].at.record().key, parts_[*least].at.record().key) < 0)) {
        least = i;
      }
    }
    if (!least) {
      return optional<lsm_record>();
    }
    for (std::size_t i = *least; i < parts_.size(); ++i) {
      const bool is_same =
          parts_[i].at.has_record() && lsm_compare(parts_[i].at.record().key, parts_[*least].at.record().key) == 0;
      parts_[i].was_given = is_same;
    }
    return optional<lsm_record>(parts_[*least].at.record());
  }
  /** @brief Gives the last one again, and what had the same key. */
  void keep() noexcept {
    for (part &p : parts_) {
      p.was_given = false;
    }
  }

private:
  struct RELOCO_OWNER part {
    lsm_cursor at;
    bool was_given{false}; // it goes on before the next look
  };
  vector<part> parts_;
};

/** @brief Writes records that come in order into tables. */
class RELOCO_OWNER lsm_builder {
public:
  lsm_builder(std::size_t block_size, std::uint32_t run, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : tables_(alloc), out_(alloc), block_(alloc), index_(alloc), names_(alloc), first_(alloc), last_(alloc),
        hashes_(alloc), block_size_(block_size), run_(run) {}

  /** @brief What a record needs at least, if it is alone in a table. */
  [[nodiscard]] static std::size_t size_alone(std::size_t key, std::size_t value, std::size_t body) noexcept {
    return body + 15U + key + value + 4U + lsm_table::head + lsm_table::per_block + 2U * key + lsm_filter::size(1) +
           4U + flash_access_unit;
  }

  template <typename Flash> [[nodiscard]] result<void> add(lsm_device<Flash> &device, const lsm_record &r) noexcept {
    const std::size_t size = 15U + r.key.size() + r.value.size();
    if (is_open_ && at_ + out_.size() + block_.size() + size + about_size(r.key.size()) > device.shape().sector_size) {
      RELOCO_RETURN_IF_ERROR(finish_table(device));
    }
    if (!is_open_) {
      RELOCO_ASSIGN_OR_RETURN(sector_, device.take(lsm_kind::table, 0, 0));
      is_open_ = true;
      at_ = device.body();
    }
    if (!block_.empty() && block_.size() + size > block_size_) {
      RELOCO_RETURN_IF_ERROR(finish_block(device));
    }
    std::size_t common = 0;
    if (block_.empty()) {
      RELOCO_RETURN_IF_ERROR(hashes_.empty() ? first_.try_append(r.key) : name_block(r.key));
    } else {
      common = lsm_common(lsm_bytes(last_), r.key);
    }
    RELOCO_RETURN_IF_ERROR(lsm_make_room(block_, size));
    RELOCO_RETURN_IF_ERROR(hashes_.try_push_back(xxh64(r.key)));
    lsm_add_number(block_, common);
    lsm_add_number(block_, r.key.size() - common);
    lsm_add_number(block_, std::uint64_t{r.value.size()} << 1U | (r.is_removed ? 1U : 0U));
    lsm_add(block_, r.key.subspan(common));
    lsm_add(block_, r.value);
    removed_ += r.is_removed ? 1U : 0U;
    last_.clear();
    return last_.try_append(r.key);
  }
  template <typename Flash> [[nodiscard]] result<void> finish(lsm_device<Flash> &device) noexcept {
    return is_open_ ? finish_table(device) : result<void>();
  }
  /** @brief The tables, in order. */
  [[nodiscard]] vector<lsm_table> &tables() noexcept RELOCO_LIFETIMEBOUND { return tables_; }
  /** @brief Gives back what it took; for after an error. */
  template <typename Flash> void abandon(lsm_device<Flash> &device) noexcept {
    for (const lsm_table &t : tables_) {
      device.give_back(t.where().sector);
    }
    if (is_open_) {
      device.give_back(sector_.number);
    }
  }

private:
  static constexpr std::size_t flash_access_unit = 32;

  /** @brief What is behind the blocks, with one more key that begins a block. */
  [[nodiscard]] std::size_t about_size(std::size_t key) const noexcept {
    return 2U * 4U + lsm_table::head + index_.size() + 2U * lsm_table::per_block + names_.size() + first_.size() +
           2U * key + lsm_filter::size(hashes_.size() + 1U) + flash_access_unit;
  }
  /** @brief The shortest text that is behind the last key and not behind this one. */
  [[nodiscard]] result<void> name_block(lsm_bytes key) noexcept {
    return names_.try_append(key.first(saturating_add(lsm_common(lsm_bytes(last_), key), std::size_t{1})));
  }
  /** @brief Writes the whole units that there are. */
  template <typename Flash> [[nodiscard]] result<void> write(lsm_device<Flash> &device) noexcept {
    const std::size_t unit = device.shape().program_size;
    const std::size_t size = out_.size() / unit * unit;
    RELOCO_RETURN_IF_ERROR(device.program(sector_.number, at_, lsm_bytes(out_).first(size)));
    at_ += size;
    lsm_drop_front(out_, size);
    return {};
  }
  template <typename Flash> [[nodiscard]] result<void> finish_block(lsm_device<Flash> &device) noexcept {
    const std::uint32_t sum = lsm_sum(sector_.stamp, at_ + out_.size(), lsm_bytes(block_));
    RELOCO_RETURN_IF_ERROR(lsm_make_room(out_, block_.size() + 4U));
    RELOCO_RETURN_IF_ERROR(lsm_make_room(index_, lsm_table::per_block));
    lsm_add(out_, lsm_bytes(block_));
    lsm_add32(out_, sum);
    lsm_add32(index_, static_cast<std::uint32_t>(at_ + out_.size()));
    lsm_add32(index_, static_cast<std::uint32_t>(names_.size()));
    block_.clear();
    return out_.size() >= std::min<std::size_t>(device.shape().sector_size / 8U, 65536U) ? write(device)
                                                                                         : result<void>();
  }
  template <typename Flash> [[nodiscard]] result<void> finish_table(lsm_device<Flash> &device) noexcept {
    RELOCO_RETURN_IF_ERROR(finish_block(device));
    vector<std::byte> about(tables_.get_allocator());
    const std::size_t filter_size = lsm_filter::size(hashes_.size());
    const std::size_t before = lsm_table::head + index_.size() + names_.size() + first_.size() + last_.size();
    const std::size_t all = saturating_add(before, filter_size);
    RELOCO_RETURN_IF_ERROR(about.try_reserve(all));
    RELOCO_RETURN_IF_ERROR(lsm_make_room(tables_, 1));
    for (const std::size_t n :
         {index_.size() / lsm_table::per_block, hashes_.size(), removed_, names_.size(), first_.size(), last_.size()}) {
      lsm_add32(about, static_cast<std::uint32_t>(n));
    }
    for (const lsm_bytes b : {lsm_bytes(index_), lsm_bytes(names_), lsm_bytes(first_), lsm_bytes(last_)}) {
      lsm_add(about, b);
    }
    RELOCO_RETURN_IF_ERROR(about.try_resize(all));
    for (const std::uint64_t h : hashes_) {
      lsm_filter::add(span<std::byte>(about).subspan(before), h);
    }
    lsm_location where;
    where.sector = sector_.number;
    where.stamp = sector_.stamp;
    where.run = run_;
    where.about_at = static_cast<std::uint32_t>(at_ + out_.size());
    where.about_size = static_cast<std::uint32_t>(about.size() + 4U);
    const std::uint32_t sum = lsm_sum(where.stamp, where.about_at, lsm_bytes(about));
    RELOCO_RETURN_IF_ERROR(lsm_make_room(out_, about.size() + 4U + flash_access_unit));
    lsm_add(out_, lsm_bytes(about));
    lsm_add32(out_, sum);
    RELOCO_RETURN_IF_ERROR(out_.try_resize(device.padded(out_.size()), device.shape().erased));
    RELOCO_RETURN_IF_ERROR(write(device));
    std::ignore = tables_.try_push_back(lsm_table(where, std::move(about)));
    is_open_ = false;
    index_.clear();
    names_.clear();
    first_.clear();
    last_.clear();
    hashes_.clear();
    removed_ = 0;
    return {};
  }

  vector<lsm_table> tables_;
  vector<std::byte> out_;   // what is not written yet
  vector<std::byte> block_; // the last one, without its checksum
  vector<std::byte> index_;
  vector<std::byte> names_;
  vector<std::byte> first_;
  vector<std::byte> last_;
  vector<std::uint64_t> hashes_;
  lsm_sector sector_{};
  std::size_t at_{0}; // where `out_` goes
  std::size_t removed_{0};
  std::size_t block_size_;
  std::uint32_t run_;
  bool is_open_{false};
};

} // namespace reloco::detail
