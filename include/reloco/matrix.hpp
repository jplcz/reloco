// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file matrix.hpp
 * @brief Small matrices of a size known to the compiler, of `fixed_point`, or with `RELOCO_ENABLE_FLOAT` of `float` and
 * `double`: no allocation, and `constexpr`.
 *
 * @code
 * using q16 = reloco::fixed_point<std::int32_t, 16>;
 * constexpr reloco::matrix<q16, 2, 2> turn(0, -1,
 *                                          1,  0);       // row by row
 * reloco::column<q16, 2> v(3, 4);
 * v = turn * v;                                            // -4, 3
 * auto x = reloco::solve(a, b);                            // result: a x = b; out_of_range if there is none
 * constexpr reloco::matrix<q16, 2, 2> f(1, q16::from_ratio(1, 100), 0, 1);
 * @endcode
 *
 * - Sizes that do not fit do not compile.
 * - Sums of products are rounded once, at the end, and a `fixed_point` that does not fit becomes the largest or
 * smallest one, as in `filter.hpp`.
 * - Results are returned by value: a 6 by 6 matrix of `float` takes 144 bytes of the stack. For much larger ones this
 * is not the right tool.
 * - `kalman.hpp` has a filter made of them.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/floating.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "filter.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail::matrix {
template <typename T> using math = filter::arithmetic<T>;

template <typename T> [[nodiscard]] constexpr T plus(T a, T b) noexcept {
  return math<T>::round(math<T>::add(math<T>::of(a), math<T>::of(b)));
}
/** @brief @p b is not 0. */
template <typename T> [[nodiscard]] constexpr T divide(T a, T b) noexcept {
  if constexpr (is_float_v<T>) {
    return a / b;
  } else {
    const std::int64_t up = math<T>::of(a); // with twice as many bits behind the point
    const std::int64_t down = b.raw();
    const std::int64_t half = (down < 0 ? -down : down) / 2;
    return math<T>::clamp((up < 0 ? up - half : up + half) / down);
  }
}
template <typename T> [[nodiscard]] constexpr T size_of(T v) noexcept { return v < T{} ? math<T>::minus(T{}, v) : v; }
template <typename U> inline constexpr bool is_element = std::is_integral_v<U> || is_float_v<U>;
template <typename T, typename U> [[nodiscard]] constexpr T convert(U v) noexcept {
  if constexpr (std::is_same_v<T, U>) {
    return v;
  } else {
    static_assert(is_element<U>, "matrix: elements are of its own type, or plain numbers (floating-point ones only "
                                 "with RELOCO_ENABLE_FLOAT)");
#ifdef RELOCO_ENABLE_FLOAT
    if constexpr (is_float_v<U>) {
      return math<T>::from(static_cast<double>(v));
    } else {
      return math<T>::whole(v);
    }
#else
    return math<T>::whole(v);
#endif
  }
}
/** Whether a matrix of `T` can be made of elements of these types. Not written where it is used: MSVC cannot parse it. */
template <typename T, typename... U>
inline constexpr bool are_elements = ((std::is_same_v<U, T> || is_element<U>) && ...);
} // namespace detail::matrix

/** @brief @p Rows by @p Columns numbers; see the file comment. Zeros by default. */
template <typename T, std::size_t Rows, std::size_t Columns> class matrix {
  static_assert(Rows > 0 && Columns > 0, "matrix: a size of 0");
  using math = detail::matrix::math<T>;

public:
  using value_type = T;
  static constexpr std::size_t rows = Rows;
  static constexpr std::size_t columns = Columns;

  constexpr matrix() noexcept = default;
  /** @brief All elements, row by row. */
  template <typename... U,
            std::enable_if_t<sizeof...(U) == Rows * Columns && detail::matrix::are_elements<T, U...>, int> = 0>
  explicit constexpr matrix(U... v) noexcept : v_{detail::matrix::convert<T>(v)...} {}

  /** @brief @p v on the diagonal, and else zeros. */
  [[nodiscard]] static constexpr matrix diagonal(T v) noexcept {
    static_assert(Rows == Columns, "matrix: only a square one has a diagonal");
    matrix m;
    for (std::size_t i = 0; i < Rows; ++i) {
      m(i, i) = v;
    }
    return m;
  }
  /** @brief The diagonal @p d, and else zeros. */
  [[nodiscard]] static constexpr matrix diagonal(const matrix<T, Rows, 1> &d) noexcept {
    static_assert(Rows == Columns, "matrix: only a square one has a diagonal");
    matrix m;
    for (std::size_t i = 0; i < Rows; ++i) {
      m(i, i) = d[i];
    }
    return m;
  }
  [[nodiscard]] static constexpr matrix identity() noexcept { return diagonal(math::whole(1)); }

  [[nodiscard]] constexpr T operator()(std::size_t row, std::size_t column) const noexcept {
    return v_[at(row, column)];
  }
  [[nodiscard]] constexpr T &operator()(std::size_t row, std::size_t column) noexcept RELOCO_LIFETIMEBOUND {
    return v_[at(row, column)];
  }
  /** @brief Element @p i of a row or a column. */
  [[nodiscard]] constexpr T operator[](std::size_t i) const noexcept {
    static_assert(Rows == 1 || Columns == 1, "matrix: this one needs a row and a column");
    return v_[i];
  }
  [[nodiscard]] constexpr T &operator[](std::size_t i) noexcept RELOCO_LIFETIMEBOUND {
    static_assert(Rows == 1 || Columns == 1, "matrix: this one needs a row and a column");
    return v_[i];
  }
  /** @brief Row by row. */
  [[nodiscard]] span<const T> elements() const noexcept RELOCO_LIFETIMEBOUND { return v_.as_span(); }

  [[nodiscard]] constexpr matrix<T, 1, Columns> row(std::size_t r) const noexcept {
    matrix<T, 1, Columns> out;
    for (std::size_t c = 0; c < Columns; ++c) {
      out[c] = (*this)(r, c);
    }
    return out;
  }
  [[nodiscard]] constexpr matrix<T, Columns, Rows> transposed() const noexcept {
    matrix<T, Columns, Rows> out;
    for (std::size_t r = 0; r < Rows; ++r) {
      for (std::size_t c = 0; c < Columns; ++c) {
        out(c, r) = (*this)(r, c);
      }
    }
    return out;
  }

  constexpr matrix &operator+=(const matrix &o) & noexcept RELOCO_LIFETIMEBOUND {
    for (std::size_t i = 0; i < Rows * Columns; ++i) {
      v_[i] = detail::matrix::plus(v_[i], o.v_[i]);
    }
    return *this;
  }
  constexpr matrix &operator-=(const matrix &o) & noexcept RELOCO_LIFETIMEBOUND {
    for (std::size_t i = 0; i < Rows * Columns; ++i) {
      v_[i] = math::minus(v_[i], o.v_[i]);
    }
    return *this;
  }
  constexpr matrix &operator*=(T by) & noexcept RELOCO_LIFETIMEBOUND {
    for (std::size_t i = 0; i < Rows * Columns; ++i) {
      v_[i] = math::round(math::product(v_[i], by));
    }
    return *this;
  }
  friend constexpr matrix operator+(matrix a, const matrix &b) noexcept {
    a += b;
    return a;
  }
  friend constexpr matrix operator-(matrix a, const matrix &b) noexcept {
    a -= b;
    return a;
  }
  friend constexpr matrix operator*(matrix a, T by) noexcept {
    a *= by;
    return a;
  }
  friend constexpr bool operator==(const matrix &a, const matrix &b) noexcept {
    for (std::size_t i = 0; i < Rows * Columns; ++i) {
      if (!std::equal_to<T>{}(a.v_[i], b.v_[i])) { // exact on purpose, which -Wfloat-equal cannot know
        return false;
      }
    }
    return true;
  }
  friend constexpr bool operator!=(const matrix &a, const matrix &b) noexcept { return !(a == b); }

private:
  [[nodiscard]] static constexpr std::size_t at(std::size_t row, std::size_t column) noexcept {
    RELOCO_ASSERT(row < Rows && column < Columns, "matrix: outside of it");
    return row * Columns + column;
  }

  array<T, Rows * Columns> v_{};
};

/** @brief A vector, as it stands on the right of a matrix. */
template <typename T, std::size_t N> using column = matrix<T, N, 1>;

template <typename T, std::size_t Rows, std::size_t Inner, std::size_t Columns>
[[nodiscard]] constexpr matrix<T, Rows, Columns> operator*(const matrix<T, Rows, Inner> &a,
                                                           const matrix<T, Inner, Columns> &b) noexcept {
  using math = detail::matrix::math<T>;
  matrix<T, Rows, Columns> out;
  for (std::size_t r = 0; r < Rows; ++r) {
    for (std::size_t c = 0; c < Columns; ++c) {
      typename math::sum sum = math::product(a(r, 0), b(0, c));
      for (std::size_t i = 1; i < Inner; ++i) {
        sum = math::add(sum, math::product(a(r, i), b(i, c)));
      }
      out(r, c) = math::round(sum);
    }
  }
  return out;
}

/** @brief The x with @p a x = @p b. `out_of_range` if there is none, or more than one, as far as the numbers can tell.
 */
template <typename T, std::size_t N, std::size_t Columns>
[[nodiscard]] RELOCO_CONSTEXPR20 result<matrix<T, N, Columns>> solve(matrix<T, N, N> a,
                                                                     matrix<T, N, Columns> b) noexcept {
  using math = detail::matrix::math<T>;
  const auto less = [](T from, T by, T what) constexpr noexcept {
    return math::round(math::add(math::of(from), -math::product(by, what)));
  };
  for (std::size_t i = 0; i < N; ++i) {
    std::size_t best = i;
    for (std::size_t r = i + 1; r < N; ++r) {
      if (detail::matrix::size_of(a(best, i)) < detail::matrix::size_of(a(r, i))) {
        best = r;
      }
    }
    const T pivot = a(best, i);
    if (!(T{} < detail::matrix::size_of(pivot))) { // not a number, too
      return reloco::unexpected(error::out_of_range);
    }
    for (std::size_t c = 0; best != i && c < N; ++c) {
      const T t = a(i, c);
      a(i, c) = a(best, c);
      a(best, c) = t;
    }
    for (std::size_t c = 0; best != i && c < Columns; ++c) {
      const T t = b(i, c);
      b(i, c) = b(best, c);
      b(best, c) = t;
    }
    for (std::size_t r = i + 1; r < N; ++r) {
      const T by = detail::matrix::divide(a(r, i), pivot); // at most 1
      for (std::size_t c = i; c < N; ++c) {
        a(r, c) = less(a(r, c), by, a(i, c));
      }
      for (std::size_t c = 0; c < Columns; ++c) {
        b(r, c) = less(b(r, c), by, b(i, c));
      }
    }
  }
  for (std::size_t i = N; i-- != 0;) {
    for (std::size_t c = 0; c < Columns; ++c) {
      T v = b(i, c);
      for (std::size_t k = i + 1; k < N; ++k) {
        v = less(v, a(i, k), b(k, c));
      }
      b(i, c) = detail::matrix::divide(v, a(i, i));
    }
  }
  return b;
}

/** @brief The inverse of @p a; `out_of_range` if it has none. To solve equations, `solve` is better. */
template <typename T, std::size_t N>
[[nodiscard]] RELOCO_CONSTEXPR20 result<matrix<T, N, N>> inverse(const matrix<T, N, N> &a) noexcept {
  return solve(a, matrix<T, N, N>::identity());
}

} // namespace reloco
