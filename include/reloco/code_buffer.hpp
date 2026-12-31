// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file code_buffer.hpp
 * @brief Machine code, or any bytes that refer to places further on: `code_buffer` grows, and fills in the distances to
 * its labels, no matter how an instruction set writes them.
 *
 * @code
 * inline constexpr auto branch_distance = reloco::make_split_field<...>(...);        // see split_field.hpp
 * constexpr auto to_branch = reloco::code_patch::field<branch_distance>();           // RISC-V: from its own start
 * constexpr auto rel32 = reloco::code_patch::relative<std::int32_t>(4);              // x86: from its own end
 *
 * reloco::code_buffer code(alloc);
 * RELOCO_ASSIGN_OR_RETURN(const auto done, code.try_label());
 * RELOCO_RETURN_IF_ERROR(code.try_put_reference(done, to_branch, 0x00000063U));      // beq x0, x0, done
 * ...
 * RELOCO_RETURN_IF_ERROR(code.try_bind(done));                                       // done is here: all are filled in
 * if (code.unresolved() == 0) use(code.bytes());
 * @endcode
 *
 * Any other way to write a distance, as over two instructions, is a function: see `code_patch`. Positions are 32 bits.
 */

#include "bit_ops.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "endian.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "split_field.hpp"
#include "typed_index.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace reloco {

/** @brief How a reference is written: which bytes hold it, and from where the distance is counted. */
class code_patch {
public:
  /** @brief Gives the bytes, as one number, with the distance in them, or an error if it does not fit. */
  using function_type = result<std::uint64_t> (*)(std::uint64_t bytes, std::int64_t distance) noexcept;

  /** @brief @p size bytes, at most 8, in the order @p order. Distances are from @p origin bytes after the first one. */
  constexpr code_patch(std::uint8_t size, function_type apply, std::int32_t origin = 0,
                       byte_order order = byte_order::little) noexcept
      : apply_(apply), origin_(origin), size_(size), order_(order) {
    RELOCO_ASSERT(size != 0 && size <= 8, "code_patch: 1 to 8 bytes");
  }
  /** @brief The whole of a signed @p T is the distance. */
  template <typename T>
  [[nodiscard]] static constexpr code_patch relative(std::int32_t origin = 0,
                                                     byte_order order = byte_order::little) noexcept {
    static_assert(std::is_integral_v<T> && std::is_signed_v<T>);
    return code_patch(sizeof(T), &whole<T>, origin, order);
  }
  /** @brief The distance is in @p Field, a `split_field` that is a `constexpr` variable. */
  template <const auto &Field>
  [[nodiscard]] static constexpr code_patch field(std::int32_t origin = 0,
                                                  byte_order order = byte_order::little) noexcept {
    using type = std::decay_t<decltype(Field)>;
    static_assert(std::is_signed_v<typename type::value_type>, "code_patch: distances are signed");
    return code_patch(sizeof(typename type::word_type), &in_field<Field>, origin, order);
  }

  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }

private:
  friend class code_buffer;
  template <typename T> static result<std::uint64_t> whole(std::uint64_t /*bytes*/, std::int64_t distance) noexcept {
    if (distance < std::numeric_limits<T>::min() || distance > std::numeric_limits<T>::max()) {
      return reloco::unexpected(error::out_of_range);
    }
    return static_cast<std::uint64_t>(distance);
  }
  template <const auto &Field>
  static result<std::uint64_t> in_field(std::uint64_t bytes, std::int64_t distance) noexcept {
    using type = std::decay_t<decltype(Field)>;
    using value = typename type::value_type;
    if (distance < std::numeric_limits<value>::min() || distance > std::numeric_limits<value>::max()) {
      return reloco::unexpected(error::out_of_range);
    }
    RELOCO_ASSIGN_OR_RETURN(const auto word,
                            Field.encode(static_cast<typename type::word_type>(bytes), static_cast<value>(distance)));
    return std::uint64_t{word};
  }

  function_type apply_;
  std::int32_t origin_;
  std::uint8_t size_;
  byte_order order_;
};

/** @brief Bytes that grow, and labels in them; see the file comment. Move-only. */
class RELOCO_OWNER code_buffer {
public:
  using label = typed_index<struct code_label_tag>;

  explicit code_buffer(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : bytes_(alloc), labels_(alloc), references_(alloc) {}

  // --- bytes ---------------------------------------------------------------------------------------------------------

  [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
  [[nodiscard]] span<const std::byte> bytes() const & noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_);
  }
  span<const std::byte> bytes() const && = delete;
  /** @brief Adds bytes, all or none. */
  [[nodiscard]] result<void> try_put(span<const std::byte> more) noexcept {
    const std::size_t at = size();
    RELOCO_RETURN_IF_ERROR(try_extend(more.size()));
    span<std::byte>(bytes_).subspan(at).copy_from(more);
    return {};
  }
  /** @brief Adds a number. */
  template <typename T, std::enable_if_t<std::is_integral_v<T> && !std::is_same_v<T, bool>, int> = 0>
  [[nodiscard]] result<void> try_put(T value, byte_order order = byte_order::little) noexcept {
    const std::size_t at = size();
    RELOCO_RETURN_IF_ERROR(try_extend(sizeof(T)));
    store(at, sizeof(T), order, static_cast<std::uint64_t>(value));
    return {};
  }
  /** @brief Adds @p filler, again and again, up to a multiple of @p alignment, a power of two. `invalid_argument` if
   * it is not a whole number of times. */
  [[nodiscard]] result<void> try_align(std::size_t alignment, span<const std::byte> filler) noexcept {
    RELOCO_ASSERT(is_power_of_two(alignment), "code_buffer: an alignment is a power of two");
    const std::size_t missing = (alignment - (size() & (alignment - 1))) & (alignment - 1);
    if (missing == 0) {
      return {};
    }
    if (filler.empty() || missing % filler.size() != 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    const std::size_t at = size();
    RELOCO_RETURN_IF_ERROR(try_extend(missing));
    for (std::size_t i = 0; i < missing; ++i) {
      bytes_[at + i] = filler[i % filler.size()];
    }
    return {};
  }
  /** @brief Writes over bytes that are there; asserts that they are. */
  void overwrite(std::size_t at, span<const std::byte> with) noexcept {
    span<std::byte>(bytes_).subspan(at, with.size()).copy_from(with);
  }

  // --- labels --------------------------------------------------------------------------------------------------------

  /** @brief A label that is nowhere yet. */
  [[nodiscard]] result<label> try_label() noexcept { return labels_.try_push_back(place{}); }
  /** @brief Puts @p l at the end of what is there now, and fills in all references to it. `out_of_range` or
   * `invalid_argument` if one of them cannot be written: then nothing has changed, and @p l is still nowhere. Asserts
   * that it was. */
  [[nodiscard]] result<void> try_bind(label l) noexcept {
    RELOCO_ASSERT(labels_[l].at == nowhere, "code_buffer: this label has a place already");
    const auto here = static_cast<std::uint32_t>(size());
    std::uint32_t count = 0;
    std::uint32_t last = none;
    for (std::uint32_t r = labels_[l].first; r != none; r = references_[r].next) {
      RELOCO_RETURN_IF_ERROR(patched(references_[r], here));
      last = r;
      ++count;
    }
    for (std::uint32_t r = labels_[l].first; r != none; r = references_[r].next) {
      if (const auto word = patched(references_[r], here); word.has_value()) {
        store(references_[r].at, references_[r].how.size_, references_[r].how.order_, *word);
      }
    }
    if (last != none) {
      references_[last].next = free_;
      free_ = labels_[l].first;
    }
    unresolved_ -= count;
    labels_[l] = place{here, none};
    return {};
  }
  /** @brief A label that is here. */
  [[nodiscard]] result<label> try_label_here() noexcept {
    return labels_.try_push_back(place{static_cast<std::uint32_t>(size()), none});
  }
  /** @brief The bytes at @p at, which have to be there, refer to @p l: they are filled in now, or when it gets its
   * place. The errors are those of `try_bind`. */
  [[nodiscard]] result<void> try_refer(label l, std::size_t at, const code_patch &how) noexcept {
    RELOCO_ASSERT(at <= size() && how.size() <= size() - at, "code_buffer: there are no such bytes");
    const reference r{how, static_cast<std::uint32_t>(at), labels_[l].first};
    if (const std::uint32_t to = labels_[l].at; to != nowhere) {
      RELOCO_ASSIGN_OR_RETURN(const std::uint64_t word, patched(r, to));
      store(at, how.size_, how.order_, word);
      return {};
    }
    std::uint32_t n = free_;
    if (n != none) {
      free_ = references_[n].next;
      references_[n] = r;
    } else {
      n = static_cast<std::uint32_t>(references_.size()); // fewer than there are bytes, or nearly
      RELOCO_RETURN_IF_ERROR(references_.try_push_back(r));
    }
    labels_[l].first = n;
    ++unresolved_;
    return {};
  }
  /** @brief Adds a number whose bits refer to @p l. After an error the buffer is as before. */
  template <typename T>
  [[nodiscard]] result<void> try_put_reference(label l, const code_patch &how, T instruction) noexcept {
    static_assert(std::is_unsigned_v<T>);
    RELOCO_ASSERT(how.size() == sizeof(T), "code_buffer: the patch is of another size");
    const std::size_t at = size();
    RELOCO_RETURN_IF_ERROR(try_put(instruction, how.order_));
    const auto done = try_refer(l, at, how);
    if (!done) {
      while (bytes_.size() > at) {
        bytes_.pop_back();
      }
    }
    return done;
  }

  /** @brief Where it is, if it has a place. */
  [[nodiscard]] optional<std::size_t> position(label l) const noexcept {
    return labels_[l].at == nowhere ? optional<std::size_t>() : optional<std::size_t>(labels_[l].at);
  }
  /** @brief How many references wait for the place of their label. */
  [[nodiscard]] std::size_t unresolved() const noexcept { return unresolved_; }

  /** @brief Begins anew, without bytes and labels. The memory stays. */
  void clear() noexcept {
    bytes_.clear();
    labels_.clear();
    references_.clear();
    free_ = none;
    unresolved_ = 0;
  }

private:
  static constexpr std::uint32_t none = UINT32_MAX;
  static constexpr std::uint32_t nowhere = UINT32_MAX;
  struct place {
    std::uint32_t at{nowhere};
    std::uint32_t first{none}; // of the references that wait
  };
  struct reference {
    code_patch how;
    std::uint32_t at;
    std::uint32_t next;
  };

  [[nodiscard]] result<void> try_extend(std::size_t more) noexcept {
    const auto size = checked_add(bytes_.size(), more);
    if (!size || *size >= nowhere) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (*size > bytes_.capacity()) {
      RELOCO_RETURN_IF_ERROR(bytes_.try_reserve(*size > 32 ? *size * 2 : 64));
    }
    return bytes_.try_resize(*size);
  }
  void store(std::size_t at, std::size_t size, byte_order order, std::uint64_t value) noexcept {
    const span<std::byte> out = span<std::byte>(bytes_).subspan(at, size);
    for (std::size_t i = 0; i < size; ++i) {
      out[order == byte_order::little ? i : size - 1 - i] = static_cast<std::byte>(value >> (8U * i) & 0xFFU);
    }
  }
  // The bytes of r if its label is at `to`.
  [[nodiscard]] result<std::uint64_t> patched(const reference &r, std::uint32_t to) const noexcept {
    const std::size_t size = r.how.size_;
    const span<const std::byte> in = span<const std::byte>(bytes_).subspan(r.at, size);
    std::uint64_t word = 0;
    for (std::size_t i = 0; i < size; ++i) {
      word |= std::to_integer<std::uint64_t>(in[r.how.order_ == byte_order::little ? i : size - 1 - i]) << (8U * i);
    }
    return r.how.apply_(word, std::int64_t{to} - (std::int64_t{r.at} + r.how.origin_));
  }

  vector<std::byte> bytes_;
  index_vector<label, place> labels_;
  vector<reference> references_;
  std::uint32_t free_{none}; // the first of `references_` that is not used
  std::size_t unresolved_{0};
};

} // namespace reloco
