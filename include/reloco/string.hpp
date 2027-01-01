// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file string.hpp
 * @brief Move-only, allocator-backed, growable character buffer with
 * fallible construction and mutation.
 *
 * `basic_string<CharT, TraitsT>` owns a heap allocation obtained through a
 * `reloco::allocator_ref` (see `allocator.hpp`), stored by value rather than
 * a reference to an externally-owned allocator, exactly like `unique_ptr`
 * (see `unique_ptr.hpp`). Every operation that can fail -- construction,
 * growth, insertion, in-bounds access -- returns `reloco::result<T>` (see
 * `error.hpp`), the one error type every fallible reloco operation returns;
 * there is no scoped `string_error` enum.
 *
 * `basic_string` implements the `try_create`/`try_allocate`/`try_clone`/
 * `try_clone_at` protocol from `concepts.hpp`, so it composes with
 * `construction_helpers` and any container built on it (e.g.
 * `reloco::unique_ptr<reloco::string>::try_create(...)` resolves through
 * `has_try_create_v`). Deep copies are always explicit: `basic_string` has
 * no copy constructor, matching `unique_ptr`; use `try_clone`/`try_clone_at`
 * to opt into a fallible deep copy.
 *
 * Read-only access to already-owned characters follows the checked/`try_*`/
 * `unsafe_*` tri-tier convention used by `string_view`/`span`/`array` (see
 * `docs/hardened-containers.md`): `at`/`front`/`back` assert on misuse and
 * stay active even when `NDEBUG` is defined, `try_at`/`try_front`/
 * `try_back` report failure through `reloco::result<...>` instead of
 * trapping, and `unsafe_at`/`unsafe_front`/`unsafe_back`/`unsafe_c_str` are
 * `RELOCO_UNSAFE`, debug-only-checked escape hatches.
 *
 * There is no small-string optimization: every non-empty `basic_string`
 * holds a single heap allocation, obtained and released exclusively through
 * its bound `allocator_ref`. An empty `basic_string` never allocates --
 * `data()` points at a shared, static, null-valued `CharT`, so callers
 * never observe a null pointer.
 *
 * `basic_string` owns a heap allocation and performs raw pointer arithmetic
 * to manage it (`allocator_ref::allocate`/`deallocate`/`reallocate`,
 * `TraitsT::copy`/`move`/`assign`): raw memory management with no
 * bounds-tracked alternative, exactly like `allocator_ref`'s own operations
 * (see `docs/extending.md`). Those statements sit in narrow
 * `RELOCO_UNSAFE("reason")` blocks, matching `allocator.hpp`/`unique_ptr.hpp`/
 * `array.hpp`; the public API itself is not marked `RELOCO_UNSAFE` except
 * where it exposes a raw,
 * unbounded, null-terminated pointer (`unsafe_c_str`).
 */

#include "allocator.hpp"
#include "array.hpp"
#include "concepts.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "detail/string_ops_base.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"
#include "string_view.hpp"
#include "type_id.hpp"
#include "utf.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename CharT, typename TraitsT = std::char_traits<CharT>>
class RELOCO_OWNER basic_string : public detail::string_ops_base<basic_string<CharT, TraitsT>, CharT, TraitsT> {
public:
  using view_type = basic_string_view<CharT, TraitsT>;
  using traits_type = TraitsT;
  using value_type = CharT;
  using allocator_type = allocator_ref;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using reference = CharT &;
  using const_reference = const CharT &;
  using pointer = CharT *;
  using const_pointer = const CharT *;
  using iterator = CharT *;
  using const_iterator = const CharT *;
  using reverse_iterator = std::reverse_iterator<iterator>;
  using const_reverse_iterator = std::reverse_iterator<const_iterator>;

  static constexpr size_type npos = view_type::npos;

  RELOCO_BLOCK_RVALUE_ACCESS(CharT);

  constexpr basic_string() noexcept : basic_string(default_allocator()) {}

  constexpr explicit basic_string(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}

  basic_string(const basic_string &) = delete;
  basic_string &operator=(const basic_string &) = delete;

  constexpr basic_string(basic_string &&other) noexcept
      : alloc_(other.alloc_), data_(other.data_), size_(other.size_), cap_(other.cap_) {
    other.data_ = nullptr;
    other.size_ = 0;
    other.cap_ = 0;
  }

  basic_string &operator=(basic_string &&other) noexcept {
    if (this != &other) {
      release();
      alloc_ = other.alloc_;
      data_ = other.data_;
      size_ = other.size_;
      cap_ = other.cap_;
      other.data_ = nullptr;
      other.size_ = 0;
      other.cap_ = 0;
    }
    return *this;
  }

  ~basic_string() noexcept { release(); }

  // ---- fallible construction / cloning (see concepts.hpp) ----

  /**
   * @brief Allocates and initializes a `basic_string` from @p sv, using the
   * given allocator.
   */
  [[nodiscard]] static result<basic_string> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                         view_type sv = view_type()) noexcept {
    basic_string str(alloc);
    if (!sv.empty()) {
      auto res = str.try_append(sv);
      if (!res)
        return reloco::unexpected(res.error());
    }
    return str;
  }

  /**
   * @brief Rust `String::from_utf8`: a string of @p bytes, which must be well-formed UTF-8
   * (`error::invalid_argument` otherwise), allocated from @p alloc.
   */
  template <typename B, std::enable_if_t<is_byte_like_v<B>, int> = 0>
  [[nodiscard]] static result<basic_string>
  try_from_utf8(span<B> bytes, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    static_assert(sizeof(CharT) == 1, "UTF-8 operations require a one-byte character type");
    const view_type text = view_type::from_bytes(bytes);
    if (!text.is_valid_utf8())
      return reloco::unexpected(error::invalid_argument);
    return try_allocate(alloc, text);
  }

  /**
   * @brief Allocates and initializes a `basic_string` from @p sv, using the
   * process-wide default allocator (see `default_allocator()`).
   */
  [[nodiscard]] static result<basic_string> try_create(view_type sv = view_type()) noexcept {
    return try_allocate(default_allocator(), sv);
  }

  /**
   * @brief Fallible deep copy using a caller-chosen allocator.
   */
  [[nodiscard]] result<basic_string> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    return try_allocate(alloc, view());
  }

  /**
   * @brief Fallible deep copy reusing this string's own allocator.
   */
  [[nodiscard]] result<basic_string> try_clone() const noexcept { return try_clone(alloc_); }

  /**
   * @brief Fallible deep copy directly into uninitialized storage.
   */
  [[nodiscard]] static result<void> try_clone_at(allocator_ref alloc, basic_string *storage,
                                                 const basic_string &source) noexcept {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      auto res = try_allocate(alloc, source.view());
      if (!res)
        return reloco::unexpected(res.error());
      new (storage) basic_string(std::move(*res));
      return {};
    }
  }

  // ---- capacity ----

  [[nodiscard]] constexpr size_type size() const noexcept { return size_; }
  [[nodiscard]] constexpr size_type length() const noexcept { return size_; }
  [[nodiscard]] constexpr size_type capacity() const noexcept { return cap_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }
  // Returns a copy of the allocator handle, not an alias of this object.
  [[nodiscard]] constexpr allocator_ref get_allocator() const & noexcept { return alloc_; }

  // Returns a copy of the allocator handle, not an alias of this object.
  [[nodiscard]] constexpr allocator_ref get_allocator() const && = delete;

  /**
   * @brief Ensures capacity for at least @p new_cap characters (excluding
   * the trailing null terminator), growing the backing allocation if
   * needed.
   */
  [[nodiscard]] result<void> try_reserve(size_type new_cap) & noexcept {
    RELOCO_UNSAFE("Moves the contents into a new block and frees the old one, which only this owner refers to.") {
      if (new_cap <= cap_)
        return {};

      const auto chars = checked_add<size_type>(new_cap, 1U);
      const auto bytes = chars ? checked_mul<size_type>(*chars, sizeof(CharT)) : chars;
      if (!bytes)
        return reloco::unexpected(bytes.error());
      const size_type required_bytes = *bytes;

      if (cap_ > 0) {
        if (auto res = alloc_.expand_in_place(data_, (cap_ + 1) * sizeof(CharT), required_bytes); res) {
          // Absorb the actual expanded size in bytes returned by expand_in_place
          cap_ = (*res / sizeof(CharT)) - 1;
          return {};
        }
      }

      auto res = cap_ == 0 ? alloc_.allocate(required_bytes, alignof(CharT))
                           : detail::reallocate_bytes(alloc_, data_, (cap_ + 1) * sizeof(CharT), required_bytes,
                                                      alignof(CharT));
      if (!res)
        return reloco::unexpected(res.error());

      data_ = static_cast<CharT *>(res->ptr);
      // Absorb the actual allocated block size from the returned mem_block
      cap_ = (res->size / sizeof(CharT)) - 1;
      data_[size_] = CharT();
      return {};
    }
  }

  /**
   * @brief Releases unused capacity back to the allocator, if supported.
   */
  [[nodiscard]] result<void> shrink_to_fit() & noexcept { return try_shrink_to(0); }

  /**
   * @brief Rust `String::shrink_to`: releases capacity above the larger of `size()` and @p min_capacity; never
   * grows. On failure the string is unchanged.
   */
  [[nodiscard]] result<void> try_shrink_to(size_type min_capacity) & noexcept {
    const size_type target = std::max(size_, min_capacity);
    if (cap_ <= target)
      return {};

    result<mem_block> res = reloco::unexpected(error::allocation_failed);
    RELOCO_UNSAFE("data_ is this string's block from alloc_, of (cap_ + 1) characters; the new size keeps the "
                  "size_ characters and the terminator") {
      res = detail::reallocate_bytes(alloc_, data_, (cap_ + 1) * sizeof(CharT), (target + 1) * sizeof(CharT),
                                     alignof(CharT));
    }
    if (!res)
      return reloco::unexpected(res.error());

    RELOCO_UNSAFE(
        "res holds the block reallocate_bytes returned for this string's characters, which now replaces data_") {
      data_ = static_cast<CharT *>(res->ptr);
    }
    cap_ = target;
    return {};
  }

  // ---- mutation ----

  [[nodiscard]] result<void> try_assign(view_type sv) & noexcept {
    if (sv.empty()) {
      size_ = 0;
      RELOCO_UNSAFE("data_ points to a buffer of cap_ + 1 characters whenever cap_ > 0, and size_ never exceeds cap_") {
        if (cap_ > 0) // with no buffer, data() is the shared empty string, already terminated
          data_[0] = CharT();
      }
      return {};
    }

    const auto materialized = materialize_if_aliasing(sv);
    if (materialized && !*materialized)
      return reloco::unexpected(materialized->error());
    const view_type from = materialized ? (*materialized)->view() : sv;

    const size_type new_size = from.size();
    if (new_size > cap_) {
      auto res = try_reserve(std::max(cap_ * 2, new_size));
      if (!res)
        return res;
    }

    TraitsT::copy(data_, from.data(), from.size());
    size_ = new_size;
    RELOCO_UNSAFE("data_ points to a buffer of cap_ + 1 characters whenever cap_ > 0, and size_ never exceeds cap_") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_append(view_type sv) & noexcept {
    if (sv.empty())
      return {};

    const auto materialized = materialize_if_aliasing(sv);
    if (materialized && !*materialized)
      return reloco::unexpected(materialized->error());
    const view_type from = materialized ? (*materialized)->view() : sv;

    const size_type new_size = size_ + from.size();
    if (new_size > cap_) {
      auto res = try_reserve(std::max(cap_ * 2, new_size));
      if (!res)
        return res;
    }

    TraitsT::copy(data_ + size_, from.data(), from.size());
    size_ = new_size;
    RELOCO_UNSAFE("the buffer was grown to hold size_ characters plus the terminator above") { data_[size_] = CharT(); }
    return {};
  }

  [[nodiscard]] result<void> try_push_back(CharT ch) & noexcept { return try_append(view_type(&ch, 1)); }

  /**
   * @brief Appends every view in order, growing at most once. On failure the string is unchanged.
   * @note Views aliasing this string are safe (they are first gathered into a temporary).
   */
  template <class... Vs> [[nodiscard]] result<void> try_append_all(const Vs &...parts) & noexcept {
    static_assert(sizeof...(Vs) > 0 && (std::is_convertible_v<const Vs &, view_type> && ...),
                  "every part must be convertible to the string view type");
    const array<view_type, sizeof...(Vs)> views{{static_cast<view_type>(parts)...}};
    size_type total = 0;
    for (const view_type v : views) {
      if (v.size() > static_cast<size_type>(-1) - 1 - total)
        return reloco::unexpected(error::capacity_exceeded);
      total += v.size();
    }
    if (total == 0)
      return {}; // an empty string may have no buffer
    bool any_alias = false;
    for (const view_type v : views)
      any_alias = any_alias || aliases(v);
    if (any_alias) {
      auto joined = try_allocate(alloc_, view_type());
      if (!joined)
        return reloco::unexpected(joined.error());
      if (auto r = joined->try_reserve(total); !r)
        return r;
      for (const view_type v : views)
        if (auto r = joined->try_append(v); !r)
          return r;
      return try_append(joined->view());
    }
    if (size_ + total > cap_)
      if (auto r = try_reserve(size_ + total); !r)
        return r;
    for (const view_type v : views)
      TraitsT::copy(data_ + size_, v.data(), v.size()), size_ += v.size();
    RELOCO_UNSAFE("the buffer was grown to hold size_ characters plus the terminator above") { data_[size_] = CharT(); }
    return {};
  }

  /** @brief Builds a new string from the concatenation of @p parts (one allocation). */
  template <class... Vs> [[nodiscard]] static result<basic_string> try_concat(const Vs &...parts) noexcept {
    static_assert(sizeof...(Vs) > 0 && (std::is_convertible_v<const Vs &, view_type> && ...),
                  "every part must be convertible to the string view type");
    auto out = try_create(view_type());
    if (!out)
      return out;
    if (auto r = out->try_append_all(parts...); !r)
      return reloco::unexpected(r.error());
    return out;
  }

  /** @brief `try_concat` with an explicit allocator. */
  template <class... Vs>
  [[nodiscard]] static result<basic_string> try_allocate_concat(allocator_ref alloc RELOCO_LIFETIMEBOUND, const Vs &...parts) noexcept {
    static_assert(sizeof...(Vs) > 0 && (std::is_convertible_v<const Vs &, view_type> && ...),
                  "every part must be convertible to the string view type");
    auto out = try_allocate(alloc, view_type());
    if (!out)
      return out;
    if (auto r = out->try_append_all(parts...); !r)
      return reloco::unexpected(r.error());
    return out;
  }

  /** @brief Joins @p items with @p separator between each (no trailing separator); empty input gives an empty string.
   */
  template <class Range>
  [[nodiscard]] static result<basic_string> try_join(const Range &items, view_type separator) noexcept {
    auto out = try_create(view_type());
    if (!out)
      return out;
    bool first = true;
    for (const auto &item : items) {
      if (!first)
        if (auto r = out->try_append(separator); !r)
          return reloco::unexpected(r.error());
      first = false;
      if (auto r = out->try_append(static_cast<view_type>(item)); !r)
        return reloco::unexpected(r.error());
    }
    return out;
  }

  void pop_back() & noexcept {
    RELOCO_ASSERT(!empty(), "pop_back() called on empty string");
    --size_;
    RELOCO_UNSAFE("the string was checked not to be empty, so the buffer exists and size_ is below cap_") {
      data_[size_] = CharT();
    }
  }

  [[nodiscard]] result<void> try_pop_back() & noexcept {
    if (empty())
      return reloco::unexpected(error::container_empty);
    --size_;
    RELOCO_UNSAFE("the string was checked not to be empty, so the buffer exists and size_ is below cap_") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_insert(size_type pos, view_type sv) & noexcept {
    if (pos > size_)
      return reloco::unexpected(error::out_of_bounds);
    if (sv.empty())
      return {};

    const auto materialized = materialize_if_aliasing(sv);
    if (materialized && !*materialized)
      return reloco::unexpected(materialized->error());
    const view_type from = materialized ? (*materialized)->view() : sv;

    const size_type len = from.size();
    if (size_ + len > cap_) { // grow only when needed, as try_append does: doubling every time grows exponentially
      auto res = try_reserve(std::max(cap_ * 2, size_ + len));
      if (!res)
        return res;
    }

    TraitsT::move(data_ + pos + len, data_ + pos, size_ - pos);
    TraitsT::copy(data_ + pos, from.data(), len);

    size_ += len;
    RELOCO_UNSAFE("the buffer was grown to hold size_ characters plus the terminator above") { data_[size_] = CharT(); }
    return {};
  }

  // ---- UTF-8 (one-byte characters): Rust's String char operations ----

  /** @brief Rust `String::insert_str`: inserts @p sv at @p pos, which must be a character boundary. */
  [[nodiscard]] result<void> try_insert_str(size_type pos, view_type sv) & noexcept {
    static_assert(sizeof(CharT) == 1, "UTF-8 operations require a one-byte character type");
    if (pos > size_)
      return reloco::unexpected(error::out_of_bounds);
    if (!view().is_char_boundary(pos))
      return reloco::unexpected(error::invalid_argument);
    return try_insert(pos, sv);
  }

  /** @brief Rust `String::insert`: inserts the UTF-8 encoding of @p ch at character boundary @p pos. */
  [[nodiscard]] result<void> try_insert_char(size_type pos, char32_t ch) & noexcept {
    static_assert(sizeof(CharT) == 1, "UTF-8 operations require a one-byte character type");
    const utf8_encoded encoded = encode_utf8(ch);
    if (encoded.length == 0)
      return reloco::unexpected(error::invalid_argument);
    return try_insert_str(pos, view_type(encoded.view()));
  }

  /** @brief Rust `String::push`: appends the UTF-8 encoding of @p ch. */
  [[nodiscard]] result<void> try_push_char(char32_t ch) & noexcept { return try_insert_char(size_, ch); }

  /** @brief Rust `String::pop`: removes and returns the last code point, or `nullopt` if the string is empty. */
  [[nodiscard]] optional<char32_t> pop_char() & noexcept {
    static_assert(sizeof(CharT) == 1, "UTF-8 operations require a one-byte character type");
    if (empty())
      return nullopt;
    const size_type start = view().floor_char_boundary(size_ - 1);
    const char32_t ch = decode_utf8(view(), start).code_point;
    erase(start);
    return ch;
  }

  /**
   * @brief Rust `String::remove`: removes and returns the code point starting at @p pos, which must be a character
   * boundary inside the string.
   */
  [[nodiscard]] result<char32_t> try_remove_char(size_type pos) & noexcept {
    static_assert(sizeof(CharT) == 1, "UTF-8 operations require a one-byte character type");
    if (pos >= size_)
      return reloco::unexpected(error::out_of_bounds);
    if (!view().is_char_boundary(pos))
      return reloco::unexpected(error::invalid_argument);
    const utf_decoded d = decode_utf8(view(), pos);
    erase(pos, d.length);
    return d.code_point;
  }

  void erase(size_type pos = 0, size_type count = npos) & noexcept {
    RELOCO_ASSERT(pos <= size_, "erase() position out of bounds");
    const size_type actual = std::min(count, size_ - pos);
    if (actual == 0)
      return;
    TraitsT::move(data_ + pos, data_ + pos + actual, size_ - pos - actual);
    size_ -= actual;
    RELOCO_UNSAFE("erase only shrinks a non-empty string, whose buffer holds size_ characters plus the terminator") {
      data_[size_] = CharT();
    }
  }

  [[nodiscard]] result<void> try_erase(size_type pos = 0, size_type count = npos) & noexcept {
    if (pos > size_)
      return reloco::unexpected(error::out_of_bounds);
    const size_type actual = std::min(count, size_ - pos);
    if (actual == 0)
      return {};
    TraitsT::move(data_ + pos, data_ + pos + actual, size_ - pos - actual);
    size_ -= actual;
    RELOCO_UNSAFE("erase only shrinks a non-empty string, whose buffer holds size_ characters plus the terminator") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_resize(size_type count, CharT ch = CharT()) & noexcept {
    if (count <= size_) {
      size_ = count;
      RELOCO_UNSAFE("data_ points to a buffer of cap_ + 1 characters whenever cap_ > 0, and the buffer was grown to "
                    "hold count characters") {
        if (cap_ > 0)
          data_[size_] = CharT();
      }
      return {};
    }

    auto res = try_reserve(count);
    if (!res)
      return res;

    TraitsT::assign(data_ + size_, count - size_, ch);
    size_ = count;
    RELOCO_UNSAFE("data_ points to a buffer of cap_ + 1 characters whenever cap_ > 0, and the buffer was grown to hold "
                  "count characters") {
      data_[size_] = CharT();
    }
    return {};
  }

  /** @brief Rust `String::truncate`: keeps the first @p new_size characters; does nothing if there are no more. */
  void truncate(size_type new_size) & noexcept {
    if (new_size < size_) {
      size_ = new_size;
      RELOCO_UNSAFE("the string was longer, so the buffer exists and size_ is below cap_") { data_[size_] = CharT(); }
    }
  }

  void clear() & noexcept {
    size_ = 0;
    RELOCO_UNSAFE("data_ points to a buffer of cap_ + 1 characters whenever cap_ > 0") {
      if (cap_ > 0)
        data_[0] = CharT();
    }
  }

  // ---- element access (checked / fallible / explicitly-unsafe tiers) ----

  [[nodiscard]] reference operator[](size_type pos) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(pos < size_, "string index out of bounds");
    RELOCO_UNSAFE("pos was checked to be below size_ above") { return data_[pos]; }
  }

  [[nodiscard]] const_reference operator[](size_type pos) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(pos < size_, "string index out of bounds");
    RELOCO_UNSAFE("pos was checked to be below size_ above") { return data_[pos]; }
  }

  [[nodiscard]] reference at(size_type pos) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(pos < size_, "string index out of bounds");
    RELOCO_UNSAFE("pos was checked to be below size_ above") { return data_[pos]; }
  }

  [[nodiscard]] const_reference at(size_type pos) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(pos < size_, "string index out of bounds");
    RELOCO_UNSAFE("pos was checked to be below size_ above") { return data_[pos]; }
  }

  [[nodiscard]] result<CharT &> try_at(size_type pos) & noexcept RELOCO_LIFETIMEBOUND {
    if (pos >= size_)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("pos was checked to be below size_ above") { return data_[pos]; }
  }

  [[nodiscard]] result<const CharT &>
  try_at(size_type pos) const & noexcept RELOCO_LIFETIMEBOUND {
    if (pos >= size_)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("pos was checked to be below size_ above") { return data_[pos]; }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") reference
      unsafe_at(size_type pos) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass an index below size()") {
      RELOCO_DEBUG_ASSERT(pos < size_, "string index out of bounds");
      return data_[pos];
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") const_reference
      unsafe_at(size_type pos) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers pass an index below size()") {
      RELOCO_DEBUG_ASSERT(pos < size_, "string index out of bounds");
      return data_[pos];
    }
  }

  [[nodiscard]] reference front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "front() called on empty string");
    RELOCO_UNSAFE("the string was checked not to be empty") { return data_[0]; }
  }

  [[nodiscard]] const_reference front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "front() called on empty string");
    RELOCO_UNSAFE("the string was checked not to be empty") { return data_[0]; }
  }

  [[nodiscard]] result<CharT &> try_front() & noexcept RELOCO_LIFETIMEBOUND {
    if (empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the string was checked not to be empty") { return data_[0]; }
  }

  [[nodiscard]] result<const CharT &> try_front() const & noexcept RELOCO_LIFETIMEBOUND {
    if (empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the string was checked not to be empty") { return data_[0]; }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") reference
      unsafe_front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers ensure it is not empty") {
      RELOCO_DEBUG_ASSERT(!empty(), "front() called on empty string");
      return data_[0];
    }
  }

  [[nodiscard]] reference back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "back() called on empty string");
    RELOCO_UNSAFE("the string was checked not to be empty, so size_ - 1 is a valid index") { return data_[size_ - 1]; }
  }

  [[nodiscard]] const_reference back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(!empty(), "back() called on empty string");
    RELOCO_UNSAFE("the string was checked not to be empty, so size_ - 1 is a valid index") { return data_[size_ - 1]; }
  }

  [[nodiscard]] result<CharT &> try_back() & noexcept RELOCO_LIFETIMEBOUND {
    if (empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the string was checked not to be empty, so size_ - 1 is a valid index") {
      return data_[size_ - 1];
    }
  }

  [[nodiscard]] result<const CharT &> try_back() const & noexcept RELOCO_LIFETIMEBOUND {
    if (empty())
      return reloco::unexpected(error::container_empty);
    RELOCO_UNSAFE("the string was checked not to be empty, so size_ - 1 is a valid index") {
      return data_[size_ - 1];
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") reference
      unsafe_back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("callers ensure it is not empty") {
      RELOCO_DEBUG_ASSERT(!empty(), "back() called on empty string");
      return data_[size_ - 1];
    }
  }

  [[nodiscard]] const_pointer data() const & noexcept RELOCO_LIFETIMEBOUND { return data_ ? data_ : empty_char(); }

  [[nodiscard]] pointer data() & noexcept RELOCO_LIFETIMEBOUND { return data_ ? data_ : empty_char(); }

  /**
   * @brief Returns a null-terminated pointer suitable for C-string interop.
   *
   * Marked `RELOCO_UNSAFE`: like `unique_ptr::unsafe_get`,
   * this hands out a raw pointer with no bounds tracking of its own -- the
   * caller must not read past the null terminator or outlive `*this`.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers do not use the pointer after the string changes or is destroyed") const_pointer
      unsafe_c_str() const & noexcept RELOCO_LIFETIMEBOUND {
    return data_ ? data_ : empty_char();
  }

  [[nodiscard]] RELOCO_UNSAFE("callers do not use the pointer after the string changes or is destroyed") const_pointer
      unsafe_c_str() const && = delete;

  /**
   * @brief Copies the contents into a new string type @p Other (e.g. `string`, `sso_string<N>`,
   * `inline_string<N>`) via its `try_create(view)`.
   */
  template <typename Other> [[nodiscard]] result<Other> try_convert_to() const noexcept {
    if constexpr (has_try_allocate_v<Other, decltype(view())>) {
      return Other::try_allocate(alloc_, view());
    } else {
      return Other::try_create(view());
    }
  }

  /// `try_convert_to` with an explicit allocator (`Other::try_allocate`); not available for `inline_string`.
  template <typename Other> [[nodiscard]] result<Other> try_convert_to(allocator_ref alloc) const noexcept {
    return Other::try_allocate(alloc, view());
  }

  /// Creates a new string of the same kind holding a copy of @p sv (used by `try_split_off` / `try_drain`).
  [[nodiscard]] result<basic_string> try_create_like(view_type sv) const noexcept { return try_allocate(alloc_, sv); }

  [[nodiscard]] view_type view() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the characters are this object's own, and the length counts those written") {
      return view_type(data(), size_);
    }
  }

  // Mirrors std::string: implicit conversion to a string view.
  [[nodiscard]] operator view_type() const & noexcept RELOCO_LIFETIMEBOUND { return view(); }

  // std-interop-begin: bridge to std::string_view
  // Mirrors std::string: implicit conversion to a string view.
  [[nodiscard]] operator std::basic_string_view<CharT, TraitsT>() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("data() points at size_ live characters of this string, which the view borrows (lifetimebound)") {
      return std::basic_string_view<CharT, TraitsT>(data(), size_);
    }
  }
  // std-interop-end

  // std-interop-begin: opt-in conversion to std::basic_string for interop
  // with APIs that already speak std::string; never used internally.
  explicit operator std::basic_string<CharT, TraitsT>() const noexcept {
    RELOCO_UNSAFE("data() points at size_ live characters of this string, copied into the new std::basic_string") {
      return std::basic_string<CharT, TraitsT>(data(), size_);
    }
  }
  // std-interop-end

  // ---- iteration ----

  [[nodiscard]] iterator begin() & noexcept RELOCO_LIFETIMEBOUND { return data(); }
  [[nodiscard]] iterator end() & noexcept RELOCO_LIFETIMEBOUND { return data() + size_; }
  [[nodiscard]] const_iterator begin() const & noexcept RELOCO_LIFETIMEBOUND { return data(); }
  [[nodiscard]] const_iterator end() const & noexcept RELOCO_LIFETIMEBOUND { return data() + size_; }
  [[nodiscard]] const_iterator cbegin() const & noexcept RELOCO_LIFETIMEBOUND { return data(); }
  [[nodiscard]] const_iterator cend() const & noexcept RELOCO_LIFETIMEBOUND { return data() + size_; }
  [[nodiscard]] reverse_iterator rbegin() & noexcept RELOCO_LIFETIMEBOUND { return reverse_iterator(end()); }
  [[nodiscard]] reverse_iterator rend() & noexcept RELOCO_LIFETIMEBOUND { return reverse_iterator(begin()); }
  [[nodiscard]] const_reverse_iterator rbegin() const & noexcept RELOCO_LIFETIMEBOUND {
    return const_reverse_iterator(end());
  }
  [[nodiscard]] const_reverse_iterator rend() const & noexcept RELOCO_LIFETIMEBOUND {
    return const_reverse_iterator(begin());
  }

  // ---- searching ----

  // Comparison operators: see detail::string_ops_base (transparent across every string type).

private:
  /** @brief The shared terminator of every empty string: checked access stops before it (size 0). */
  static CharT *empty_char() noexcept {
    static CharT value{};
    return &value;
  }

  /**
   * @brief Reports whether @p sv references bytes inside this string's own
   * live content -- i.e. whether it is (or was derived from) `this->view()`
   * or a substring of it.
   *
   * Guards every mutator that takes a `view_type` (`try_assign`,
   * `try_append`, `try_insert`) against self-referential calls like
   * `s.try_append(s.view())`: without this check, growing the buffer could
   * free the very memory @p sv still points at, and even without growth,
   * `TraitsT::copy`/`move` do not tolerate every possible overlap between
   * the shifted destination and an aliased source.
   */
  [[nodiscard]] bool aliases(view_type sv) const noexcept {
    return data_ != nullptr && !sv.empty() && sv.data() >= data_ && sv.data() < data_ + size_;
  }

  /**
   * @brief If @p sv aliases this string's own buffer (see @ref aliases),
   * returns an independent, freshly allocated copy of its contents;
   * otherwise returns `nullopt` so the caller can use @p sv directly.
   *
   * The returned `result<basic_string>` may itself hold an allocation
   * failure, which the caller must propagate.
   */
  [[nodiscard]] optional<result<basic_string>> materialize_if_aliasing(view_type sv) const noexcept {
    if (!aliases(sv))
      return nullopt;
    basic_string copy(alloc_);
    if (auto res = copy.try_reserve(sv.size()); !res)
      return result<basic_string>(reloco::unexpected(res.error()));
    TraitsT::copy(copy.data_, sv.data(), sv.size());
    copy.size_ = sv.size();
    RELOCO_UNSAFE(
        "data_ points to a buffer of cap_ + 1 characters after the reservation, which is at least sv.size()") {
      copy.data_[copy.size_] = CharT();
    }
    return result<basic_string>(std::move(copy));
  }

  void release() noexcept {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      if (cap_ > 0)
        alloc_.deallocate(data_, (cap_ + 1) * sizeof(CharT));
      data_ = nullptr;
      size_ = 0;
      cap_ = 0;
    }
  }

  allocator_ref alloc_{};
  CharT *data_{nullptr};
  size_type size_{0};
  size_type cap_{0};
};

using string = basic_string<char>;
using wstring = basic_string<wchar_t>;

/**
 * @brief `basic_string` only holds an `allocator_ref`, a `CharT *`, and two
 * sizes -- no pointer back into itself, and its heap buffer never contains
 * a pointer to the `basic_string` object. True regardless of `CharT`/
 * `TraitsT`.
 */
template <typename CharT, typename TraitsT>
struct RELOCO_UNSAFE("it holds pointers to memory it owns or shares, sizes and an allocator reference: nothing refers "
                     "to its own address, so copying its bytes moves it")
    is_trivially_relocatable<basic_string<CharT, TraitsT>> : std::true_type {};

} // namespace reloco

// See `type_id.hpp` for the full `RELOCO_TYPE_ID_NAME` rationale; only the
// two common instantiations are named here, not the generic
// `basic_string<CharT, TraitsT>` template itself.
RELOCO_TYPE_ID_NAME(reloco::string, "reloco::string");
RELOCO_TYPE_ID_NAME(reloco::wstring, "reloco::wstring");

namespace std {

template <typename CharT, typename TraitsT> struct hash<reloco::basic_string<CharT, TraitsT>> {
  [[nodiscard]] size_t operator()(const reloco::basic_string<CharT, TraitsT> &value) const noexcept {
    return hash<basic_string_view<CharT, TraitsT>>{}(value); // std-interop-ok: bridge to std::string_view
  }
};

} // namespace std
