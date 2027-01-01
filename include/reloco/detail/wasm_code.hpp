// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file wasm_code.hpp
 * @brief For `wasm.hpp`: how WebAssembly writes numbers and types, and the tables that the checker makes for running.
 * All tables are words of 64 bits in the memory of the caller, with several fields each.
 */

#include "../array.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::wasm {

/** @brief The types of values, as the format writes them. */
enum class type : std::uint8_t {
  i32 = 0x7F,
  i64 = 0x7E,
  f32 = 0x7D,
  f64 = 0x7C,
  function = 0x70, ///< A reference to a function of the module, or none.
  external = 0x6F, ///< A number that only the host understands, or none.
};

namespace detail {

inline constexpr std::uint32_t most_values = 255;      // parameters, or results
inline constexpr std::uint32_t most_types = 1U << 16U; // in a module
inline constexpr std::uint32_t most_bytes = 1U << 20U; // in a function
inline constexpr std::uint32_t most_height = 16383;    // locals, and values, of a function
inline constexpr std::uint32_t most_tables = 255;      // in a module
inline constexpr std::uint32_t most_pages = 1U << 16U; // of 64 KiB
inline constexpr std::uint32_t frame_words = 2;        // that a call needs besides its values

/** @brief @p width bits of @p word from @p at. */
[[nodiscard]] constexpr std::uint32_t field(std::uint64_t word, unsigned at, unsigned width) noexcept {
  return static_cast<std::uint32_t>(word >> at & ((std::uint64_t{1} << width) - 1U));
}

[[nodiscard]] constexpr bool is_reference(type t) noexcept { return t == type::function || t == type::external; }
[[nodiscard]] constexpr bool is_type(std::uint8_t b) noexcept {
  return (b >= 0x7C && b <= 0x7F) || b == 0x70 || b == 0x6F;
}

/** @brief Reads numbers from a module, and never beyond its end: then it is `bad`, and gives zeros. */
class RELOCO_POINTER reader {
public:
  reader(span<const std::byte> bytes RELOCO_LIFETIMEBOUND, std::uint32_t at) noexcept : bytes_(bytes), at_(at) {}

  [[nodiscard]] std::uint32_t at() const noexcept { return at_; }
  [[nodiscard]] bool bad() const noexcept { return bad_; }
  /** @brief Looks at @p count bytes from @p from as if there was nothing else. */
  void within(std::uint32_t from, std::uint32_t end) noexcept {
    at_ = from;
    end_ = end;
  }
  [[nodiscard]] std::uint32_t left() const noexcept { return end() - at_; }

  std::uint8_t byte() noexcept {
    if (at_ >= end()) {
      bad_ = true;
      return 0;
    }
    return std::to_integer<std::uint8_t>(bytes_[at_++]);
  }
  void skip(std::uint32_t count) noexcept {
    bad_ = bad_ || count > left();
    at_ = bad_ ? at_ : at_ + count;
  }
  std::uint32_t u32() noexcept { return static_cast<std::uint32_t>(number(32, false)); }
  std::int32_t s32() noexcept { return static_cast<std::int32_t>(number(32, true)); }
  std::int64_t s33() noexcept { return static_cast<std::int64_t>(number(33, true)); }
  std::int64_t s64() noexcept { return static_cast<std::int64_t>(number(64, true)); }
  /** @brief A number of @p size bytes, with the lowest first. */
  std::uint64_t fixed(std::uint32_t size) noexcept {
    std::uint64_t v = 0;
    for (std::uint32_t i = 0; i < size; ++i) {
      v |= std::uint64_t{byte()} << 8U * i;
    }
    return v;
  }
  [[nodiscard]] span<const std::byte> bytes(std::uint32_t count) noexcept {
    const std::uint32_t from = at_;
    skip(count);
    return bad_ ? span<const std::byte>() : bytes_.subspan(from, count);
  }

private:
  [[nodiscard]] std::uint32_t end() const noexcept { return end_ ? *end_ : static_cast<std::uint32_t>(bytes_.size()); }
  /** @brief LEB128: seven bits in each byte, no more bytes than needed for @p bits, and nothing in those left over. */
  std::uint64_t number(unsigned bits, bool is_signed) noexcept {
    std::uint64_t v = 0;
    for (unsigned shift = 0; shift < bits; shift += 7) {
      const std::uint64_t b = byte();
      v |= (b & 0x7FU) << shift;
      const bool last = shift + 7U >= bits;
      if (last) {
        const unsigned used = bits - shift; // of the seven
        const std::uint64_t rest = (b & 0x7FU) >> (is_signed ? used - 1U : used);
        const std::uint64_t ones = 0x7FU >> (is_signed ? used - 1U : used);
        bad_ = bad_ || (b & 0x80U) != 0 || (rest != 0 && (!is_signed || rest != ones));
      }
      if ((b & 0x80U) == 0 || last) {
        if (is_signed && (b & 0x40U) != 0 && shift + 7U < 64U) {
          v |= ~std::uint64_t{0} << (shift + 7U);
        }
        break;
      }
    }
    return bad_ ? 0 : v;
  }

  span<const std::byte> bytes_;
  std::uint32_t at_;
  optional<std::uint32_t> end_{};
  bool bad_{false};
};

/** @brief Types that stand in a row in the module. */
struct type_list {
  std::uint32_t at{0};
  std::uint32_t count{0};
};
/** @brief What a function or a block takes and gives. The types stay in the module. */
struct signature {
  std::uint32_t at{0};
  std::uint32_t takes{0};
  std::uint32_t gives{0};
  std::uint32_t gap{0}; // the bytes of the number of results

  [[nodiscard]] constexpr type_list parameters() const noexcept { return {at, takes}; }
  [[nodiscard]] constexpr type_list results() const noexcept { return {at + takes + gap, gives}; }
  [[nodiscard]] constexpr std::uint64_t packed() const noexcept {
    return at | std::uint64_t{takes} << 32U | std::uint64_t{gives} << 40U | std::uint64_t{gap} << 48U;
  }
  [[nodiscard]] static constexpr signature from(std::uint64_t w) noexcept {
    return {field(w, 0, 32), field(w, 32, 8), field(w, 40, 8), field(w, 48, 8)};
  }
};
[[nodiscard]] inline type type_at(span<const std::byte> code, type_list all, std::uint32_t i) noexcept {
  return static_cast<type>(code.subspan(all.at, all.count)[i]);
}
[[nodiscard]] inline bool same_types(span<const std::byte> code, type_list a, type_list b) noexcept {
  const auto x = code.subspan(a.at, a.count);
  const auto y = code.subspan(b.at, b.count);
  return std::equal(x.begin(), x.end(), y.begin(), y.end());
}
[[nodiscard]] inline bool same_types(span<const std::byte> code, const signature &a, const signature &b) noexcept {
  return same_types(code, a.parameters(), b.parameters()) && same_types(code, a.results(), b.results());
}

/** @brief A function of the module, or one of the host, which has a `type` only. */
struct function_entry {
  static constexpr std::size_t words = 2;
  std::uint32_t start{0};  // of its instructions
  std::uint32_t side{0};   // its first jump
  std::uint32_t size{0};   // of its instructions
  std::uint32_t type{0};   // the number of it
  std::uint32_t locals{0}; // with the parameters
  std::uint32_t height{0}; // the most values that it has at once

  [[nodiscard]] constexpr std::uint64_t first() const noexcept { return start | std::uint64_t{side} << 32U; }
  [[nodiscard]] constexpr std::uint64_t second() const noexcept {
    return size | std::uint64_t{type} << 20U | std::uint64_t{locals} << 36U | std::uint64_t{height} << 50U;
  }
  [[nodiscard]] static constexpr function_entry from(std::uint64_t a, std::uint64_t b) noexcept {
    return {field(a, 0, 32), field(a, 32, 32), field(b, 0, 20), field(b, 20, 16), field(b, 36, 14), field(b, 50, 14)};
  }
};
/** @brief Where a jump goes, from the beginning of the function, and what becomes of the values: @p keep of them go
 * down to @p height. While the target is not known, `link` is the jump before with the same target, plus 1. */
struct jump_entry {
  std::uint32_t pc{0};
  std::uint32_t side{0};
  std::uint32_t keep{0};
  std::uint32_t height{0};

  [[nodiscard]] constexpr std::uint64_t packed() const noexcept {
    return pc | std::uint64_t{side} << 20U | std::uint64_t{keep} << 40U | std::uint64_t{height} << 48U;
  }
  [[nodiscard]] RELOCO_ALWAYS_INLINE static constexpr jump_entry from(std::uint64_t w) noexcept {
    return {field(w, 0, 20), field(w, 20, 20), field(w, 40, 8), field(w, 48, 14)};
  }
};
struct global_entry {
  std::uint32_t at{0}; // of what it begins with
  wasm::type kind{type::i32};
  bool changes{false};

  [[nodiscard]] constexpr std::uint64_t packed() const noexcept {
    return at | std::uint64_t{static_cast<std::uint8_t>(kind)} << 32U | std::uint64_t{changes ? 1U : 0U} << 40U;
  }
  [[nodiscard]] static constexpr global_entry from(std::uint64_t w) noexcept {
    return {field(w, 0, 32), static_cast<wasm::type>(field(w, 32, 8)), field(w, 40, 1) != 0};
  }
};
struct table_entry {
  static constexpr std::size_t words = 2;
  std::uint32_t least{0};
  std::uint32_t most{0};
  wasm::type kind{type::function};

  [[nodiscard]] constexpr std::uint64_t first() const noexcept { return least | std::uint64_t{most} << 32U; }
  [[nodiscard]] constexpr std::uint64_t second() const noexcept { return static_cast<std::uint8_t>(kind); }
  [[nodiscard]] static constexpr table_entry from(std::uint64_t a, std::uint64_t b) noexcept {
    return {field(a, 0, 32), field(a, 32, 32), static_cast<wasm::type>(field(b, 0, 8))};
  }
};
enum class segment_mode : std::uint8_t { active, passive, declared };
/** @brief Bytes for the memory, or references for a table. */
struct segment_entry {
  static constexpr std::size_t words = 2;
  std::uint32_t offset{0}; // where it is said where they go
  std::uint32_t at{0};
  std::uint32_t count{0};
  std::uint32_t table{0};
  segment_mode mode{segment_mode::active};
  bool expressions{false};
  wasm::type kind{type::function};

  [[nodiscard]] constexpr std::uint64_t first() const noexcept { return offset | std::uint64_t{at} << 32U; }
  [[nodiscard]] constexpr std::uint64_t second() const noexcept {
    return count | std::uint64_t{table} << 32U | std::uint64_t{static_cast<std::uint8_t>(mode)} << 40U |
           std::uint64_t{expressions ? 1U : 0U} << 42U | std::uint64_t{static_cast<std::uint8_t>(kind)} << 48U;
  }
  [[nodiscard]] static constexpr segment_entry from(std::uint64_t a, std::uint64_t b) noexcept {
    return {field(a, 0, 32),
            field(a, 32, 32),
            field(b, 0, 32),
            field(b, 32, 8),
            static_cast<segment_mode>(field(b, 40, 2)),
            field(b, 42, 1) != 0,
            static_cast<wasm::type>(field(b, 48, 8))};
  }
};

enum class extern_kind : std::uint8_t { function = 0, table = 1, memory = 2, global = 3 };

/** @brief Some of the words. */
struct part {
  std::size_t first{0};
  std::uint32_t count{0}; // of things, each of which can have more than one word
};
struct memory_entry {
  std::uint32_t least{0}; // pages
  std::uint32_t most{0};
  std::uint32_t shift{16}; // of the size of a page
};
/** @brief Where the tables of a module are. */
struct layout {
  part types{};
  part functions{};
  part globals{};
  part tables{};
  part elements{};
  part data{};
  part exports{}; // where they are in the module, by name
  part jumps{};
  part imports{}; // `first` is a place in the module
  std::uint32_t imported_functions{0};
  std::uint32_t imported_globals{0};
  std::uint32_t used{0}; // words
  optional<memory_entry> memory{};
  optional<std::uint32_t> start{};
  bool grows_tables{false};
};

} // namespace detail
} // namespace reloco::wasm
