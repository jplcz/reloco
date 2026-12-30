// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file inline_string.hpp
 * @brief Fixed-capacity, inline-allocated character buffer mirroring the
 * fallible mutation and tri-tier access patterns of `reloco::string`.
 *
 * `basic_inline_string<Capacity, CharT, TraitsT>` owns a fixed-size array
 * directly on the stack or inline within a struct. It never allocates and
 * never throws. Like `reloco::basic_string`, every mutating operation that
 * can exceed capacity returns `reloco::result<void>`, and read-only access
 * follows the checked (`at`), fallible (`try_at`), and explicitly-unsafe
 * (`unsafe_at`) tiering convention.
 *
 * Unlike `basic_string`, it is trivially copyable and movable since it does
 * not manage a heap resource, but it still provides the `try_create`
 * factory for structural parity. It also perfectly handles self-aliasing
 * operations (e.g., `s.try_append(s.view())`) by temporarily materializing
 * overlapping source views, exactly as `basic_string` does.
 */

#include "detail/compat.hpp"
#include "detail/string_ops_base.hpp"
#include "lifetime.hpp"
#include "string.hpp"
#include <cstddef>

namespace reloco {

template <std::size_t Capacity, typename CharT = char, typename TraitsT = std::char_traits<CharT>>
class RELOCO_OWNER basic_inline_string
    : public detail::string_ops_base<basic_inline_string<Capacity, CharT, TraitsT>, CharT, TraitsT> {
public:
  using view_type = basic_string_view<CharT, TraitsT>;
  using traits_type = TraitsT;
  using value_type = CharT;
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

  constexpr basic_inline_string() noexcept {
    RELOCO_UNSAFE("data_ holds Capacity + 1 characters, so index 0 exists") { data_[0] = CharT(); }
  }

  // Trivial copy and move semantics (behaves like array)
  constexpr basic_inline_string(const basic_inline_string &) noexcept = default;
  constexpr basic_inline_string &operator=(const basic_inline_string &) noexcept = default;
  constexpr basic_inline_string(basic_inline_string &&) noexcept = default;
  constexpr basic_inline_string &operator=(basic_inline_string &&) noexcept = default;
  ~basic_inline_string() = default;

  /**
   * @brief Initializes a `basic_inline_string` from @p sv.
   */
  [[nodiscard]] static result<basic_inline_string> try_create(view_type sv = view_type()) noexcept {
    basic_inline_string str;
    if (!sv.empty()) {
      auto res = str.try_append(sv);
      if (!res)
        return reloco::unexpected(res.error());
    }
    return str;
  }

  [[nodiscard]] static constexpr size_type capacity() noexcept { return Capacity; }
  [[nodiscard]] static constexpr size_type max_size() noexcept { return Capacity; }
  [[nodiscard]] constexpr size_type size() const noexcept { return size_; }
  [[nodiscard]] constexpr size_type length() const noexcept { return size_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }

  // ---- upgrading to a heap-backed basic_string<CharT, TraitsT> ----

  /**
   * @brief Copies the current content into a newly heap-allocated
   * `basic_string<CharT, TraitsT>`, leaving `*this` untouched. Useful when
   * the fixed `Capacity` has been reached (or is about to be) but the
   * caller still wants a growable string.
   */
  [[nodiscard]] result<basic_string<CharT, TraitsT>>
  try_to_string(allocator_ref alloc RELOCO_LIFETIMEBOUND) const noexcept {
    return basic_string<CharT, TraitsT>::try_allocate(alloc, view());
  }

  /**
   * @brief Same as `try_to_string(allocator_ref)`, using the process-wide
   * default allocator (see `default_allocator()`).
   */
  [[nodiscard]] result<basic_string<CharT, TraitsT>> try_to_string() const noexcept {
    return try_to_string(default_allocator());
  }

  [[nodiscard]] result<void> try_assign(view_type sv) & noexcept {
    if (sv.empty()) {
      size_ = 0;
      RELOCO_UNSAFE(
          "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
        data_[0] = CharT();
      }
      return {};
    }

    const size_type new_size = sv.size();
    if (new_size > Capacity) {
      return reloco::unexpected(error::out_of_bounds);
    }

    // TraitsT::move handles both non-overlapping and overlapping memory (aliases)
    TraitsT::move(data_, sv.data(), sv.size());
    size_ = new_size;
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_append(view_type sv) & noexcept {
    if (sv.empty())
      return {};

    if (Capacity - size_ < sv.size()) {
      return reloco::unexpected(error::out_of_bounds);
    }

    // Source [sv.data(), sv.data() + sv.size()) is within [data_, data_ + size_).
    // Dest [data_ + size_, data_ + size_ + sv.size()) is outside [data_, data_ + size_).
    // They are disjoint regions, so copy/move works without temporary buffers.
    TraitsT::copy(data_ + size_, sv.data(), sv.size());
    size_ += sv.size();
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_push_back(CharT ch) & noexcept { return try_append(view_type(&ch, 1)); }

  void pop_back() & noexcept {
    RELOCO_ASSERT(!empty(), "pop_back() called on empty string");
    --size_;
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
      data_[size_] = CharT();
    }
  }

  [[nodiscard]] result<void> try_pop_back() & noexcept {
    if (empty())
      return reloco::unexpected(error::container_empty);
    --size_;
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_insert(size_type pos, view_type sv) & noexcept {
    if (pos > size_ || Capacity - size_ < sv.size())
      return reloco::unexpected(error::out_of_bounds);
    if (sv.empty())
      return {};

    if (aliases(sv)) {
      // Stage 1: Copy aliased source safely into the unused capacity at the end.
      // Since sv lives within [0, size_), writing to [size_, Capacity) cannot overwrite sv.
      TraitsT::copy(data_ + size_, sv.data(), sv.size());

      // Stage 2: Rotate the inserted segment backwards into `pos`.
      // std::rotate shifts [data_ + pos, data_ + size_) rightward and
      // moves [data_ + size_, data_ + size_ + sv.size()) into `pos`.
      std::rotate(data_ + pos, data_ + size_, data_ + size_ + sv.size());
    } else {
      // Non-aliasing fast path: shift right first, then copy.
      TraitsT::move(data_ + pos + sv.size(), data_ + pos, size_ - pos);
      TraitsT::copy(data_ + pos, sv.data(), sv.size());
    }

    size_ += sv.size();
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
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
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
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
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  [[nodiscard]] result<void> try_resize(size_type count, CharT ch = CharT()) & noexcept {
    if (count > Capacity) {
      return reloco::unexpected(error::out_of_bounds);
    }
    if (count > size_) {
      TraitsT::assign(data_ + size_, count - size_, ch);
    }

    size_ = count;
    RELOCO_UNSAFE(
        "data_ holds Capacity + 1 characters and size_ never exceeds Capacity, so the terminator slot exists") {
      data_[size_] = CharT();
    }
    return {};
  }

  RELOCO_REINITIALIZES void clear() & noexcept {
    size_ = 0;
    RELOCO_UNSAFE("data_ holds Capacity + 1 characters, so index 0 exists") { data_[0] = CharT(); }
  }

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
  [[nodiscard]] pointer data() & noexcept RELOCO_LIFETIMEBOUND { return data_; }

  /**
   * @brief Returns a null-terminated pointer suitable for C-string interop.
   *
   * Marked `RELOCO_UNSAFE`: this hands out a raw pointer with
   * no bounds tracking of its own -- the caller must not read past the null
   * terminator or outlive `*this`.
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
    return Other::try_create(view());
  }

  /// `try_convert_to` with an explicit allocator (`Other::try_allocate`); not available for `inline_string`.
  template <typename Other> [[nodiscard]] result<Other> try_convert_to(allocator_ref alloc) const noexcept {
    return Other::try_allocate(alloc, view());
  }

  /// Creates a new string of the same kind holding a copy of @p sv (used by `try_split_off` / `try_drain`).
  [[nodiscard]] result<basic_inline_string> try_create_like(view_type sv) const noexcept { return try_create(sv); }

  /// Succeeds when @p new_cap fits the fixed capacity (there is nothing to allocate).
  [[nodiscard]] result<void> try_reserve(size_type new_cap) & noexcept {
    return new_cap <= Capacity ? result<void>{} : result<void>(reloco::unexpected(error::out_of_bounds));
  }

  [[nodiscard]] view_type view() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the characters are this object's own, and the length counts those written") {
      return view_type(data_, size_);
    }
  }

  // Mirrors std::string: implicit conversion to a string view.
  [[nodiscard]] operator view_type() const & noexcept RELOCO_LIFETIMEBOUND { return view(); }

  // std-interop-begin: bridge to std::string_view
  // Mirrors std::string: implicit conversion to a string view.
  [[nodiscard]] operator std::basic_string_view<CharT, TraitsT>() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("data_ holds size_ characters") { return std::basic_string_view<CharT, TraitsT>(data_, size_); }
  }
  // std-interop-end

  // std-interop-begin: opt-in conversion to std::basic_string for interop
  // with APIs that already speak std::string; never used internally.
  explicit operator std::basic_string<CharT, TraitsT>() const noexcept {
    RELOCO_UNSAFE("data_ holds size_ characters") { return std::basic_string<CharT, TraitsT>(data_, size_); }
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

  // Comparison operators: see detail::string_ops_base (transparent across every string type).

private:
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
    return !sv.empty() && sv.data() >= data_ && sv.data() < data_ + size_;
  }

  // Inline_string is the primitive fixed-capacity buffer itself.
  RELOCO_UNSAFE("indexed only below size() + 1, which never exceeds Capacity + 1") CharT data_[Capacity + 1] {};
  size_type size_{0};
};

template <std::size_t Capacity> using inline_string = basic_inline_string<Capacity, char>;
template <std::size_t Capacity> using inline_wstring = basic_inline_string<Capacity, wchar_t>;

template <std::size_t Capacity, typename CharT, typename TraitsT>
struct RELOCO_UNSAFE("its characters are stored inline and nothing points into it: copying its bytes moves it")
    is_trivially_relocatable<basic_inline_string<Capacity, CharT, TraitsT>> : std::true_type {};

} // namespace reloco

template <std::size_t Capacity, typename CharT, typename TraitsT>
struct std::hash<reloco::basic_inline_string<Capacity, CharT, TraitsT>> {
  [[nodiscard]] size_t operator()(const reloco::basic_inline_string<Capacity, CharT, TraitsT> &value) const noexcept {
    return hash<reloco::basic_string_view<CharT, TraitsT>>{}(value);
  }
};
