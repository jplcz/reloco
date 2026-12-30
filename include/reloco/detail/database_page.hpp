// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file database_page.hpp
 * @brief The pages of `database.hpp`, and tables from page numbers to places in memory or in the log. */

#include "../crc.hpp"
#include "../endian.hpp"
#include "../lifetime.hpp"
#include "../span.hpp"
#include "compat.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::detail {

[[nodiscard]] inline std::uint32_t db_load_u32(span<const std::byte> at) noexcept {
  return try_load<std::uint32_t, byte_order::little>(at).value();
}
inline void db_store_u32(span<std::byte> at, std::uint32_t value) noexcept {
  try_store<byte_order::little>(at, value).value();
}
[[nodiscard]] inline std::uint64_t db_load_u64(span<const std::byte> at) noexcept {
  return try_load<std::uint64_t, byte_order::little>(at).value();
}
inline void db_store_u64(span<std::byte> at, std::uint64_t value) noexcept {
  try_store<byte_order::little>(at, value).value();
}

enum class db_page_kind : std::uint8_t { meta = 1, free = 2, leaf = 3, branch = 4, overflow = 5 };

/**
 * @brief A page in memory. Numbers have their lowest byte first.
 *
 * It begins with the kind (1 byte), 0, the number of cells (2 bytes), where the cells begin (2 bytes), 0 (2 bytes), and
 * a page number (4 bytes): the last child of a branch, or the next page of a value or in the list of free ones. Then
 * there is the place of each cell (2 bytes), in the order of the keys. The cells are at the end, without gaps: the size
 * of the key (2 bytes), a number (4 bytes), the key, and in a leaf the value, or the first page of a long one.
 *
 * The number is the child with the keys before this one, or the size of the value.
 *
 * The last 16 bytes: the page's number, the generation of the log that it was written to, the CRC of the page before it
 * in the log, and the CRC-32C of all that.
 */
class RELOCO_POINTER db_page {
public:
  static constexpr std::size_t head_size = 12;
  static constexpr std::size_t foot_size = 16;
  static constexpr std::size_t cell_head = 6;

  explicit db_page(span<std::byte> page RELOCO_LIFETIMEBOUND) noexcept : page_(page), end_(page.size() - foot_size) {}

  /** @brief The most bytes in a cell, so that four and their places fit into any page. */
  [[nodiscard]] static constexpr std::size_t max_cell(std::size_t page_size) noexcept {
    return (page_size - foot_size - head_size) / 4 - 2;
  }
  [[nodiscard]] static constexpr std::size_t max_key(std::size_t page_size) noexcept {
    return max_cell(page_size) - cell_head - 4;
  }
  /** @brief How much of a long value is in a page. */
  [[nodiscard]] static constexpr std::size_t max_part(std::size_t page_size) noexcept {
    return page_size - foot_size - head_size;
  }

  // ---- the page as a whole ----

  RELOCO_NOINLINE void clear(db_page_kind kind, std::uint32_t link) noexcept {
    page_.first(end_).fill(std::byte{0});
    page_[0] = static_cast<std::byte>(kind);
    store_u16(4, end_);
    set_link(link);
  }
  /** @brief Writes the last 16 bytes; the CRC. */
  std::uint32_t seal(std::uint32_t number, std::uint32_t generation, std::uint32_t previous) noexcept {
    const span<std::byte> foot = page_.last(foot_size);
    db_store_u32(foot, number);
    db_store_u32(foot.subspan(4), generation);
    db_store_u32(foot.subspan(8), previous);
    const std::uint32_t sum = crc();
    db_store_u32(foot.subspan(12), sum);
    return sum;
  }
  [[nodiscard]] bool is_sealed() const noexcept { return sum() == crc(); }
  [[nodiscard]] std::uint32_t number() const noexcept { return db_load_u32(page_.last(foot_size)); }
  [[nodiscard]] std::uint32_t generation() const noexcept { return db_load_u32(page_.last(12)); }
  [[nodiscard]] std::uint32_t previous() const noexcept { return db_load_u32(page_.last(8)); }
  [[nodiscard]] std::uint32_t sum() const noexcept { return db_load_u32(page_.last(4)); }

  /** @brief Whether everything in it is inside, so that the functions below can be used. */
  [[nodiscard]] bool is_sound() const noexcept {
    const auto k = std::to_integer<unsigned>(page_[0]);
    if (k < static_cast<unsigned>(db_page_kind::meta) || k > static_cast<unsigned>(db_page_kind::overflow)) {
      return false;
    }
    if (!is(db_page_kind::leaf) && !is(db_page_kind::branch)) {
      return true;
    }
    const std::size_t start = load_u16(4);
    if (start > end_ || head_size + 2 * count() > start) {
      return false;
    }
    std::size_t total = 0;
    for (std::size_t i = 0; i < count(); ++i) {
      const std::size_t at = place(i);
      if (at < start || at > end_ - cell_head) {
        return false;
      }
      const std::size_t size = cell_size(at);
      if (size > max_cell(page_.size()) || size > end_ - at) {
        return false;
      }
      total += size;
    }
    return total == end_ - start;
  }

  [[nodiscard]] bool is(db_page_kind kind) const noexcept { return page_[0] == static_cast<std::byte>(kind); }
  [[nodiscard]] std::uint32_t link() const noexcept { return db_load_u32(page_.subspan(8)); }
  void set_link(std::uint32_t number) noexcept { db_store_u32(page_.subspan(8), number); }
  /** @brief What is between the first 12 bytes and the last 16. */
  [[nodiscard]] span<std::byte> content() const noexcept { return page_.subspan(head_size, end_ - head_size); }

  // ---- cells ----

  [[nodiscard]] std::size_t count() const noexcept { return load_u16(2); }
  /** @brief The bytes left for cells and their places. */
  [[nodiscard]] std::size_t room() const noexcept { return load_u16(4) - head_size - 2 * count(); }
  [[nodiscard]] std::size_t used() const noexcept { return end_ - head_size - room(); }

  [[nodiscard]] span<const std::byte> cell(std::size_t i) const noexcept {
    return page_.subspan(place(i), cell_size(place(i)));
  }
  [[nodiscard]] span<const std::byte> key(std::size_t i) const noexcept {
    return page_.subspan(place(i) + cell_head, load_u16(place(i)));
  }
  [[nodiscard]] std::uint32_t value(std::size_t i) const noexcept { return db_load_u32(page_.subspan(place(i) + 2)); }
  /** @brief What is behind the key. */
  [[nodiscard]] span<const std::byte> tail(std::size_t i) const noexcept {
    return cell(i).subspan(cell_head + load_u16(place(i)));
  }

  /** @brief The child of a branch, @p i up to count(). */
  [[nodiscard]] std::uint32_t child(std::size_t i) const noexcept { return i < count() ? value(i) : link(); }
  void set_child(std::size_t i, std::uint32_t number) noexcept {
    if (i < count()) {
      db_store_u32(page_.subspan(place(i) + 2), number);
    } else {
      set_link(number);
    }
  }
  /** @brief Which child has @p k. */
  [[nodiscard]] std::size_t child_for(span<const std::byte> k) const noexcept {
    const std::size_t i = search(k);
    return i < count() && key(i).equals(k) ? i + 1 : i;
  }
  /** @brief The first cell whose key is not before @p k. */
  [[nodiscard]] std::size_t search(span<const std::byte> k) const noexcept {
    std::size_t from = 0;
    std::size_t to = count();
    while (from < to) {
      const std::size_t middle = from + (to - from) / 2;
      if (key(middle).compare(k) < 0) {
        from = middle + 1;
      } else {
        to = middle;
      }
    }
    return from;
  }

  /** @brief Puts a cell in front of the cell @p i; there must be room. */
  RELOCO_NOINLINE void insert(std::size_t i, span<const std::byte> k, std::uint32_t value,
                              span<const std::byte> behind) noexcept {
    const std::size_t at = make_cell(i, cell_head + k.size() + behind.size());
    store_u16(at, k.size());
    db_store_u32(page_.subspan(at + 2), value);
    page_.subspan(at + cell_head, k.size()).copy_from(k);
    page_.subspan(at + cell_head + k.size(), behind.size()).copy_from(behind);
  }
  RELOCO_NOINLINE void erase(std::size_t i) noexcept {
    const std::size_t start = load_u16(4);
    const std::size_t at = place(i);
    const std::size_t size = cell_size(at);
    page_.copy_within(start, at - start, start + size);
    const std::size_t behind = head_size + 2 * (i + 1);
    page_.copy_within(behind, head_size + 2 * count() - behind, behind - 2);
    store_u16(2, count() - 1);
    store_u16(4, start + size);
    for (std::size_t n = 0; n < count(); ++n) {
      if (place(n) < at) {
        store_u16(head_size + 2 * n, place(n) + size);
      }
    }
  }
  /** @brief Appends the cells [@p from, @p to) of another page. */
  RELOCO_NOINLINE void append(const db_page &other, std::size_t from, std::size_t to) noexcept {
    for (; from < to; ++from) {
      const span<const std::byte> bytes = other.cell(from);
      const std::size_t at = make_cell(count(), bytes.size());
      page_.subspan(at, bytes.size()).copy_from(bytes);
    }
  }

private:
  [[nodiscard]] std::uint32_t crc() const noexcept {
    return crc32c::compute(span<const std::byte>(page_.first(page_.size() - 4)));
  }
  [[nodiscard]] std::size_t load_u16(std::size_t at) const noexcept {
    return std::to_integer<std::size_t>(page_[at]) | std::to_integer<std::size_t>(page_[at + 1]) << 8U;
  }
  void store_u16(std::size_t at, std::size_t value) noexcept {
    page_[at] = static_cast<std::byte>(value & 0xFFU);
    page_[at + 1] = static_cast<std::byte>(value >> 8U);
  }
  [[nodiscard]] std::size_t place(std::size_t i) const noexcept { return load_u16(head_size + 2 * i); }
  [[nodiscard]] std::size_t cell_size(std::size_t at) const noexcept {
    const std::size_t size = cell_head + load_u16(at);
    if (is(db_page_kind::branch)) {
      return size;
    }
    const std::uint64_t whole = std::uint64_t{size} + db_load_u32(page_.subspan(at).subspan(2));
    return whole <= max_cell(page_.size()) ? static_cast<std::size_t>(whole) : size + 4;
  }
  [[nodiscard]] std::size_t make_cell(std::size_t i, std::size_t size) noexcept {
    const std::size_t at = load_u16(4) - size;
    const std::size_t slot = head_size + 2 * i;
    page_.copy_within(slot, 2 * (count() - i), slot + 2);
    store_u16(slot, at);
    store_u16(2, count() + 1);
    store_u16(4, at);
    return at;
  }

  span<std::byte> page_;
  std::size_t end_; // of the cells
};

/** @brief Which places have which page: a hash table in the caller's memory. Of several places with the same page it
 * finds the one that was added last. */
class RELOCO_POINTER db_page_index {
public:
  static constexpr std::size_t bytes_each = 12;
  static constexpr std::uint32_t none = 0xFFFFFFFFU;

  db_page_index() noexcept = default;
  /** @brief For memory.size() / bytes_each places. */
  explicit db_page_index(span<std::byte> memory RELOCO_LIFETIMEBOUND) noexcept
      : memory_(memory), size_(static_cast<std::uint32_t>(memory.size() / bytes_each)) {
    clear();
  }

  void clear() noexcept { memory_.fill(std::byte{0xFF}); }
  [[nodiscard]] std::uint32_t size() const noexcept { return size_; }

  [[nodiscard]] std::uint32_t page_at(std::uint32_t place) const noexcept {
    return load(size_ + std::size_t{2} * place);
  }
  /** @brief Its newest place, or none. */
  [[nodiscard]] std::uint32_t find(std::uint32_t page) const noexcept {
    std::uint32_t place = load(page % size_);
    while (place != none && page_at(place) != page) {
      place = next(place);
    }
    return place;
  }
  void add(std::uint32_t place, std::uint32_t page) noexcept {
    store(size_ + std::size_t{2} * place, page);
    store(size_ + std::size_t{2} * place + 1, load(page % size_));
    store(page % size_, place);
  }
  void remove(std::uint32_t place) noexcept {
    std::size_t word = page_at(place) % size_;
    while (load(word) != place) {
      word = size_ + std::size_t{2} * load(word) + 1;
    }
    store(word, next(place));
    store(size_ + std::size_t{2} * place, none);
  }

private:
  // First the newest place of the pages that have the same remainder; then for each place its page, and the next place.
  [[nodiscard]] std::uint32_t next(std::uint32_t place) const noexcept {
    return load(size_ + std::size_t{2} * place + 1);
  }
  [[nodiscard]] std::uint32_t load(std::size_t word) const noexcept {
    return db_load_u32(memory_.skip_chunks(word, 4));
  }
  void store(std::size_t word, std::uint32_t value) noexcept { db_store_u32(memory_.skip_chunks(word, 4), value); }

  span<std::byte> memory_{};
  std::uint32_t size_{0};
};

} // namespace reloco::detail
