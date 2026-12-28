// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file range.hpp
 * @brief Rust range types (`Range`, `RangeInclusive`, `RangeFrom`, `RangeTo`,
 * `RangeToInclusive`, `RangeFull`) and the `RangeBounds` idea.
 *
 * Why: sub-range APIs used to take `(begin, end)` or `(offset, count)` pairs
 * with inconsistent conventions (half-open? inclusive? count or end?). A range
 * object states the intent (`range{2, 5}` is "2 up to but excluding 5"), and a
 * single function, `resolve_range(r, len)`, turns *any* flavour into a checked
 * half-open index range, so every consumer validates the same way.
 *
 * - `range<T>`: `[start, end)`; `range_inclusive<T>`: `[start, end]`;
 *   `range_from<T>`: `[start, ..)`; `range_to<T>`: `[.., end)`;
 *   `range_to_inclusive<T>`: `[.., end]`; `range_full`: everything.
 * - `range<T>` over an integer is iterable via `.iter()`: `for (int i : range{0, 4}.iter())`.
 * - `is_range_bounds_v<R>` is true for all of the above; `start_bound(r)` /
 *   `end_bound(r)` return a `bound<T>`; `range_contains(r, v)`.
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include <cstddef>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief How a range endpoint treats its value. */
enum class bound_kind { included, excluded, unbounded };

/** @brief One endpoint of a range (Rust's `std::ops::Bound`). */
template <typename T> struct bound {
  bound_kind kind;
  T value;

  /** @brief The same kind and, unless that is `unbounded`, the same value. */
  [[nodiscard]] friend constexpr bool operator==(const bound &a, const bound &b) noexcept {
    return a.kind == b.kind && (a.kind == bound_kind::unbounded || a.value == b.value);
  }
  [[nodiscard]] friend constexpr bool operator!=(const bound &a, const bound &b) noexcept { return !(a == b); }
};

/** @brief Half-open range `[start, end)`. */
template <typename T> struct range {
  T start;
  T end;

  constexpr range(T s, T e) noexcept : start(s), end(e) {}

  [[nodiscard]] constexpr bool contains(const T &v) const noexcept { return !(v < start) && v < end; }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return !(start < end); }

  /** @brief Number of elements; zero for an empty (or inverted) range. */
  template <typename U = T, std::enable_if_t<std::is_integral_v<U>, int> = 0>
  [[nodiscard]] constexpr std::size_t len() const noexcept {
    return is_empty() ? 0 : static_cast<std::size_t>(end) - static_cast<std::size_t>(start);
  }

  /**
   * @brief Iterable view so `for (auto i : range{0, 4}.iter())` visits 0,1,2,3 (integral `T`).
   *
   * A separate object because `range` has a data member named `end` (as in Rust), which would
   * otherwise hide a `begin()`/`end()` pair from range-for.
   */
  class iter_view {
  public:
    class cursor {
    public:
      using iterator_category = std::input_iterator_tag;
      using value_type = T;
      using difference_type = std::ptrdiff_t;
      using pointer = const T *;
      using reference = T;

      constexpr cursor() noexcept = default;
      constexpr explicit cursor(T v) noexcept : v_(v) {}
      // Yields a counter by value; there is nothing to bounds-check
      constexpr T operator*() const noexcept { return v_; }
      constexpr cursor &operator++() & noexcept {
        ++v_;
        return *this;
      }
      constexpr cursor operator++(int) noexcept {
        cursor tmp = *this;
        ++v_;
        return tmp;
      }
      friend constexpr bool operator==(const cursor &a, const cursor &b) noexcept { return a.v_ == b.v_; }
      friend constexpr bool operator!=(const cursor &a, const cursor &b) noexcept { return !(a == b); }

    private:
      T v_{};
    };

    constexpr iter_view(T first, T last) noexcept : first_(first), last_(last) {}
    [[nodiscard]] constexpr cursor begin() const noexcept { return cursor(first_); }
    [[nodiscard]] constexpr cursor end() const noexcept { return cursor(last_); }

  private:
    T first_;
    T last_;
  };

  template <typename U = T, std::enable_if_t<std::is_integral_v<U>, int> = 0>
  [[nodiscard]] constexpr iter_view iter() const noexcept {
    return is_empty() ? iter_view(start, start) : iter_view(start, end);
  }

  /** @brief The same ends, as in Rust: two empty ranges may differ. */
  [[nodiscard]] friend constexpr bool operator==(const range &a, const range &b) noexcept {
    return a.start == b.start && a.end == b.end;
  }
  [[nodiscard]] friend constexpr bool operator!=(const range &a, const range &b) noexcept { return !(a == b); }
};

template <typename T> range(T, T) -> range<T>;

/** @brief Closed range `[start, end]`. */
template <typename T> struct range_inclusive {
  T start;
  T end;

  constexpr range_inclusive(T s, T e) noexcept : start(s), end(e) {}

  [[nodiscard]] constexpr bool contains(const T &v) const noexcept { return !(v < start) && !(end < v); }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return end < start; }

  [[nodiscard]] friend constexpr bool operator==(const range_inclusive &a, const range_inclusive &b) noexcept {
    return a.start == b.start && a.end == b.end;
  }
  [[nodiscard]] friend constexpr bool operator!=(const range_inclusive &a, const range_inclusive &b) noexcept {
    return !(a == b);
  }
};

template <typename T> range_inclusive(T, T) -> range_inclusive<T>;

/** @brief `[start, ..)`. */
template <typename T> struct range_from {
  T start;
  constexpr explicit range_from(T s) noexcept : start(s) {}
  [[nodiscard]] constexpr bool contains(const T &v) const noexcept { return !(v < start); }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return false; }

  [[nodiscard]] friend constexpr bool operator==(const range_from &a, const range_from &b) noexcept {
    return a.start == b.start;
  }
  [[nodiscard]] friend constexpr bool operator!=(const range_from &a, const range_from &b) noexcept {
    return !(a == b);
  }
};

template <typename T> range_from(T) -> range_from<T>;

/** @brief `[.., end)`. */
template <typename T> struct range_to {
  T end;
  constexpr explicit range_to(T e) noexcept : end(e) {}
  [[nodiscard]] constexpr bool contains(const T &v) const noexcept { return v < end; }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return false; }

  [[nodiscard]] friend constexpr bool operator==(const range_to &a, const range_to &b) noexcept {
    return a.end == b.end;
  }
  [[nodiscard]] friend constexpr bool operator!=(const range_to &a, const range_to &b) noexcept { return !(a == b); }
};

template <typename T> range_to(T) -> range_to<T>;

/** @brief `[.., end]`. */
template <typename T> struct range_to_inclusive {
  T end;
  constexpr explicit range_to_inclusive(T e) noexcept : end(e) {}
  [[nodiscard]] constexpr bool contains(const T &v) const noexcept { return !(end < v); }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return false; }

  [[nodiscard]] friend constexpr bool operator==(const range_to_inclusive &a, const range_to_inclusive &b) noexcept {
    return a.end == b.end;
  }
  [[nodiscard]] friend constexpr bool operator!=(const range_to_inclusive &a, const range_to_inclusive &b) noexcept {
    return !(a == b);
  }
};

template <typename T> range_to_inclusive(T) -> range_to_inclusive<T>;

/** @brief `[..]`: every value. */
struct range_full {
  template <typename T> [[nodiscard]] constexpr bool contains(const T &) const noexcept { return true; }
  [[nodiscard]] constexpr bool is_empty() const noexcept { return false; }

  [[nodiscard]] friend constexpr bool operator==(const range_full &, const range_full &) noexcept { return true; }
  [[nodiscard]] friend constexpr bool operator!=(const range_full &, const range_full &) noexcept { return false; }
};

/** @brief True for every range type above. */
template <typename R> struct is_range_bounds : std::false_type {};
template <typename T> struct is_range_bounds<range<T>> : std::true_type {};
template <typename T> struct is_range_bounds<range_inclusive<T>> : std::true_type {};
template <typename T> struct is_range_bounds<range_from<T>> : std::true_type {};
template <typename T> struct is_range_bounds<range_to<T>> : std::true_type {};
template <typename T> struct is_range_bounds<range_to_inclusive<T>> : std::true_type {};
template <> struct is_range_bounds<range_full> : std::true_type {};
template <typename R>
inline constexpr bool is_range_bounds_v = is_range_bounds<std::remove_cv_t<std::remove_reference_t<R>>>::value;

/** @brief Rust `RangeBounds::contains`. */
template <typename R, typename V, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
[[nodiscard]] constexpr bool range_contains(const R &r, const V &v) noexcept {
  return r.contains(v);
}

template <typename T> [[nodiscard]] constexpr bound<T> start_bound(const range<T> &r) noexcept {
  return {bound_kind::included, r.start};
}
template <typename T> [[nodiscard]] constexpr bound<T> start_bound(const range_inclusive<T> &r) noexcept {
  return {bound_kind::included, r.start};
}
template <typename T> [[nodiscard]] constexpr bound<T> start_bound(const range_from<T> &r) noexcept {
  return {bound_kind::included, r.start};
}
template <typename T> [[nodiscard]] constexpr bound<T> start_bound(const range_to<T> &) noexcept {
  return {bound_kind::unbounded, T{}};
}
template <typename T> [[nodiscard]] constexpr bound<T> start_bound(const range_to_inclusive<T> &) noexcept {
  return {bound_kind::unbounded, T{}};
}
[[nodiscard]] constexpr bound<std::size_t> start_bound(const range_full &) noexcept {
  return {bound_kind::unbounded, 0};
}

template <typename T> [[nodiscard]] constexpr bound<T> end_bound(const range<T> &r) noexcept {
  return {bound_kind::excluded, r.end};
}
template <typename T> [[nodiscard]] constexpr bound<T> end_bound(const range_inclusive<T> &r) noexcept {
  return {bound_kind::included, r.end};
}
template <typename T> [[nodiscard]] constexpr bound<T> end_bound(const range_from<T> &) noexcept {
  return {bound_kind::unbounded, T{}};
}
template <typename T> [[nodiscard]] constexpr bound<T> end_bound(const range_to<T> &r) noexcept {
  return {bound_kind::excluded, r.end};
}
template <typename T> [[nodiscard]] constexpr bound<T> end_bound(const range_to_inclusive<T> &r) noexcept {
  return {bound_kind::included, r.end};
}
[[nodiscard]] constexpr bound<std::size_t> end_bound(const range_full &) noexcept { return {bound_kind::unbounded, 0}; }

/**
 * @brief Converts any integral range flavour into a checked half-open index range over a
 * sequence of @p len elements.
 *
 * Fails with `error::out_of_bounds` if the range reaches past @p len, and with
 * `error::invalid_argument` if it is inverted (`start > end`), or a negative bound is used.
 * Never clamps silently. This is what sub-range APIs (`span::try_slice`,
 * `vector::try_extend_from_within`, ...) call.
 */
template <typename R, std::enable_if_t<is_range_bounds_v<R>, int> = 0>
[[nodiscard]] result<range<std::size_t>> resolve_range(const R &r, std::size_t len) noexcept {
  const auto sb = start_bound(r);
  const auto eb = end_bound(r);
  using start_t = decltype(sb.value);
  using end_t = decltype(eb.value);
  std::size_t first = 0;
  std::size_t last = len;
  if (sb.kind == bound_kind::included) {
    if constexpr (std::is_signed_v<start_t>) {
      if (sb.value < 0)
        return reloco::unexpected(error::invalid_argument);
    }
    first = static_cast<std::size_t>(sb.value);
  }
  if (eb.kind != bound_kind::unbounded) {
    if constexpr (std::is_signed_v<end_t>) {
      if (eb.value < 0)
        return reloco::unexpected(error::invalid_argument);
    }
    last = static_cast<std::size_t>(eb.value);
    if (eb.kind == bound_kind::included) {
      if (last == static_cast<std::size_t>(-1))
        return reloco::unexpected(error::out_of_bounds);
      ++last;
    }
  }
  if (first > last)
    return reloco::unexpected(error::invalid_argument);
  if (last > len)
    return reloco::unexpected(error::out_of_bounds);
  return range<std::size_t>{first, last};
}

} // namespace reloco
