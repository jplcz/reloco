// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file simplex.hpp
 * @brief `simplex`: the best amounts under limits (linear programming): what to make from what there is, how to mix,
 * how to share a line. Exact, with integers only: the results are fractions. In memory of the caller, without
 * recursion.
 *
 * @code
 * // 3 a + 5 b as large as possible, with a <= 4, 2 b <= 12 and 3 a + 2 b <= 18; none is negative
 * reloco::array<std::int64_t, reloco::simplex::memory_for(3, 2)> memory;
 * RELOCO_ASSIGN_OR_RETURN(auto plan, reloco::simplex::try_create(3, 2, memory.as_span()));
 * RELOCO_RETURN_IF_ERROR(plan.set_goal(goal));                                // {3, 5}
 * RELOCO_RETURN_IF_ERROR(plan.set_limit(0, first, 4));                        // {1, 0}, and so on for 1 and 2
 * RELOCO_ASSIGN_OR_RETURN(auto outcome, plan.solve());                        // simplex_outcome::found
 * plan.best();                                                                // 36 / 1
 * plan.value(1);                                                              // 6 / 1
 * @endcode
 *
 * - "At least" is "at most" with all signs changed; "exactly" is both. For the least instead of the most, change the
 *   signs of the goal.
 * - Numbers grow with the size of the problem: `integer_overflow` if one needs more than 64 bits. Good for some tens of
 *   limits with small numbers.
 * - Amounts may be fractions, also if only whole ones make sense: then the result is a bound.
 */

#include "error.hpp"
#include "expected.hpp"
#include "geometry.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "number_theory.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class simplex_outcome : std::uint8_t {
  found,      ///< The best is known.
  impossible, ///< Nothing is within all limits.
  unlimited,  ///< It can be as large as you like.
};

/** @brief `top / bottom`, in its simplest form, with `bottom > 0`. */
struct signed_fraction {
  std::int64_t top{0};
  std::int64_t bottom{1};
};

/** @brief See the file comment. */
class RELOCO_POINTER simplex {
public:
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t limits, std::size_t amounts) noexcept {
    return saturating_sum(
        saturating_product(saturating_sum(limits, std::size_t{2}), saturating_sum(amounts, std::size_t{2})),
        saturating_sum(saturating_sum(limits, amounts), std::size_t{1}));
  }
  /** @brief A problem with so many @p limits for so many @p amounts, all of them 0 at first. */
  [[nodiscard]] static result<simplex> try_create(std::size_t limits, std::size_t amounts,
                                                  span<std::int64_t> memory RELOCO_LIFETIMEBOUND) noexcept {
    if (memory.size() < memory_for(limits, amounts)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    simplex s(limits, amounts, memory.first(memory_for(limits, amounts)));
    s.table_.fill(0);
    return s;
  }
  /** @brief Limit @p number: the sum of each amount times its one of @p weights is at most @p limit. Weights that are
   * missing are 0. `out_of_range` for a limit or an amount that is not there. Not after `solve`. */
  [[nodiscard]] result<void> set_limit(std::size_t number, span<const std::int64_t> weights,
                                       std::int64_t limit) noexcept {
    if (number >= limits_ || weights.size() > amounts_) {
      return reloco::unexpected(error::out_of_range);
    }
    for (const std::int64_t w : weights) {
      if (w == -max - 1) {
        return reloco::unexpected(error::integer_overflow);
      }
    }
    if (limit == -max - 1) {
      return reloco::unexpected(error::integer_overflow);
    }
    row(number).first(weights.size()).copy_from(weights);
    row(number)[amounts_ + 1U] = limit;
    return {};
  }
  /** @brief What is to be as large as possible: the sum of each amount times its one of @p weights. */
  [[nodiscard]] result<void> set_goal(span<const std::int64_t> weights) noexcept {
    if (weights.size() > amounts_) {
      return reloco::unexpected(error::out_of_range);
    }
    for (std::size_t i = 0; i < weights.size(); ++i) {
      if (weights[i] == -max - 1) {
        return reloco::unexpected(error::integer_overflow);
      }
      row(limits_)[i] = -weights[i];
    }
    return {};
  }

  /** @brief Finds the best amounts. Once: then set everything anew. */
  [[nodiscard]] result<simplex_outcome> solve() noexcept {
    // Each row says: what stands at its left, plus the sum of its numbers times what stands above them, is its last
    // number; all of it divided by `common_`. What stands above is 0. The names: 0 is by how much all limits are
    // exceeded, from 1 on the amounts, and then what is left of each limit.
    for (std::size_t c = 0; c < amounts_; ++c) {
      above_[c] = static_cast<std::int64_t>(c + 1U);
    }
    above_[amounts_] = 0;
    for (std::size_t r = 0; r < limits_; ++r) {
      left_[r] = static_cast<std::int64_t>(amounts_ + r + 1U);
      row(r)[amounts_] = -1;
    }
    std::size_t worst = 0;
    for (std::size_t r = 1; r < limits_; ++r) {
      worst = last(r) < last(worst) ? r : worst;
    }
    if (limits_ != 0 &&
        last(worst) < 0) { // without anything, a limit is exceeded: first make that as little as possible
      row(limits_ + 1U)[amounts_] = 1;
      RELOCO_RETURN_IF_ERROR(turn(worst, amounts_));
      RELOCO_ASSIGN_OR_RETURN(const bool limited, improve(limits_ + 1U));
      if (!limited || last(limits_ + 1U) != 0) {
        return simplex_outcome::impossible;
      }
      for (std::size_t r = 0; r < limits_; ++r) {
        for (std::size_t c = 0; left_[r] == 0 && c <= amounts_; ++c) {
          if (row(r)[c] != 0) {
            RELOCO_RETURN_IF_ERROR(turn(r, c));
          }
        }
      }
    }
    RELOCO_ASSIGN_OR_RETURN(const bool limited, improve(limits_));
    return limited ? simplex_outcome::found : simplex_outcome::unlimited;
  }
  /** @brief How large the goal gets. After `simplex_outcome::found`. */
  [[nodiscard]] signed_fraction best() const noexcept { return simplest(last(limits_)); }
  /** @brief One of the amounts for that. */
  [[nodiscard]] signed_fraction value(std::size_t amount) const noexcept {
    for (std::size_t r = 0; r < limits_; ++r) {
      if (left_[r] == static_cast<std::int64_t>(amount) + 1) {
        return simplest(last(r));
      }
    }
    return {};
  }

private:
  static constexpr std::int64_t max = 0x7FFFFFFFFFFFFFFF;

  simplex(std::size_t limits, std::size_t amounts, span<std::int64_t> memory RELOCO_LIFETIMEBOUND) noexcept
      : table_(memory.first(memory.size() - names(limits, amounts))),
        left_(memory.last(names(limits, amounts)).first(limits)),
        above_(memory.last(saturating_sum(amounts, std::size_t{1}))), limits_(limits), amounts_(amounts) {}

  [[nodiscard]] static constexpr std::size_t names(std::size_t limits, std::size_t amounts) noexcept {
    return saturating_sum(saturating_sum(limits, amounts), std::size_t{1});
  }
  [[nodiscard]] span<std::int64_t> row(std::size_t r) noexcept {
    return table_.subspan(saturating_product(r, amounts_ + 2U), amounts_ + 2U);
  }
  [[nodiscard]] std::int64_t last(std::size_t r) const noexcept {
    return table_[saturating_product(r, amounts_ + 2U) + amounts_ + 1U];
  }
  [[nodiscard]] signed_fraction simplest(std::int64_t top) const noexcept {
    const std::uint64_t size = detail::signed_product::magnitude(top);
    const auto by = static_cast<std::int64_t>(gcd(size, static_cast<std::uint64_t>(common_)));
    return {top / by, common_ / by};
  }
  /** @brief Makes the goal in row @p goal as large as it gets; false if there is no limit to it. Always the first name
   * that is possible is taken, so that it does not go in circles (R. Bland). */
  [[nodiscard]] result<bool> improve(std::size_t goal) noexcept {
    for (;;) {
      std::size_t enters = amounts_ + 1U;
      for (std::size_t c = 0; c <= amounts_; ++c) {
        if (row(goal)[c] < 0 && above_[c] != 0 && (enters > amounts_ || above_[c] < above_[enters])) {
          enters = c;
        }
      }
      if (enters > amounts_) {
        return true;
      }
      std::size_t leaves = limits_;
      for (std::size_t r = 0; r < limits_; ++r) {
        if (row(r)[enters] > 0 && (leaves == limits_ || is_tighter(r, leaves, enters))) {
          leaves = r;
        }
      }
      if (leaves == limits_) {
        return false;
      }
      RELOCO_RETURN_IF_ERROR(turn(leaves, enters));
    }
  }
  [[nodiscard]] bool is_tighter(std::size_t a, std::size_t b, std::size_t c) noexcept {
    const auto product = [](std::int64_t x, std::int64_t y) noexcept { // none is negative
      return detail::wide_product(static_cast<std::uint64_t>(x), static_cast<std::uint64_t>(y));
    };
    const detail::wide_uint x = product(last(a), row(b)[c]);
    const detail::wide_uint y = product(last(b), row(a)[c]);
    if (x.high != y.high || x.low != y.low) {
      return x.high != y.high ? x.high < y.high : x.low < y.low;
    }
    return left_[a] < left_[b];
  }
  /** @brief What stands at the left of row @p r and above column @p c change places. All numbers stay whole: they are
   * determinants of parts of the first table (J. Edmonds). */
  [[nodiscard]] result<void> turn(std::size_t r, std::size_t c) noexcept {
    const std::int64_t pivot = row(r)[c];
    const std::int64_t sign = pivot < 0 ? -1 : 1;
    if (pivot == -max - 1) {
      return reloco::unexpected(error::integer_overflow);
    }
    for (std::size_t i = 0; i < limits_ + 2U; ++i) {
      const std::int64_t by = row(i)[c];
      for (std::size_t k = 0; i != r && k < amounts_ + 2U; ++k) {
        if (k != c) {
          const std::int64_t old = row(i)[k];
          const std::int64_t beside = row(r)[k];
          RELOCO_ASSIGN_OR_RETURN(const std::int64_t now, exact(old, pivot, by, beside));
          row(i)[k] = sign * now;
        }
      }
      if (i != r) {
        row(i)[c] = sign < 0 ? by : -by;
      }
    }
    for (std::size_t k = 0; k < amounts_ + 2U; ++k) {
      row(r)[k] = sign * (k == c ? common_ : row(r)[k]);
    }
    common_ = sign * pivot;
    const std::int64_t name = left_[r];
    left_[r] = above_[c];
    above_[c] = name;
    return {};
  }
  /** @brief (a b - c d) / common_, which leaves nothing. */
  [[nodiscard]] result<std::int64_t> exact(std::int64_t a, std::int64_t b, std::int64_t c,
                                           std::int64_t d) const noexcept {
    using detail::signed_product;
    detail::wide_uint x = detail::wide_product(signed_product::magnitude(a), signed_product::magnitude(b));
    const detail::wide_uint y = detail::wide_product(signed_product::magnitude(c), signed_product::magnitude(d));
    bool negative = (a < 0) != (b < 0);
    const bool subtract = negative == ((c < 0) != (d < 0));
    if (subtract) {
      const bool swap = x.high != y.high ? x.high < y.high : x.low < y.low;
      const detail::wide_uint more = swap ? y : x;
      const detail::wide_uint less = swap ? x : y;
      x = {more.high - less.high - (more.low < less.low ? 1U : 0U), more.low - less.low};
      negative = negative != swap;
    } else { // each is at most 2^126
      const std::uint64_t low = x.low + y.low;
      x = {x.high + y.high + (low < x.low ? 1U : 0U), low};
    }
    const std::uint64_t by = static_cast<std::uint64_t>(common_);
    if (x.high >= by) {
      return reloco::unexpected(error::integer_overflow);
    }
    const std::uint64_t size = detail::wide_divide(x, by).quotient;
    if (size > static_cast<std::uint64_t>(max)) {
      return reloco::unexpected(error::integer_overflow);
    }
    return negative ? -static_cast<std::int64_t>(size) : static_cast<std::int64_t>(size);
  }

  span<std::int64_t> table_; ///< A row for each limit, that of the goal, and that of how much is exceeded.
  span<std::int64_t> left_;
  span<std::int64_t> above_;
  std::size_t limits_;
  std::size_t amounts_;
  std::int64_t common_{1};
};

} // namespace reloco
