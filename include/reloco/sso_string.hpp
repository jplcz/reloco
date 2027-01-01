// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sso_string.hpp
 * @brief Move-only, allocator-backed, growable character buffer with an
 * inline small-string optimization (SSO) buffer, mirroring the fallible
 * construction/mutation API of `reloco::basic_string`.
 *
 * `basic_sso_string<CharT, TraitsT>` behaves exactly like
 * `reloco::basic_string`: same `try_create`/`try_allocate`/`try_clone`/
 * `try_clone_at` protocol, same fallible mutators returning
 * `reloco::result<...>`, same checked/`try_*`/`unsafe_*` read-access tiers.
 * The one difference is storage: strings whose size never exceeds
 * `RELOCO_SSO_STRING_CAPACITY` characters (15 by default; see below) live
 * entirely inside the object itself, in a fixed-size buffer, and never
 * touch the allocator at all. Growing past that inline capacity
 * transparently falls back to a heap allocation obtained through the
 * bound `allocator_ref`, exactly like `basic_string` does from the start.
 * `shrink_to_fit()` can move a string that has shrunk back down to
 * `RELOCO_SSO_STRING_CAPACITY` or fewer characters back into the inline
 * buffer, releasing the heap allocation.
 *
 * This inline buffer is *self-referencing*: while a `basic_sso_string` is
 * in the small/inline state, its internal `data()` pointer points inside
 * the object itself. Unlike `basic_string` (whose heap pointer is never
 * self-referential and is therefore unconditionally trivially
 * relocatable), `basic_sso_string` can never be safely relocated with a
 * raw `memcpy` -- doing so while an instance is small would leave the
 * relocated copy's `data()` pointer dangling into the old object's
 * memory. Accordingly, `is_trivially_relocatable<basic_sso_string<...>>`
 * is unconditionally `false`; containers built on `is_trivially_relocatable`
 * (`vector`, `inline_vector`, `flat_set`, `flat_map`, ...) always use their
 * slower, safe, per-element move path for `basic_sso_string` elements.
 *
 * The inline capacity is a single, process-wide, compile-time constant:
 * define `RELOCO_SSO_STRING_CAPACITY` (via a compiler `-D` flag or
 * `reloco_user_config.hpp`, see `reloco_config.hpp`) to override the
 * default of 15 characters. It is not a template parameter, so every
 * `basic_sso_string<CharT, TraitsT>` instantiation in a program shares the
 * same inline capacity.
 *
 * Use `basic_sso_string` instead of `basic_string` when most expected
 * string values are short (fitting within the inline capacity) and
 * avoiding an allocation for them matters more than keeping the type
 * trivially relocatable. Use `basic_string` when relocatability matters
 * (e.g. as the element type of a `vector`/`flat_set` that is grown/erased
 * from frequently) or when strings are typically long enough that SSO
 * would rarely apply.
 */

#include "allocator.hpp"
#include "concepts.hpp"
#include "contiguous_iterator.hpp"
#include "default_allocator.hpp"
#include "detail/assert.hpp"
#include "detail/string_ops_base.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "iterator.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "relocatable.hpp"
#include "rvalue_safety.hpp"
#include "string_view.hpp"
#include "type_id.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#ifndef RELOCO_SSO_STRING_CAPACITY
#define RELOCO_SSO_STRING_CAPACITY 15
#endif

// The capacity sets sso_string's layout: every RELOCO_SHARED module must agree (detail/abi_check.hpp).
#include "detail/abi_check.hpp"
RELOCO_DETAIL_ABI_CHECK(RELOCO_DETAIL_ABI_CAT(sso_string_capacity_, RELOCO_SSO_STRING_CAPACITY));

namespace reloco {

template <typename CharT, typename TraitsT = std::char_traits<CharT>>
class RELOCO_OWNER basic_sso_string : public detail::string_ops_base<basic_sso_string<CharT, TraitsT>, CharT, TraitsT> {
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

  static constexpr size_type npos = view_type::npos;
  static constexpr size_type sso_capacity = RELOCO_SSO_STRING_CAPACITY;

  RELOCO_BLOCK_RVALUE_ACCESS(CharT);
  RELOCO_GENERATE_DYNAMIC_CONTIGUOUS_ITERATORS(char, basic_sso_string, data(), size())
  RELOCO_GENERATE_ITER()

  constexpr basic_sso_string() noexcept : basic_sso_string(default_allocator()) {}

  constexpr explicit basic_sso_string(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : alloc_(alloc) {}

  basic_sso_string(const basic_sso_string &) = delete;
  basic_sso_string &operator=(const basic_sso_string &) = delete;

  basic_sso_string(basic_sso_string &&other) noexcept : alloc_(other.alloc_) {
    if (other.is_inline()) {
      TraitsT::copy(sso_buf_, other.sso_buf_, other.size_ + 1);
      data_ = sso_buf_;
      size_ = other.size_;
      cap_ = sso_capacity;
    } else {
      data_ = other.data_;
      size_ = other.size_;
      cap_ = other.cap_;
    }
    other.reset_to_empty_inline();
  }

  basic_sso_string &operator=(basic_sso_string &&other) noexcept {
    if (this != &other) {
      release();
      alloc_ = other.alloc_;
      if (other.is_inline()) {
        TraitsT::copy(sso_buf_, other.sso_buf_, other.size_ + 1);
        data_ = sso_buf_;
        size_ = other.size_;
        cap_ = sso_capacity;
      } else {
        data_ = other.data_;
        size_ = other.size_;
        cap_ = other.cap_;
      }
      other.reset_to_empty_inline();
    }
    return *this;
  }

  ~basic_sso_string() noexcept { release(); }

  // ---- fallible construction / cloning (see concepts.hpp) ----

  /**
   * @brief Allocates and initializes a `basic_sso_string` from @p sv, using
   * the given allocator.
   */
  [[nodiscard]] static result<basic_sso_string> try_allocate(allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                             view_type sv = view_type()) noexcept {
    basic_sso_string str(alloc);
    if (!sv.empty()) {
      auto res = str.try_append(sv);
      if (!res)
        return reloco::unexpected(res.error());
    }
    return str;
  }

  /**
   * @brief Allocates and initializes a `basic_sso_string` from @p sv, using
   * the process-wide default allocator (see `default_allocator()`).
   */
  [[nodiscard]] static result<basic_sso_string> try_create(view_type sv = view_type()) noexcept {
    return try_allocate(default_allocator(), sv);
  }

  /**
   * @brief Fallible deep copy using a caller-chosen allocator.
   */
  [[nodiscard]] result<basic_sso_string> try_clone(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    return try_allocate(alloc, view());
  }

  /**
   * @brief Fallible deep copy reusing this string's own allocator.
   */
  [[nodiscard]] result<basic_sso_string> try_clone() const noexcept { return try_clone(alloc_); }

  /**
   * @brief Fallible deep copy directly into uninitialized storage.
   */
  [[nodiscard]] static result<void> try_clone_at(allocator_ref alloc, basic_sso_string *storage,
                                                 const basic_sso_string &source) noexcept {
    RELOCO_UNSAFE("Constructs the value in place, in storage this object owns that holds no live value yet.") {
      auto res = try_allocate(alloc, source.view());
      if (!res)
        return reloco::unexpected(res.error());
      new (storage) basic_sso_string(std::move(*res));
      return {};
    }
  }

  // ---- capacity ----

  [[nodiscard]] constexpr size_type size() const noexcept { return size_; }
  [[nodiscard]] constexpr size_type length() const noexcept { return size_; }
  [[nodiscard]] constexpr size_type capacity() const noexcept { return cap_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }
  // The allocator is externally owned, not part of this object; the handle may outlive it.
  [[nodiscard]] constexpr allocator_ref get_allocator() const noexcept { return alloc_; }
  [[nodiscard]] constexpr bool is_inline() const noexcept { return data_ == sso_buf_; }

  /**
   * @brief Ensures capacity for at least @p new_cap characters (excluding
   * the trailing null terminator), growing the backing allocation (or
   * promoting out of the inline buffer) if needed.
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

      if (is_inline()) {
        auto res = alloc_.allocate(required_bytes, alignof(CharT));
        if (!res)
          return reloco::unexpected(res.error());
        auto *new_data = static_cast<CharT *>(res->ptr);
        TraitsT::copy(new_data, sso_buf_, size_ + 1);
        data_ = new_data;
        // Absorb any extra capacity provided by the allocator (e.g. SLAB bin sizing)
        cap_ = (res->size / sizeof(CharT)) - 1;
        return {};
      }

      // expand_in_place returns result<std::size_t> representing the actual new size in bytes
      if (auto res = alloc_.expand_in_place(data_, (cap_ + 1) * sizeof(CharT), required_bytes); res) {
        cap_ = (*res / sizeof(CharT)) - 1;
        return {};
      }

      auto res = detail::reallocate_bytes(alloc_, data_, (cap_ + 1) * sizeof(CharT), required_bytes, alignof(CharT));
      if (!res)
        return reloco::unexpected(res.error());

      data_ = static_cast<CharT *>(res->ptr);
      cap_ = (res->size / sizeof(CharT)) - 1;
      data_[size_] = CharT();
      return {};
    }
  }

  /**
   * @brief Releases unused capacity back to the allocator, if supported,
   * moving back into the inline buffer when the current content once
   * again fits within `sso_capacity`.
   */
  [[nodiscard]] result<void> shrink_to_fit() & noexcept {
    RELOCO_UNSAFE("Moves the contents into a new block and frees the old one, which only this owner refers to.") {
      if (is_inline())
        return {};

      if (size_ <= sso_capacity) {
        TraitsT::copy(sso_buf_, data_, size_);
        sso_buf_[size_] = CharT();
        alloc_.deallocate(data_, (cap_ + 1) * sizeof(CharT));
        data_ = sso_buf_;
        cap_ = sso_capacity;
        return {};
      }

      if (cap_ <= size_)
        return {};

      auto res = detail::reallocate_bytes(alloc_, data_, (cap_ + 1) * sizeof(CharT), (size_ + 1) * sizeof(CharT),
                                          alignof(CharT));
      if (!res)
        return reloco::unexpected(res.error());

      data_ = static_cast<CharT *>(res->ptr);
      cap_ = size_;
      return {};
    }
  }

  // ---- mutation ----

  [[nodiscard]] result<void> try_assign(view_type sv) & noexcept {
    if (sv.empty()) {
      size_ = 0;
      RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                    "terminator slot exists") {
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
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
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
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_push_back(CharT ch) & noexcept { return try_append(view_type(&ch, 1)); }

  void pop_back() & noexcept {
    RELOCO_ASSERT(!empty(), "pop_back() called on empty string");
    --size_;
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
      data_[size_] = CharT();
    }
  }

  [[nodiscard]] result<void> try_pop_back() & noexcept {
    if (empty())
      return reloco::unexpected(error::container_empty);
    --size_;
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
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
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  void erase(size_type pos = 0, size_type count = npos) & noexcept {
    RELOCO_ASSERT(pos <= size_, "erase() position out of bounds");
    const size_type actual = std::min(count, size_ - pos);
    if (actual == 0)
      return;
    TraitsT::move(data_ + pos, data_ + pos + actual, size_ - pos - actual);
    size_ -= actual;
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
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
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_resize(size_type count, CharT ch = CharT()) & noexcept {
    if (count <= size_) {
      size_ = count;
      RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                    "terminator slot exists") {
        data_[size_] = CharT();
      }
      return {};
    }

    auto res = try_reserve(count);
    if (!res)
      return res;

    TraitsT::assign(data_ + size_, count - size_, ch);
    size_ = count;
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters and size_ never exceeds capacity, so the "
                  "terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  void clear() & noexcept {
    size_ = 0;
    RELOCO_UNSAFE("data_ points to a buffer of capacity + 1 characters, so index 0 exists") { data_[0] = CharT(); }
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

  [[nodiscard]] const_pointer data() const & noexcept RELOCO_LIFETIMEBOUND { return data_; }

  [[nodiscard]] const_pointer unsafe_data() const & noexcept RELOCO_LIFETIMEBOUND { return data_; }

  [[nodiscard]] pointer data() & noexcept RELOCO_LIFETIMEBOUND { return data_; }

  [[nodiscard]] pointer unsafe_data() & noexcept RELOCO_LIFETIMEBOUND { return data_; }

  /**
   * @brief Returns a null-terminated pointer suitable for C-string interop.
   *
   * Marked `RELOCO_UNSAFE`: like `unique_ptr::unsafe_get`,
   * this hands out a raw pointer with no bounds tracking of its own -- the
   * caller must not read past the null terminator or outlive `*this`.
   */
  [[nodiscard]] RELOCO_UNSAFE("callers do not use the pointer after the string changes or is destroyed") const_pointer
      unsafe_c_str() const & noexcept RELOCO_LIFETIMEBOUND {
    return data_;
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
  [[nodiscard]] result<basic_sso_string> try_create_like(view_type sv) const noexcept {
    return try_allocate(alloc_, sv);
  }

  [[nodiscard]] view_type view() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the characters are this object's own, and the length counts those written") {
      return view_type(data(), size_);
    }
  }

  // Implicit by design: part of the documented value-like API.
  [[nodiscard]] operator view_type() const & noexcept RELOCO_LIFETIMEBOUND { return view(); }

  // std-interop-begin: implicit view into std::basic_string_view for std APIs.
  // Implicit by design: part of the documented value-like API.
  [[nodiscard]] operator std::basic_string_view<CharT, TraitsT>() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("data() points at size_ live characters of this string, which the view borrows (lifetimebound)") {
      return std::basic_string_view<CharT, TraitsT>(data(), size_);
    }
  }
  // std-interop-end

  // std-interop-begin: opt-in conversion to std::basic_string for interop
  // with APIs that already speak std::string; never used internally.
  // Allocates through std::allocator; its failure mode is the standard library's, not ours.
  explicit operator std::basic_string<CharT, TraitsT>() const {
    RELOCO_UNSAFE("data() points at size_ live characters of this string, copied into the new std::basic_string") {
      return std::basic_string<CharT, TraitsT>(data(), size_);
    }
  }
  // std-interop-end

  // ---- searching ----

  // Comparison operators: see detail::string_ops_base (transparent across every string type).

private:
  /**
   * @brief Reports whether @p sv references bytes inside this string's own
   * live content -- i.e. whether it is (or was derived from) `this->view()`
   * or a substring of it. See `basic_string::aliases` for the full
   * rationale; identical here.
   */
  [[nodiscard]] bool aliases(view_type sv) const noexcept {
    return !sv.empty() && sv.data() >= data_ && sv.data() < data_ + size_;
  }

  /**
   * @brief If @p sv aliases this string's own buffer (see @ref aliases),
   * returns an independent, freshly allocated copy of its contents;
   * otherwise returns `nullopt` so the caller can use @p sv directly.
   */
  [[nodiscard]] optional<result<basic_sso_string>> materialize_if_aliasing(view_type sv) const noexcept {
    if (!aliases(sv))
      return nullopt;
    basic_sso_string copy(alloc_);
    if (auto res = copy.try_reserve(sv.size()); !res)
      return result<basic_sso_string>(reloco::unexpected(res.error()));
    TraitsT::copy(copy.data_, sv.data(), sv.size());
    copy.size_ = sv.size();
    RELOCO_UNSAFE(
        "data_ points to a buffer of cap_ + 1 characters after the reservation, which is at least sv.size()") {
      copy.data_[copy.size_] = CharT();
    }
    return result<basic_sso_string>(std::move(copy));
  }

  /**
   * @brief Resets `*this` to the empty, inline-buffer state, used to leave
   * a well-defined moved-from object regardless of which state (small or
   * heap-backed) it held its content in beforehand. Does not free any heap
   * allocation -- callers that steal a heap pointer out of `*this` must
   * not call this until after doing so.
   */
  void reset_to_empty_inline() noexcept {
    data_ = sso_buf_;
    size_ = 0;
    cap_ = sso_capacity;
    // sso_buf_ holds the inline capacity plus a terminator, so index 0 exists
    sso_buf_[0] = CharT();
  }

  void release() noexcept {
    RELOCO_UNSAFE("Ends what this owner holds, once: nothing refers to it afterwards.") {
      if (!is_inline())
        alloc_.deallocate(data_, (cap_ + 1) * sizeof(CharT));
    }
  }

  allocator_ref alloc_{};
  RELOCO_UNSAFE("indexed only below size() + 1 while the string is short") CharT sso_buf_[sso_capacity + 1] {};
  CharT *data_{sso_buf_};
  size_type size_{0};
  size_type cap_{sso_capacity};
};

using sso_string = basic_sso_string<char>;
using wsso_string = basic_sso_string<wchar_t>;

/**
 * @brief `basic_sso_string` self-references its own inline buffer while
 * small: `data()` can point inside the object itself. Relocating such an
 * instance with a raw `memcpy` (as `is_trivially_relocatable` licenses)
 * would leave the relocated copy's `data()` dangling into the old
 * object's memory, so this is unconditionally `false` regardless of
 * `CharT`/`TraitsT`, unlike `basic_string`.
 */
template <typename CharT, typename TraitsT>
struct is_trivially_relocatable<basic_sso_string<CharT, TraitsT>> : std::false_type {};

} // namespace reloco

// See `type_id.hpp` for the full `RELOCO_TYPE_ID_NAME` rationale; only the
// two common instantiations are named here, not the generic
// `basic_sso_string<CharT, TraitsT>` template itself.
RELOCO_TYPE_ID_NAME(reloco::sso_string, "reloco::sso_string");
RELOCO_TYPE_ID_NAME(reloco::wsso_string, "reloco::wsso_string");

// std-interop-begin: std::hash specialization so the string works as an unordered_* key.
namespace std {

template <typename CharT, typename TraitsT> struct hash<reloco::basic_sso_string<CharT, TraitsT>> {
  [[nodiscard]] size_t operator()(const reloco::basic_sso_string<CharT, TraitsT> &value) const noexcept {
    return hash<basic_string_view<CharT, TraitsT>>{}(value);
  }
};

} // namespace std
// std-interop-end
