// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file array.hpp @brief Hardened fixed-size C++17-compatible array. */

#include "alignment.hpp"
#include "contiguous_iterator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_bytes.hpp"
#include "lifetime.hpp"
#include "rvalue_safety.hpp"

#include <cstddef>
#include <functional>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco {

template <typename T> class RELOCO_POINTER span;

template <typename T, std::size_t N> struct RELOCO_OWNER array {
  static_assert(N > 0, "use the zero-size array specialization");

  // The storage behind reloco::array itself.
  RELOCO_UNSAFE("indexed only by members that check the index against N") alignas(effective_alignment_v<T>) T data_[N];

  using value_type = T;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using pointer = T *;
  using const_pointer = const T *;
  using reference = T &;
  using const_reference = const T &;

  RELOCO_BLOCK_RVALUE_ACCESS(T);
  RELOCO_GENERATE_STATIC_OWNING_ITERATORS(T, data_, N)

  [[nodiscard]] result<T &> try_at(size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= N)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("index < N (checked above); data_ holds N elements") { return data_[index]; }
  }

  [[nodiscard]] result<const T &> try_at(size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    if (index >= N)
      return reloco::unexpected(error::out_of_bounds);
    RELOCO_UNSAFE("index < N (checked above); data_ holds N elements") { return data_[index]; }
  }

  [[nodiscard]] constexpr T &operator[](size_type index) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(index < N, "array index out of bounds");
    RELOCO_UNSAFE("index < N (asserted above, never disabled); data_ holds N elements") { return data_[index]; }
  }

  [[nodiscard]] constexpr const T &operator[](size_type index) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(index < N, "array index out of bounds");
    RELOCO_UNSAFE("index < N (asserted above, never disabled); data_ holds N elements") { return data_[index]; }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr T &unsafe_at(size_type index) & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    RELOCO_DEBUG_ASSERT(index < N, "array index out of bounds");
    return data_[index];
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr const T &unsafe_at(
      size_type index) const & noexcept RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    RELOCO_DEBUG_ASSERT(index < N, "array index out of bounds");
    return data_[index];
  }
}

  /** @brief Element access with no check at all, in any build mode; see `span::unchecked_at`. Out of range is UB. */
  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr T &unchecked_at(
      size_type index) & noexcept RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    return data_[index];
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr const T &unchecked_at(
      size_type index) const & noexcept RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    return data_[index];
  }
}

  [[nodiscard]] constexpr T &front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template (array<T, 0> is a separate specialization)") { return data_[0]; }
  }
  [[nodiscard]] constexpr const T &front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template (array<T, 0> is a separate specialization)") { return data_[0]; }
  }
  [[nodiscard]] constexpr T &back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template, so N - 1 indexes an element") { return data_[N - 1]; }
  }
  [[nodiscard]] constexpr const T &back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template, so N - 1 indexes an element") { return data_[N - 1]; }
  }

  [[nodiscard]] result<T &> try_front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template (array<T, 0> is a separate specialization)") { return data_[0]; }
  }

  [[nodiscard]] result<const T &> try_front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template (array<T, 0> is a separate specialization)") { return data_[0]; }
  }

  [[nodiscard]] result<T &> try_back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template, so N - 1 indexes an element") { return data_[N - 1]; }
  }

  [[nodiscard]] result<const T &> try_back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("N > 0 in this template, so N - 1 indexes an element") { return data_[N - 1]; }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr T &unsafe_front() & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    return data_[0];
  }
}
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr const T &unsafe_front() const & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    return data_[0];
  }
}
  T &unsafe_front() && = delete;
  const T &unsafe_front() const && = delete;

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr T &unsafe_back() & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    return data_[N - 1];
  }
}
  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr const T &unsafe_back() const & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    return data_[N - 1];
  }
}
  T &unsafe_back() && = delete;
  const T &unsafe_back() const && = delete;

  [[nodiscard]] constexpr span<T> as_span() & noexcept RELOCO_LIFETIMEBOUND;

  [[nodiscard]] constexpr span<const T> as_span() const & noexcept RELOCO_LIFETIMEBOUND;

  [[nodiscard]] static constexpr size_type size() noexcept { return N; }
  [[nodiscard]] static constexpr bool empty() noexcept { return false; }

  [[nodiscard]] RELOCO_ASSUME_ALIGNED(
      effective_alignment_v<T>,
      "data_ is declared alignas(effective_alignment_v<T>)") constexpr T *data() & noexcept RELOCO_LIFETIMEBOUND {
    return data_;
  }
  [[nodiscard]] RELOCO_ASSUME_ALIGNED(effective_alignment_v<T>,
                                      "data_ is declared alignas(effective_alignment_v<T>)") constexpr const T *data()
      const & noexcept RELOCO_LIFETIMEBOUND {
    return data_;
  }

  constexpr void fill(const T &value) noexcept {
    RELOCO_UNSAFE("i < N (the loop bound); data_ holds N elements") {
      for (size_type i = 0; i < N; ++i)
        data_[i] = value;
    }
  }

  constexpr void swap(array &other) noexcept {
    for (size_type i = 0; i < N; ++i) {
      using std::swap;
      RELOCO_UNSAFE("i < N (the loop bound), and both arrays hold N elements") { swap(data_[i], other.data_[i]); }
    }
  }

  template <std::size_t Offset, std::size_t Count>
  [[nodiscard]] constexpr span<T> static_subspan() & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(Offset <= N, "static subspan offset exceeds array bounds");
    static_assert(Count <= N - Offset, "static subspan count exceeds array bounds");
    RELOCO_UNSAFE("Offset and Count are within the array, as asserted") { return span<T>(data_ + Offset, Count); }
  }

  template <std::size_t Offset, std::size_t Count>
  [[nodiscard]] constexpr span<const T> static_subspan() const & noexcept RELOCO_LIFETIMEBOUND {
    static_assert(Offset <= N, "static subspan offset exceeds array bounds");
    static_assert(Count <= N - Offset, "static subspan count exceeds array bounds");
    RELOCO_UNSAFE("Offset and Count are within the array, as asserted") { return span<const T>(data_ + Offset, Count); }
  }

  template <typename F> [[nodiscard]] constexpr auto map(F &&func) const & noexcept {
    using return_type = std::decay_t<decltype(func(data_[0]))>;
    array<return_type, N> result{};
    RELOCO_UNSAFE("i < N (the loop bound), and both arrays hold N elements") {
      for (size_type i = 0; i < N; ++i)
        result.data_[i] = func(data_[i]);
    }
    return result;
  }

  [[nodiscard]] friend constexpr bool operator==(const array &lhs, const array &rhs) noexcept {
    for (size_type i = 0; i < N; ++i) {
      RELOCO_UNSAFE("i < N (the loop bound), and both arrays hold N elements") {
        if (lhs.data_[i] != rhs.data_[i])
          return false;
      }
    }
    return true;
  }

  [[nodiscard]] friend constexpr bool operator!=(const array &lhs, const array &rhs) noexcept { return !(lhs == rhs); }

  [[nodiscard]] friend constexpr bool operator<(const array &lhs, const array &rhs) noexcept {
    for (size_type i = 0; i < N; ++i) {
      RELOCO_UNSAFE("i < N (the loop bound), and both arrays hold N elements") {
        if (lhs.data_[i] < rhs.data_[i])
          return true;
        if (rhs.data_[i] < lhs.data_[i])
          return false;
      }
    }
    return false;
  }

  [[nodiscard]] friend constexpr bool operator>(const array &lhs, const array &rhs) noexcept { return rhs < lhs; }

  [[nodiscard]] friend constexpr bool operator<=(const array &lhs, const array &rhs) noexcept { return !(rhs < lhs); }

  [[nodiscard]] friend constexpr bool operator>=(const array &lhs, const array &rhs) noexcept { return !(lhs < rhs); }

  [[nodiscard]] auto iter() & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] auto iter() const & noexcept RELOCO_LIFETIMEBOUND;
  auto iter() && noexcept = delete;
  auto iter() const && noexcept = delete;
};

template <typename T> struct array<T, 0> {
  using value_type = T;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using pointer = T *;
  using const_pointer = const T *;
  using reference = T &;
  using const_reference = const T &;

  RELOCO_BLOCK_RVALUE_ACCESS(T);
  RELOCO_GENERATE_EMPTY_CONTIGUOUS_ITERATORS(T)

  [[nodiscard]] result<T &> try_at(size_type) & noexcept RELOCO_LIFETIMEBOUND {
    return reloco::unexpected(error::out_of_bounds);
  }

  [[nodiscard]] result<const T &> try_at(size_type) const & noexcept RELOCO_LIFETIMEBOUND {
    return reloco::unexpected(error::out_of_bounds);
  }

  [[nodiscard]] result<T &> try_front() & noexcept RELOCO_LIFETIMEBOUND {
    return reloco::unexpected(error::container_empty);
  }

  [[nodiscard]] result<const T &> try_front() const & noexcept RELOCO_LIFETIMEBOUND {
    return reloco::unexpected(error::container_empty);
  }

  [[nodiscard]] result<T &> try_back() & noexcept RELOCO_LIFETIMEBOUND {
    return reloco::unexpected(error::container_empty);
  }

  [[nodiscard]] result<const T &> try_back() const & noexcept RELOCO_LIFETIMEBOUND {
    return reloco::unexpected(error::container_empty);
  }

  [[nodiscard]] constexpr T &operator[](size_type) & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(false, "array index out of bounds");
    RELOCO_UNSAFE("unreachable: RELOCO_ASSERT(false) above never returns (asserts are never disabled), so the null "
                  "reference is never formed") {
      return *static_cast<T *>(nullptr);
    }
  }

  [[nodiscard]] constexpr const T &operator[](size_type) const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(false, "array index out of bounds");
    RELOCO_UNSAFE("unreachable: RELOCO_ASSERT(false) above never returns (asserts are never disabled), so the null "
                  "reference is never formed") {
      return *static_cast<const T *>(nullptr);
    }
  }

  [[nodiscard]] constexpr T &front() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(false, "front() called on empty array");
    RELOCO_UNSAFE("unreachable: RELOCO_ASSERT(false) above never returns (asserts are never disabled), so the null "
                  "reference is never formed") {
      return *static_cast<T *>(nullptr);
    }
  }

  [[nodiscard]] constexpr const T &front() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(false, "front() called on empty array");
    RELOCO_UNSAFE("unreachable: RELOCO_ASSERT(false) above never returns (asserts are never disabled), so the null "
                  "reference is never formed") {
      return *static_cast<const T *>(nullptr);
    }
  }

  [[nodiscard]] constexpr T &back() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(false, "back() called on empty array");
    RELOCO_UNSAFE("unreachable: RELOCO_ASSERT(false) above never returns (asserts are never disabled), so the null "
                  "reference is never formed") {
      return *static_cast<T *>(nullptr);
    }
  }

  [[nodiscard]] constexpr const T &back() const & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(false, "back() called on empty array");
    RELOCO_UNSAFE("unreachable: RELOCO_ASSERT(false) above never returns (asserts are never disabled), so the null "
                  "reference is never formed") {
      return *static_cast<const T *>(nullptr);
    }
  }

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr T &unsafe_at(size_type) & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    RELOCO_DEBUG_ASSERT(false, "array index out of bounds");
    return *static_cast<T *>(nullptr);
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr const T &unsafe_at(
      size_type) const & noexcept RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    RELOCO_DEBUG_ASSERT(false, "array index out of bounds");
    return *static_cast<const T *>(nullptr);
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr T &unchecked_at(size_type) & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    return *static_cast<T *>(nullptr);
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers pass an index below size()") constexpr const T &unchecked_at(
      size_type) const & noexcept RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers pass an index below size()") {
    return *static_cast<const T *>(nullptr);
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr T &unsafe_front() & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    RELOCO_DEBUG_ASSERT(false, "front() called on empty array");
    return *static_cast<T *>(nullptr);
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr const T &unsafe_front() const & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    RELOCO_DEBUG_ASSERT(false, "front() called on empty array");
    return *static_cast<const T *>(nullptr);
  }
}
  T &unsafe_front() && = delete;
  const T &unsafe_front() const && = delete;

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr T &unsafe_back() & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    RELOCO_DEBUG_ASSERT(false, "back() called on empty array");
    return *static_cast<T *>(nullptr);
  }
}

  [[nodiscard]] RELOCO_UNSAFE("callers ensure it is not empty") constexpr const T &unsafe_back() const & noexcept
      RELOCO_LIFETIMEBOUND { RELOCO_UNSAFE("callers ensure it is not empty") {
    RELOCO_DEBUG_ASSERT(false, "back() called on empty array");
    return *static_cast<const T *>(nullptr);
  }
}
  T &unsafe_back() && = delete;
  const T &unsafe_back() const && = delete;

  [[nodiscard]] constexpr span<T> as_span() & noexcept RELOCO_LIFETIMEBOUND { return {}; }
  [[nodiscard]] constexpr span<const T> as_span() const & noexcept RELOCO_LIFETIMEBOUND { return {}; }

  [[nodiscard]] static constexpr size_type size() noexcept { return 0; }
  [[nodiscard]] static constexpr bool empty() noexcept { return true; }

  [[nodiscard]] constexpr T *data() & noexcept RELOCO_LIFETIMEBOUND { return nullptr; }
  [[nodiscard]] constexpr const T *data() const & noexcept RELOCO_LIFETIMEBOUND { return nullptr; }

  constexpr void fill(const T &) noexcept {}
  constexpr void swap(array &) noexcept {}

  template <std::size_t Offset, std::size_t Count> [[nodiscard]] constexpr span<T> static_subspan() & noexcept {
    static_assert(Offset == 0 && Count == 0, "static subspan exceeds array bounds");
    return {};
  }

  template <std::size_t Offset, std::size_t Count>
  [[nodiscard]] constexpr span<const T> static_subspan() const & noexcept {
    static_assert(Offset == 0 && Count == 0, "static subspan exceeds array bounds");
    return {};
  }

  template <typename F> [[nodiscard]] constexpr auto map(F &&) const & noexcept {
    using return_type = std::decay_t<decltype(std::declval<F &>()(std::declval<const T &>()))>;
    return array<return_type, 0>{};
  }

  [[nodiscard]] friend constexpr bool operator==(const array &, const array &) noexcept { return true; }
  [[nodiscard]] friend constexpr bool operator!=(const array &, const array &) noexcept { return false; }
  [[nodiscard]] friend constexpr bool operator<(const array &, const array &) noexcept { return false; }
  [[nodiscard]] friend constexpr bool operator>(const array &, const array &) noexcept { return false; }
  [[nodiscard]] friend constexpr bool operator<=(const array &, const array &) noexcept { return true; }
  [[nodiscard]] friend constexpr bool operator>=(const array &, const array &) noexcept { return true; }

  [[nodiscard]] auto iter() & noexcept RELOCO_LIFETIMEBOUND;
  [[nodiscard]] auto iter() const & noexcept RELOCO_LIFETIMEBOUND;
  auto iter() && noexcept = delete;
  auto iter() const && noexcept = delete;
};

template <typename T, std::size_t N>
[[nodiscard]] constexpr array<std::remove_cv_t<T>, N> to_array(T (&source)[N]) noexcept {
  array<std::remove_cv_t<T>, N> result{};
  RELOCO_UNSAFE("i < N (the loop bound): source is a C array of N elements, and result holds N") {
    for (std::size_t i = 0; i < N; ++i)
      result[i] = source[i];
  }
  return result;
}

template <typename T, typename... U, std::enable_if_t<(std::is_same_v<T, U> && ...), int> = 0>
array(T, U...) -> array<T, 1 + sizeof...(U)>;

template <std::size_t I, typename T, std::size_t N>
[[nodiscard]] constexpr T &get(array<T, N> &value RELOCO_LIFETIMEBOUND) noexcept {
  static_assert(I < N, "array index out of bounds");
  // The built-in array operations below are bounds-checked before indexing.
  return value.data_[I];
}

template <std::size_t I, typename T, std::size_t N>
[[nodiscard]] constexpr const T &get(const array<T, N> &value RELOCO_LIFETIMEBOUND) noexcept {
  static_assert(I < N, "array index out of bounds");
  // The built-in array operations below are bounds-checked before indexing.
  return value.data_[I];
}

template <std::size_t I, typename T, std::size_t N> T &&get(array<T, N> &&) noexcept = delete;

/// An array is from bytes when its elements are, as Rust's `[T; N]` is FromBytes when `T` is.
template <typename T, std::size_t N>
struct RELOCO_UNSAFE("array's only field is its N elements (alignment padding holds no value)")
    is_from_bytes<array<T, N>> : is_from_bytes<std::remove_cv_t<T>> {};

} // namespace reloco

namespace std {

template <typename T, std::size_t N> struct tuple_size<reloco::array<T, N>> : std::integral_constant<std::size_t, N> {};

template <std::size_t I, typename T, std::size_t N> struct tuple_element<I, reloco::array<T, N>> {
  static_assert(I < N, "array index out of bounds");
  using type = T;
};

} // namespace std
