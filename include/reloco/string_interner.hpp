// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file string_interner.hpp
 * @brief `string_interner`: stores each distinct string once and hands out
 * a small integer `symbol` for it.
 *
 * Interning turns repeated strings (identifiers, tag and metric names,
 * file paths in log records, keys parsed from configuration) into 32-bit
 * symbols that compare, hash and store as cheaply as an integer. Equal
 * strings always get the same symbol; `resolve` turns a symbol back into
 * its text.
 *
 * The text lives in an `arena_allocator` owned by the interner, so every
 * `string_view` that `resolve` returns stays valid, at the same address,
 * until the interner is cleared or destroyed, even while more strings are
 * interned and even when the interner itself is moved. Symbols are dense
 * (0, 1, 2, ... in interning order), so they can index a plain array of
 * per-string data.
 *
 * The strings may come from anyone: the table is keyed (`keyed_hash.hpp`), so nobody can choose strings that all land
 * in one place. Without an operating system, give the program a random key at startup with `set_table_hash_key`.
 *
 * There is no removal of single strings: an interner only grows until
 * `clear()`.
 *
 * @code
 * reloco::string_interner names;
 * auto a = names.try_intern("cpu.load");  // result<symbol>
 * auto b = names.try_intern("cpu.load");  // the same symbol
 * reloco::string_view text = names.resolve(*a);
 * @endcode
 */

#include "allocator.hpp"
#include "arena_allocator.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "flat_hash_map.hpp"
#include "keyed_hash.hpp"
#include "optional.hpp"
#include "string_view.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>

namespace reloco {

/** @brief Deduplicating string store handing out dense 32-bit symbols. Move-only. */
class RELOCO_OWNER string_interner {
public:
  /** @brief An interned string's identity: its index in interning order. Only meaningful with its interner. */
  struct symbol {
    std::uint32_t index = 0;

    [[nodiscard]] friend constexpr bool operator==(symbol a, symbol b) noexcept { return a.index == b.index; }
    [[nodiscard]] friend constexpr bool operator!=(symbol a, symbol b) noexcept { return a.index != b.index; }
    [[nodiscard]] friend constexpr bool operator<(symbol a, symbol b) noexcept { return a.index < b.index; }
  };

  /** @brief An empty interner; @p alloc backs the tables and, in blocks of @p text_block_size bytes, the text. */
  explicit string_interner(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                           std::size_t text_block_size = arena_allocator_context::default_block_size) noexcept
      : string_interner(table_hash_key(), alloc, text_block_size) {}
  /** @brief The same, and @p key keeps whoever chooses the strings from making them collide. */
  explicit string_interner(siphash_key key, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator(),
                           std::size_t text_block_size = arena_allocator_context::default_block_size) noexcept
      : text_(text_block_size, alloc), strings_(alloc), index_(keyed_hash<string_view>(key), alloc) {}

  string_interner(const string_interner &) = delete;
  string_interner &operator=(const string_interner &) = delete;
  string_interner(string_interner &&) noexcept = default;
  string_interner &operator=(string_interner &&) noexcept = default;
  ~string_interner() = default;

  /** @brief The symbol for @p text, storing a copy the first time. Fails only when memory runs out (the interner
   * is then unchanged) or after 2^32 - 1 distinct strings (`error::capacity_exceeded`). */
  [[nodiscard]] result<symbol> try_intern(string_view text) & noexcept {
    if (const auto existing = find(text); existing.has_value())
      return *existing;
    if (strings_.size() >= UINT32_MAX)
      return reloco::unexpected(error::capacity_exceeded);
    const auto id = symbol{static_cast<std::uint32_t>(strings_.size() & UINT32_MAX)}; // checked just above

    string_view stored;
    mem_block copy{nullptr, 0};
    if (!text.empty()) {
      RELOCO_UNSAFE("the arena owns the copy: it lives as long as the interner, and is freed only below, on failure") {
        auto block = text_.allocate(text.size(), 1);
        if (!block)
          return reloco::unexpected(block.error());
        copy = *block;
        stored = unsafe_store(copy, text); // the arena just gave copy text.size() bytes
      }
    }
    // On any failure below, give the copy back: it is the arena's newest allocation, so the space is reused.
    if (auto pushed = strings_.try_push_back(stored); !pushed) {
      if (copy.ptr != nullptr)
        RELOCO_UNSAFE("copy is the block the arena just gave for text.size() bytes, freed once") {
          text_.deallocate(copy.ptr, text.size());
        }
      return reloco::unexpected(pushed.error());
    }
    if (auto inserted = index_.try_insert(stored, id.index); !inserted) {
      strings_.pop_back();
      if (copy.ptr != nullptr)
        RELOCO_UNSAFE("copy is the block the arena just gave for text.size() bytes, freed once") {
          text_.deallocate(copy.ptr, text.size());
        }
      return reloco::unexpected(inserted.error());
    }
    return id;
  }

  /** @brief The symbol of @p text if it was interned, without interning it. */
  [[nodiscard]] optional<symbol> find(string_view text) const noexcept {
    const auto found = index_.try_at(text);
    if (!found)
      return nullopt;
    return symbol{found.value()};
  }

  /** @brief The text of @p s, which must come from this interner (asserted). Valid until `clear()` or
   * destruction. */
  [[nodiscard]] string_view resolve(symbol s) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(s.index < strings_.size(), "string_interner::resolve: symbol from another interner");
    return strings_[s.index];
  }
  string_view resolve(symbol s) const && = delete;

  /** @brief Whether @p s names a string of this interner. */
  [[nodiscard]] bool contains(symbol s) const noexcept { return s.index < strings_.size(); }

  /** @brief The number of distinct strings. */
  [[nodiscard]] std::size_t size() const noexcept { return strings_.size(); }
  [[nodiscard]] bool empty() const noexcept { return strings_.size() == 0; }

  /** @brief Bytes of text storage held, block headers included. */
  [[nodiscard]] std::size_t text_bytes_reserved() const noexcept { return text_.bytes_reserved(); }

  /** @brief Forgets every string and frees the text. Earlier symbols and views become invalid. */
  void clear() & noexcept {
    index_.clear();
    strings_.clear();
    text_.release();
  }

private:
  // Copies @p text into @p block, which has room for it, and views the copy.
  RELOCO_UNSAFE("callers pass a block of at least text.size() bytes")
  [[nodiscard]] static string_view unsafe_store(mem_block block, string_view text) noexcept {
    RELOCO_UNSAFE("callers pass a block of at least text.size() bytes") {

      std::memcpy(block.ptr, text.data(), text.size());
      const string_view stored(static_cast<const char *>(block.ptr), text.size());

      return stored;
    }
  }

  arena_allocator_context text_;
  vector<string_view> strings_;
  flat_hash_map<string_view, std::uint32_t, keyed_hash<string_view>> index_;
};

} // namespace reloco

template <> struct std::hash<reloco::string_interner::symbol> {
  std::size_t operator()(reloco::string_interner::symbol s) const noexcept { return s.index; }
};
