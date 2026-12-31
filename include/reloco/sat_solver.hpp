// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sat_solver.hpp
 * @brief `sat_solver`: finds yes or no for many variables so that all of many conditions hold, or shows that there is
 * no way: which versions of packages fit together, which options exclude each other, plans, puzzles. In memory of the
 * caller, without recursion.
 *
 * @code
 * // Variables count from 1; -2 is "not 2". Each clause says: at least one of these.
 * reloco::vector<std::uint32_t> memory = ...;                       // sat_solver::memory_for(3, 2, 5), or more
 * RELOCO_ASSIGN_OR_RETURN(auto s, reloco::sat_solver::try_create(3, memory));
 * RELOCO_RETURN_IF_ERROR(s.try_add({1, 2}));                        // 1 or 2
 * RELOCO_RETURN_IF_ERROR(s.try_add({-1, 3}));                       // if 1, then 3
 * RELOCO_ASSIGN_OR_RETURN(const bool possible, s.solve());
 * if (possible) use(s.value(3));
 * s.solve({-3});                                                    // and if it is not 3? The clauses stay as they are
 * @endcode
 *
 * It learns a new clause from each dead end, as all fast solvers do. Thousands of variables with some structure are
 * mostly solved at once; but nobody knows a way that is always fast, so give `solve` a limit if the clauses are not
 * your own. What was learned stays for the next `solve`; if memory gets short, the less useful half goes.
 */

#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>

namespace reloco {

/** @brief See the file comment. */
class RELOCO_POINTER sat_solver {
public:
  /** @brief How many numbers of memory are enough for so many clauses with so many literals altogether, with room to
   * learn. More makes hard problems faster. */
  [[nodiscard]] static constexpr std::size_t memory_for(std::size_t variables, std::size_t clauses,
                                                        std::size_t literals) noexcept {
    const std::size_t given = saturating_sum(saturating_product(clauses, header), literals);
    const std::size_t learned = saturating_product(saturating_sum(variables, header), std::size_t{20});
    return saturating_sum(saturating_sum(saturating_product(variables, per_variable), std::size_t{1}),
                          saturating_sum(saturating_sum(given, given), learned));
  }
  /** @brief A problem with variables from 1 to @p variables, and no clause yet. `capacity_exceeded` if @p memory is too
   * small even for that. */
  [[nodiscard]] static result<sat_solver> try_create(std::uint32_t variables,
                                                     span<std::uint32_t> memory RELOCO_LIFETIMEBOUND) noexcept {
    if (variables > 0x3FFFFFFFU || memory.size() >= none ||
        memory.size() < saturating_sum(saturating_product(std::size_t{variables}, per_variable), std::size_t{1})) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return sat_solver(variables, memory);
  }

  /** @brief Adds that at least one of @p literals has to be so: a number for "yes", with a minus for "no".
   * `out_of_range` for a variable that is not there, `capacity_exceeded` if memory is short; then nothing changed. */
  [[nodiscard]] result<void> try_add(span<const std::int32_t> literals) noexcept {
    if (literals.size() > m_.size() || m_.size() - top_ < literals.size() + header) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<std::uint32_t> all = m_.subspan(top_ + header, literals.size());
    for (std::size_t i = 0; i < literals.size(); ++i) {
      if (!is_there(literals[i])) {
        return reloco::unexpected(error::out_of_range);
      }
      all[i] = coded(literals[i]);
    }
    all.sort();
    std::size_t size = 0;
    for (std::size_t i = 0; i < all.size(); ++i) {
      const std::uint32_t l = all[i];
      if (is_true(l) || (size != 0 && all[size - 1U] == (l ^ 1U))) {
        return {}; // it holds anyway
      }
      if (!is_false(l) && (size == 0 || all[size - 1U] != l)) {
        all[size++] = l;
      }
    }
    if (size == 0) {
      impossible_ = true;
    } else if (size == 1) {
      set(all[0], none);
      impossible_ = propagate() != none || impossible_;
    } else {
      (void)attach(size, 0);
    }
    return {};
  }
  [[nodiscard]] result<void> try_add(std::initializer_list<std::int32_t> literals) noexcept {
    RELOCO_UNSAFE("the elements of an initializer list live as long as the call") {
      return try_add(span<const std::int32_t>(literals.begin(), literals.size()));
    }
  }

  /**
   * @brief Whether there is a way for all clauses and, for this time only, all of @p assumed to be so; then `value` has
   * one. `timed_out` after @p most_conflicts dead ends, which can be tried again and goes on with what it learned;
   * `capacity_exceeded` if there is too little memory to learn.
   */
  [[nodiscard]] result<bool> solve(span<const std::int32_t> assumed = {},
                                   std::uint64_t most_conflicts = ~std::uint64_t{0}) noexcept {
    for (const std::int32_t l : assumed) {
      if (!is_there(l)) {
        return reloco::unexpected(error::out_of_range);
      }
    }
    const result<bool> out = search(assumed, most_conflicts);
    back_to(0);
    return out;
  }
  [[nodiscard]] result<bool> solve(std::initializer_list<std::int32_t> assumed,
                                   std::uint64_t most_conflicts = ~std::uint64_t{0}) noexcept {
    RELOCO_UNSAFE("the elements of an initializer list live as long as the call") {
      return solve(span<const std::int32_t>(assumed.begin(), assumed.size()), most_conflicts);
    }
  }
  /** @brief What @p variable is in the way that the last `solve` found. Until the next `try_add`. */
  [[nodiscard]] bool value(std::uint32_t variable) const noexcept {
    RELOCO_ASSERT(variable != 0 && variable <= flags_.size(), "sat_solver: there is no such variable");
    const std::uint32_t f = flags_[variable - std::size_t{1}];
    return (f & ((f & is_set) != 0 ? is_yes : last_yes)) != 0; // set: there is no other way
  }
  [[nodiscard]] std::uint32_t variables() const noexcept { return static_cast<std::uint32_t>(flags_.size()); }

private:
  static constexpr std::uint32_t none = ~std::uint32_t{0};
  static constexpr std::size_t per_variable = 10;
  // A clause in memory: its size, how good it is (0 if it was given), the next clauses that watch its first and its
  // second literal, and the literals. A literal is twice its variable, from 0 on, plus 1 for "no".
  static constexpr std::size_t header = 4;
  static constexpr std::uint32_t is_set = 1;
  static constexpr std::uint32_t is_yes = 2;
  static constexpr std::uint32_t last_yes = 4;
  static constexpr std::uint32_t seen = 8;
  static constexpr std::uint32_t level_seen = 16; // of the level with the number of this variable, plus 1

  sat_solver(std::uint32_t variables, span<std::uint32_t> memory RELOCO_LIFETIMEBOUND) noexcept {
    auto take = [&memory](std::size_t count) noexcept {
      const span<std::uint32_t> part = memory.first(count);
      memory = memory.subspan(count);
      return part;
    };
    flags_ = take(variables);
    level_ = take(variables);
    reason_ = take(variables);
    trail_ = take(variables);
    heap_ = take(variables);
    place_ = take(variables);
    activity_ = take(variables);
    begins_ = take(std::size_t{variables} + 1U);
    m_ = memory;
    flags_.fill(0);
    activity_.fill(0);
    place_.fill(none);
    top_ = std::size_t{2} * variables;
    m_.first(top_).fill(none);
    for (std::uint32_t v = 0; v < variables; ++v) {
      heap_push(v);
    }
  }

  // ---- literals ----

  [[nodiscard]] bool is_there(std::int32_t l) const noexcept {
    const std::int64_t v = l < 0 ? -std::int64_t{l} : std::int64_t{l};
    return v != 0 && v <= static_cast<std::int64_t>(flags_.size());
  }
  [[nodiscard]] static std::uint32_t coded(std::int32_t l) noexcept {
    const std::uint32_t v = static_cast<std::uint32_t>(l < 0 ? -std::int64_t{l} : std::int64_t{l}) - 1U;
    return v * 2U + (l < 0 ? 1U : 0U);
  }
  [[nodiscard]] bool is_true(std::uint32_t l) const noexcept {
    const std::uint32_t f = flags_[l / 2U];
    return (f & is_set) != 0 && ((f & is_yes) != 0) == (l % 2U == 0);
  }
  [[nodiscard]] bool is_false(std::uint32_t l) const noexcept { return is_true(l ^ 1U); }
  void set(std::uint32_t l, std::uint32_t reason) noexcept {
    const std::size_t v = l / 2U;
    flags_[v] = (flags_[v] & ~is_yes) | is_set | (l % 2U == 0 ? is_yes : 0U);
    level_[v] = levels_;
    reason_[v] = reason;
    trail_[set_++] = l;
  }
  void decide(std::uint32_t l) noexcept {
    begins_[levels_++] = static_cast<std::uint32_t>(set_);
    set(l, none);
  }
  void back_to(std::uint32_t level) noexcept {
    if (levels_ <= level) {
      return;
    }
    const std::size_t from = begins_[level];
    while (set_ > from) {
      const std::uint32_t v = trail_[--set_] / 2U;
      const std::uint32_t f = flags_[v];
      flags_[v] = (f & ~(is_set | last_yes)) | ((f & is_yes) != 0 ? last_yes : 0U); // what it was is tried first again
      heap_push(v);
    }
    done_ = set_;
    levels_ = level;
  }

  // ---- clauses ----

  [[nodiscard]] span<std::uint32_t> literals_of(std::size_t clause) noexcept {
    return m_.subspan(saturating_sum(clause, header), m_[clause]);
  }
  void watch(std::size_t clause) noexcept {
    for (std::size_t i = 0; i < 2; ++i) {
      const std::size_t literal = m_[clause + header + i];
      m_[clause + 2U + i] = m_[literal];
      m_[literal] = static_cast<std::uint32_t>(clause);
    }
  }
  /** @brief Makes a clause of the @p size literals that are where the next one begins. */
  [[nodiscard]] std::uint32_t attach(std::size_t size, std::uint32_t worth) noexcept {
    const std::size_t clause = top_;
    m_[clause] = static_cast<std::uint32_t>(size);
    m_[clause + 1U] = worth;
    top_ = clause + header + size;
    watch(clause);
    return static_cast<std::uint32_t>(clause);
  }
  /** @brief Sets what follows; the clause that cannot hold any more, or none. */
  [[nodiscard]] std::uint32_t propagate() noexcept {
    while (done_ < set_) {
      const std::uint32_t wrong = trail_[done_++] ^ 1U;
      std::size_t link = wrong; // where the number of the clause at hand is
      while (m_[link] != none) {
        const std::size_t clause = m_[link];
        const std::size_t first = clause + header;
        if (m_[first] == wrong) {
          std::swap(m_[first], m_[first + 1U]);
          std::swap(m_[clause + 2U], m_[clause + 3U]);
        }
        const std::size_t next = clause + 3U;
        const std::uint32_t other = m_[first];
        if (is_true(other)) {
          link = next;
          continue;
        }
        const std::size_t size = m_[clause];
        std::size_t k = 2;
        while (k < size && is_false(m_[first + k])) {
          ++k;
        }
        if (k < size) { // watch that one instead
          const std::size_t instead = m_[first + k];
          m_[first + k] = wrong;
          m_[first + 1U] = static_cast<std::uint32_t>(instead);
          m_[link] = m_[next];
          m_[next] = m_[instead];
          m_[instead] = static_cast<std::uint32_t>(clause);
          continue;
        }
        if (is_false(other)) {
          return static_cast<std::uint32_t>(clause);
        }
        set(other, static_cast<std::uint32_t>(clause));
        link = next;
      }
    }
    return none;
  }
  /** @brief Forgets the less useful half of what was learned. */
  void forget() noexcept {
    std::uint64_t sum = 0;
    std::uint64_t count = 0;
    for (std::size_t c = 2U * flags_.size(); c < top_; c += header + m_[c]) {
      sum += m_[c + 1U];
      count += m_[c + 1U] != 0 ? 1U : 0U;
    }
    const std::uint64_t average = count == 0 ? 0 : sum / count;
    m_.first(2U * flags_.size()).fill(none);
    std::size_t to = 2U * flags_.size();
    const std::size_t end = top_;
    bool odd = false;
    learned_ = 0;
    for (std::size_t c = to; c < end;) {
      const std::size_t whole = header + m_[c];
      const std::uint32_t worth = m_[c + 1U];
      const std::size_t v = m_[c + header] / 2U;
      const bool is_reason = (flags_[v] & is_set) != 0 && reason_[v] == c;
      odd = worth == average ? !odd : odd;
      if (is_reason || worth <= 2 || worth < average || (worth == average && odd)) {
        for (std::size_t i = 0; i < whole; ++i) {
          m_[to + i] = m_[c + i];
        }
        if (is_reason) {
          reason_[v] = static_cast<std::uint32_t>(to);
        }
        watch(to);
        to += whole;
        learned_ += worth != 0 ? 1U : 0U;
      }
      c += whole;
    }
    top_ = to;
  }

  // ---- search ----

  [[nodiscard]] result<bool> search(span<const std::int32_t> assumed, std::uint64_t most_conflicts) noexcept {
    std::uint64_t conflicts = 0;
    std::uint64_t until_restart = 100;
    std::uint64_t restarts = 1;
    while (!impossible_) {
      const std::size_t needed = flags_.size() + header;
      if (m_.size() - top_ < needed || learned_ > most_learned_) {
        forget();
        most_learned_ += most_learned_ / 8U;
        if (m_.size() - top_ < needed) {
          return reloco::unexpected(error::capacity_exceeded);
        }
      }
      const std::uint32_t conflict = propagate();
      if (conflict != none) {
        if (levels_ == 0) {
          impossible_ = true;
          break;
        }
        ++conflicts;
        learn(conflict);
        continue;
      }
      if (conflicts >= most_conflicts) {
        return reloco::unexpected(error::timed_out);
      }
      if (conflicts >= until_restart) {
        until_restart = conflicts + 100U * luby(++restarts);
        back_to(0);
      }
      std::uint32_t next = none;
      for (std::size_t i = 0; i < assumed.size() && next == none; ++i) {
        const std::uint32_t l = coded(assumed[i]);
        if (is_false(l)) {
          return false;
        }
        next = is_true(l) ? none : l;
      }
      while (next == none && heap_size_ != 0) {
        const std::uint32_t v = heap_pop();
        const std::uint32_t f = flags_[v];
        next = (f & is_set) != 0 ? none : v * 2U + ((f & last_yes) != 0 ? 0U : 1U);
      }
      if (next == none) {
        return true;
      }
      decide(next);
    }
    return false;
  }
  /** @brief 1 1 2 1 1 2 4 and so on: how long to go on before starting again with what was learned. */
  [[nodiscard]] static std::uint64_t luby(std::uint64_t i) noexcept {
    for (;;) {
      std::uint64_t whole = 1; // the least 2^k - 1 that is not less than i
      while (whole < i) {
        whole = whole * 2U + 1U;
      }
      if (whole <= i) {
        return (whole + 1U) / 2U;
      }
      i -= whole / 2U;
    }
  }
  /** @brief From a clause that cannot hold, finds one with a single literal of this level, goes back and sets that. */
  void learn(std::uint32_t conflict) noexcept {
    const std::size_t begin = top_ + header; // the first place is for that literal
    std::size_t size = 1;
    std::size_t open = 0; // of this level
    std::size_t at = set_;
    std::uint32_t clause = conflict;
    std::uint32_t last = none;
    do {
      for (const std::uint32_t l : literals_of(clause)) {
        const std::uint32_t v = l / 2U;
        if (l == last || (flags_[v] & seen) != 0 || level_[v] == 0) {
          continue;
        }
        flags_[v] |= seen;
        bump(v);
        if (level_[v] == levels_) {
          ++open;
        } else {
          m_[begin + size++] = l;
        }
      }
      do {
        last = trail_[--at];
      } while ((flags_[last / 2U] & seen) == 0);
      flags_[last / 2U] &= ~seen;
      clause = reason_[last / 2U];
      --open;
    } while (open != 0);
    m_[begin] = last ^ 1U;
    // Those that follow from the others are not needed.
    const span<std::uint32_t> all = m_.subspan(begin, size);
    std::size_t kept = 1;
    for (std::size_t i = 1; i < size; ++i) {
      if (!follows(all[i])) {
        exchange(all, i, kept++);
      }
    }
    std::uint32_t worth = 1; // from how many levels they are: the fewer, the better
    std::size_t highest = 1;
    for (std::size_t i = 1; i < size; ++i) {
      const std::uint32_t v = all[i] / 2U;
      flags_[v] &= ~seen;
      if (i < kept) {
        std::uint32_t &mark = flags_[level_[v] - 1U];
        worth += (mark & level_seen) == 0 ? 1U : 0U;
        mark |= level_seen;
        highest = level_[v] > level_[all[highest] / 2U] ? i : highest;
      }
    }
    for (std::size_t i = 1; i < kept; ++i) {
      flags_[level_[all[i] / 2U] - 1U] &= ~level_seen;
    }
    increment_ += increment_ / 16U;
    const std::uint32_t follows_now = all[0];
    if (kept == 1) {
      back_to(0);
      set(follows_now, none);
      return;
    }
    exchange(all, 1, highest);
    back_to(level_[all[1] / 2U]);
    const std::uint32_t clause_now = attach(kept, worth);
    set(follows_now, clause_now);
    ++learned_;
  }
  static void exchange(span<std::uint32_t> all, std::size_t a, std::size_t b) noexcept {
    const std::uint32_t was = all[a];
    all[a] = all[b];
    all[b] = was;
  }
  /** @brief Whether @p l is so because of others that are in the clause anyway. */
  [[nodiscard]] bool follows(std::uint32_t l) noexcept {
    const std::uint32_t reason = reason_[l / 2U];
    if (reason == none) {
      return false;
    }
    for (const std::uint32_t other : literals_of(reason)) {
      if (other != (l ^ 1U) && (flags_[other / 2U] & seen) == 0 && level_[other / 2U] != 0) {
        return false;
      }
    }
    return true;
  }

  // ---- which variable is next: that which was in most of the last conflicts ----

  void bump(std::uint32_t v) noexcept {
    activity_[v] += increment_;
    if (activity_[v] >= 0x40000000U) {
      for (std::uint32_t &a : activity_) {
        a >>= 16U;
      }
      increment_ = (increment_ >> 16U) + 16U;
    }
    if (place_[v] != none) {
      rise(place_[v]);
    }
  }
  void put(std::size_t place, std::uint32_t v) noexcept {
    heap_[place] = v;
    place_[v] = static_cast<std::uint32_t>(place);
  }
  void rise(std::size_t at) noexcept {
    const std::uint32_t v = heap_[at];
    for (; at != 0 && activity_[heap_[(at - 1U) / 2U]] < activity_[v]; at = (at - 1U) / 2U) {
      put(at, heap_[(at - 1U) / 2U]);
    }
    put(at, v);
  }
  void heap_push(std::uint32_t v) noexcept {
    if (place_[v] == none) {
      put(heap_size_, v);
      const std::size_t at = heap_size_++;
      rise(at);
    }
  }
  [[nodiscard]] std::uint32_t heap_pop() noexcept {
    const std::uint32_t first = heap_[0];
    place_[first] = none;
    const std::uint32_t v = heap_[--heap_size_];
    std::size_t at = 0;
    if (heap_size_ == 0) {
      return first;
    }
    for (;;) {
      std::size_t child = 2U * at + 1U;
      if (child < heap_size_ - 1U && activity_[heap_[child + 1U]] > activity_[heap_[child]]) {
        ++child;
      }
      if (child >= heap_size_ || activity_[heap_[child]] <= activity_[v]) {
        break;
      }
      put(at, heap_[child]);
      at = child;
    }
    put(at, v);
    return first;
  }

  span<std::uint32_t> flags_{};
  span<std::uint32_t> level_{};
  span<std::uint32_t> reason_{};
  span<std::uint32_t> trail_{};
  span<std::uint32_t> heap_{};
  span<std::uint32_t> place_{};
  span<std::uint32_t> activity_{};
  span<std::uint32_t> begins_{}; ///< Of each level in trail_.
  span<std::uint32_t> m_{};      ///< The first clause that watches each literal, then the clauses.
  std::size_t top_{0};
  std::size_t set_{0};
  std::size_t done_{0};
  std::size_t heap_size_{0};
  std::uint64_t learned_{0};
  std::uint64_t most_learned_{2000};
  std::uint32_t levels_{0};
  std::uint32_t increment_{1024};
  bool impossible_{false};
};

} // namespace reloco
