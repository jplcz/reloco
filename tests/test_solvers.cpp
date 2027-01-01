// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sat_solver.hpp, exact_cover.hpp and simplex.hpp, against trying everything.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/exact_cover.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/random.hpp>
#include <reloco/sat_solver.hpp>
#include <reloco/simplex.hpp>

#include <algorithm>
#include <cstdint>
#include <limits>
#include <set>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using clause = std::vector<std::int32_t>;

bool holds(const clause &c, std::uint32_t yes) {
  bool any = false;
  for (const std::int32_t l : c) {
    const bool is = (yes >> (static_cast<unsigned>(l < 0 ? -l : l) - 1U) & 1U) != 0;
    any = any || is == (l > 0);
  }
  return any;
}
std::int32_t any_literal(reloco::xoshiro256ss &random, std::uint32_t variables) {
  const auto v = static_cast<std::int32_t>(1 + random.next() % variables);
  return random.next() % 2 == 0 ? v : -v;
}

TEST(SatSolver, AsTryingEverything) {
  reloco::xoshiro256ss random(1);
  std::size_t impossible = 0;
  for (int i = 0; i < 4000; ++i) {
    const auto variables = static_cast<std::uint32_t>(1 + random.next() % 9);
    std::vector<std::uint32_t> memory(reloco::sat_solver::memory_for(variables, 50, 200));
    auto s = reloco::sat_solver::try_create(variables, memory);
    ASSERT_TRUE(s);
    std::vector<clause> all;
    for (int round = 0; round < 4; ++round) {
      const std::size_t more = random.next() % 12;
      for (std::size_t k = 0; k < more; ++k) {
        clause c(1 + random.next() % 4);
        for (std::int32_t &l : c) {
          l = any_literal(random, variables);
        }
        all.push_back(c);
        ASSERT_TRUE(s->try_add(span<const std::int32_t>(c)));
      }
      clause assumed(random.next() % 3);
      for (std::int32_t &l : assumed) {
        l = any_literal(random, variables);
      }
      const auto works = [&all, &assumed](std::uint32_t yes) {
        bool ok = true;
        for (const clause &c : all) {
          ok = ok && holds(c, yes);
        }
        for (const std::int32_t l : assumed) {
          ok = ok && holds({l}, yes);
        }
        return ok;
      };
      bool expected = false;
      for (std::uint32_t yes = 0; yes < (1U << variables) && !expected; ++yes) {
        expected = works(yes);
      }
      const auto found = s->solve(span<const std::int32_t>(assumed));
      ASSERT_TRUE(found);
      ASSERT_EQ(*found, expected);
      impossible += expected ? 0U : 1U;
      if (expected) {
        std::uint32_t yes = 0;
        for (std::uint32_t v = 0; v < variables; ++v) {
          yes |= s->value(v + 1) ? 1U << v : 0U;
        }
        ASSERT_TRUE(works(yes));
      }
    }
  }
  EXPECT_GT(impossible, 1000U);
}

/** @brief One more pigeon than there are holes: only possible to show by learning a lot. */
void pigeons(std::int32_t holes, std::size_t memory_size) {
  std::vector<std::uint32_t> memory(memory_size);
  auto s = reloco::sat_solver::try_create(static_cast<std::uint32_t>(holes * (holes + 1)), memory);
  ASSERT_TRUE(s);
  const auto in = [holes](std::int32_t pigeon, std::int32_t hole) { return pigeon * holes + hole + 1; };
  for (std::int32_t p = 0; p <= holes; ++p) {
    clause c;
    for (std::int32_t h = 0; h < holes; ++h) {
      c.push_back(in(p, h));
      for (std::int32_t other = 0; other < p; ++other) {
        ASSERT_TRUE(s->try_add({-in(p, h), -in(other, h)}));
      }
    }
    ASSERT_TRUE(s->try_add(span<const std::int32_t>(c)));
  }
  EXPECT_EQ(s->solve({}, 5).error(), error::timed_out);
  const auto found = s->solve();
  ASSERT_TRUE(found);
  EXPECT_FALSE(*found);
}

TEST(SatSolver, Pigeons) {
  pigeons(6, 100000);
  pigeons(6, 4000); // it has to forget again and again
  pigeons(7, 100000);
}

TEST(SatSolver, ManyVariables) {
  reloco::xoshiro256ss random(2);
  int possible = 0;
  for (int i = 0; i < 40; ++i) {
    constexpr std::uint32_t variables = 120;
    std::vector<std::uint32_t> memory(reloco::sat_solver::memory_for(variables, 510, 1530));
    auto s = reloco::sat_solver::try_create(variables, memory);
    ASSERT_TRUE(s);
    std::vector<clause> all;
    for (std::size_t k = 0; k < 505; ++k) { // where about half of them are possible, and all are hard
      clause c{any_literal(random, variables), any_literal(random, variables), any_literal(random, variables)};
      ASSERT_TRUE(s->try_add(span<const std::int32_t>(c)));
      all.push_back(c);
    }
    const auto found = s->solve();
    ASSERT_TRUE(found);
    possible += *found ? 1 : 0;
    for (const clause &c : all) {
      bool any = !*found;
      for (const std::int32_t l : c) {
        any = any || s->value(static_cast<std::uint32_t>(l < 0 ? -l : l)) == (l > 0);
      }
      ASSERT_TRUE(any);
    }
  }
  EXPECT_GT(possible, 5);
  EXPECT_LT(possible, 38);
}

TEST(SatSolver, WhatDoesNotFit) {
  std::vector<std::uint32_t> memory(40);
  EXPECT_EQ(reloco::sat_solver::try_create(4, memory).error(), error::capacity_exceeded);
  auto s = reloco::sat_solver::try_create(3, memory);
  ASSERT_TRUE(s);
  EXPECT_EQ(s->try_add({1, 4}).error(), error::out_of_range);
  EXPECT_EQ(s->try_add({0}).error(), error::out_of_range);
  EXPECT_EQ(s->try_add({std::numeric_limits<std::int32_t>::min()}).error(), error::out_of_range);
  EXPECT_EQ(s->try_add({1, 2, 3, 1, 2, 3}).error(), error::capacity_exceeded);
  ASSERT_TRUE(s->try_add({2}));
  ASSERT_TRUE(s->try_add({1, 3}));
  EXPECT_EQ(s->solve({7}).error(), error::out_of_range);
  EXPECT_EQ(s->solve({2}).error(), error::capacity_exceeded); // no room to learn
  std::vector<std::uint32_t> more(100);
  auto t = reloco::sat_solver::try_create(3, more);
  ASSERT_TRUE(t);
  ASSERT_TRUE(t->try_add({2}));
  EXPECT_EQ(t->solve({2}).value_or(false), true);
  EXPECT_TRUE(t->value(2));
  EXPECT_EQ(t->solve({-2}).value_or(true), false);
  ASSERT_TRUE(t->try_add(span<const std::int32_t>()));
  EXPECT_EQ(t->solve().value_or(true), false);
}

std::uint64_t queens(std::uint32_t n) {
  const std::size_t size = n;
  std::vector<reloco::cover_node> memory(reloco::exact_cover::memory_for(6 * size - 2, 4 * size * size));
  auto board = reloco::exact_cover::try_create(2 * size, 4 * size - 2, memory);
  EXPECT_TRUE(board);
  for (std::uint32_t x = 0; x < n; ++x) {
    for (std::uint32_t y = 0; y < n; ++y) {
      EXPECT_TRUE(board->try_add(x * n + y, {x, n + y, 2 * n + x + y, 4 * n - 1 + x + n - 1 - y}));
    }
  }
  std::vector<std::uint32_t> room(2 * size);
  return board->solve(room, [](span<const std::uint32_t>) noexcept { return true; }).value_or(0);
}

TEST(ExactCover, Queens) {
  EXPECT_EQ(queens(1), 1U);
  EXPECT_EQ(queens(3), 0U);
  EXPECT_EQ(queens(6), 4U);
  EXPECT_EQ(queens(8), 92U);
}

struct found_ways {
  std::set<std::uint32_t> all{};
  std::size_t most{1000};
  bool operator()(span<const std::uint32_t> choices) noexcept {
    std::uint32_t way = 0;
    for (const std::uint32_t c : choices) {
      way |= 1U << c;
    }
    all.insert(way);
    return all.size() < most;
  }
};

TEST(ExactCover, AsTryingEverything) {
  reloco::xoshiro256ss random(3);
  for (int i = 0; i < 5000; ++i) {
    const std::size_t items = random.next() % 7;
    const std::size_t optional = random.next() % 3;
    const std::size_t all_items = items + optional;
    const std::size_t choices = all_items == 0 ? 0 : random.next() % 10;
    std::vector<reloco::cover_node> memory(reloco::exact_cover::memory_for(all_items, choices * all_items));
    auto problem = reloco::exact_cover::try_create(items, optional, memory);
    ASSERT_TRUE(problem);
    std::vector<std::uint32_t> covers;
    for (std::uint32_t c = 0; c < choices; ++c) {
      std::uint32_t mask = static_cast<std::uint32_t>(1 + random.next() % ((1U << all_items) - 1U));
      mask &= random.next() % 2 == 0 ? static_cast<std::uint32_t>(random.next()) : ~0U;
      std::vector<std::uint32_t> list;
      for (std::uint32_t k = 0; k < all_items; ++k) {
        if ((mask >> k & 1U) != 0) {
          list.push_back(k);
        }
      }
      ASSERT_TRUE(problem->try_add(c, span<const std::uint32_t>(list)));
      covers.push_back(mask);
    }
    std::set<std::uint32_t> expected;
    const std::uint32_t needed = (1U << items) - 1U;
    for (std::uint32_t way = 0; way < (1U << choices); ++way) {
      std::uint32_t seen = 0;
      bool ok = true;
      for (std::uint32_t c = 0; c < choices; ++c) {
        const std::uint32_t mask = (way >> c & 1U) != 0 ? covers.at(c) : 0;
        ok = ok && (seen & mask) == 0 && ((way >> c & 1U) == 0 || (mask & needed) != 0);
        seen |= mask;
      }
      if (ok && (seen & needed) == needed) {
        expected.insert(way);
      }
    }
    std::vector<std::uint32_t> room(2 * items);
    for (int again = 0; again < 2; ++again) {
      found_ways first;
      first.most = 1;
      const auto one = problem->solve(room, first);
      ASSERT_TRUE(one);
      ASSERT_EQ(*one, std::min<std::uint64_t>(1, expected.size()));
      found_ways found;
      const auto count = problem->solve(room, found);
      ASSERT_TRUE(count);
      ASSERT_EQ(*count, expected.size());
      ASSERT_EQ(found.all, expected); // so also after it stopped early it is as before
    }
  }
}

TEST(ExactCover, WhatDoesNotFit) {
  std::vector<reloco::cover_node> memory(6);
  EXPECT_EQ(reloco::exact_cover::try_create(6, 0, memory).error(), error::capacity_exceeded);
  auto problem = reloco::exact_cover::try_create(2, 0, memory);
  ASSERT_TRUE(problem);
  EXPECT_EQ(problem->try_add(0, {2}).error(), error::out_of_range);
  EXPECT_EQ(problem->try_add(0, {1, 1}).error(), error::invalid_argument);
  ASSERT_TRUE(problem->try_add(0, {1}));
  ASSERT_TRUE(problem->try_add(1, {0}));
  EXPECT_EQ(problem->try_add(0, {0, 1}).error(), error::capacity_exceeded);
  std::vector<std::uint32_t> room(4);
  found_ways found;
  EXPECT_EQ(problem->solve(span<std::uint32_t>(room).first(2), found).error(), error::capacity_exceeded);
  EXPECT_EQ(problem->solve(room, found).value_or(0), 1U);
}

TEST(Simplex, ABook) {
  std::vector<std::int64_t> memory(reloco::simplex::memory_for(3, 2));
  auto plan = reloco::simplex::try_create(3, 2, memory);
  ASSERT_TRUE(plan);
  ASSERT_TRUE(plan->set_goal(reloco::array<std::int64_t, 2>{{3, 5}}.as_span()));
  ASSERT_TRUE(plan->set_limit(0, reloco::array<std::int64_t, 2>{{1, 0}}.as_span(), 4));
  ASSERT_TRUE(plan->set_limit(1, reloco::array<std::int64_t, 2>{{0, 2}}.as_span(), 12));
  ASSERT_TRUE(plan->set_limit(2, reloco::array<std::int64_t, 2>{{3, 2}}.as_span(), 18));
  ASSERT_EQ(plan->solve().value_or(reloco::simplex_outcome::impossible), reloco::simplex_outcome::found);
  EXPECT_EQ(plan->best().top, 36);
  EXPECT_EQ(plan->best().bottom, 1);
  EXPECT_EQ(plan->value(0).top, 2);
  EXPECT_EQ(plan->value(1).top, 6);
}

std::int64_t times(std::int64_t a, std::int64_t b) { return reloco::checked_mul(a, b).value(); }

/** @brief All corners: where as many limits as there are amounts (2) are met exactly. */
TEST(Simplex, AsTryingAllCorners) {
  reloco::xoshiro256ss random(4);
  reloco::array<int, 3> outcomes{};
  for (int i = 0; i < 20000; ++i) {
    const std::size_t limits = 1 + random.next() % 5;
    auto number = [&random](std::uint64_t range) {
      return static_cast<std::int64_t>(random.next() % (2 * range + 1)) - static_cast<std::int64_t>(range);
    };
    struct limit {
      reloco::array<std::int64_t, 2> weights;
      std::int64_t most;
    };
    std::vector<limit> all;
    for (std::size_t k = 0; k < limits; ++k) {
      all.push_back({{{number(5), number(5)}}, number(8)});
    }
    const reloco::array<std::int64_t, 2> goal{{number(4), number(4)}};
    std::vector<std::int64_t> memory(reloco::simplex::memory_for(limits, 2));
    auto plan = reloco::simplex::try_create(limits, 2, memory);
    ASSERT_TRUE(plan);
    ASSERT_TRUE(plan->set_goal(goal.as_span()));
    for (std::size_t k = 0; k < limits; ++k) {
      ASSERT_TRUE(plan->set_limit(k, all.at(k).weights.as_span(), all.at(k).most));
    }
    all.push_back({{{-1, 0}}, 0});
    all.push_back({{{0, -1}}, 0});
    // And a wide fence, which shows whether there is no limit.
    all.push_back({{{1, 1}}, 100000});
    bool possible = false;
    std::int64_t best_top = 0;
    std::int64_t best_bottom = 1;
    for (std::size_t a = 0; a < all.size(); ++a) {
      for (std::size_t b = 0; b < a; ++b) {
        const limit &p = all.at(a);
        const limit &q = all.at(b);
        std::int64_t bottom = times(p.weights[0], q.weights[1]) - times(p.weights[1], q.weights[0]);
        std::int64_t x = times(p.most, q.weights[1]) - times(p.weights[1], q.most);
        std::int64_t y = times(p.weights[0], q.most) - times(p.most, q.weights[0]);
        if (bottom == 0) {
          continue;
        }
        x = bottom < 0 ? -x : x;
        y = bottom < 0 ? -y : y;
        bottom = bottom < 0 ? -bottom : bottom;
        bool inside = true;
        for (const limit &l : all) {
          inside = inside && times(l.weights[0], x) + times(l.weights[1], y) <= times(l.most, bottom);
        }
        const std::int64_t top = times(goal[0], x) + times(goal[1], y);
        if (inside && (!possible || times(top, best_bottom) > times(best_top, bottom))) {
          possible = true;
          best_top = top;
          best_bottom = bottom;
        }
      }
    }
    const auto outcome = plan->solve();
    ASSERT_TRUE(outcome);
    const bool unlimited = possible && best_top / best_bottom > 1000; // no corner without the fence is that far
    const auto expected = !possible   ? reloco::simplex_outcome::impossible
                          : unlimited ? reloco::simplex_outcome::unlimited
                                      : reloco::simplex_outcome::found;
    ASSERT_EQ(static_cast<int>(*outcome), static_cast<int>(expected)) << i;
    ++outcomes[static_cast<std::size_t>(*outcome)];
    if (*outcome == reloco::simplex_outcome::found) {
      const reloco::signed_fraction best = plan->best();
      ASSERT_EQ(times(best.top, best_bottom), times(best_top, best.bottom));
      const reloco::signed_fraction x = plan->value(0);
      const reloco::signed_fraction y = plan->value(1);
      const std::int64_t bottom = times(x.bottom, y.bottom);
      const std::int64_t left = times(x.top, y.bottom);
      const std::int64_t right = times(y.top, x.bottom);
      ASSERT_EQ(times(times(goal[0], left) + times(goal[1], right), best.bottom), times(best.top, bottom));
      for (const limit &l : all) {
        ASSERT_LE(times(l.weights[0], left) + times(l.weights[1], right), times(l.most, bottom));
      }
    }
  }
  for (const int n : outcomes) {
    EXPECT_GT(n, 500);
  }
}

TEST(Simplex, LargerOnes) {
  // What the best is worth is the same as in the dual problem: the least of the limits by prices that pay for all.
  reloco::xoshiro256ss random(5);
  for (int i = 0; i < 300; ++i) {
    constexpr std::size_t limits = 7;
    constexpr std::size_t amounts = 6;
    std::vector<std::int64_t> memory(reloco::simplex::memory_for(limits, amounts));
    std::vector<std::int64_t> other(reloco::simplex::memory_for(amounts, limits));
    auto plan = reloco::simplex::try_create(limits, amounts, memory);
    auto prices = reloco::simplex::try_create(amounts, limits, other);
    ASSERT_TRUE(plan && prices);
    std::vector<std::vector<std::int64_t>> weights(limits, std::vector<std::int64_t>(amounts));
    std::vector<std::int64_t> most(limits);
    std::vector<std::int64_t> goal(amounts);
    for (std::size_t r = 0; r < limits; ++r) {
      for (std::int64_t &w : weights.at(r)) {
        w = static_cast<std::int64_t>(random.next() % 10);
      }
      most.at(r) = static_cast<std::int64_t>(random.next() % 50);
      ASSERT_TRUE(plan->set_limit(r, weights.at(r), most.at(r)));
    }
    std::vector<std::int64_t> negative(limits);
    for (std::size_t r = 0; r < limits; ++r) {
      negative.at(r) = -most.at(r);
    }
    ASSERT_TRUE(prices->set_goal(negative));
    for (std::size_t c = 0; c < amounts; ++c) {
      goal.at(c) = static_cast<std::int64_t>(random.next() % 10);
      std::vector<std::int64_t> column(limits);
      for (std::size_t r = 0; r < limits; ++r) {
        column.at(r) = -weights.at(r).at(c);
      }
      ASSERT_TRUE(prices->set_limit(c, column, -goal.at(c)));
    }
    ASSERT_TRUE(plan->set_goal(goal));
    const auto a = plan->solve();
    const auto b = prices->solve();
    ASSERT_TRUE(a && b);
    ASSERT_EQ(*a == reloco::simplex_outcome::found, *b == reloco::simplex_outcome::found);
    if (*a == reloco::simplex_outcome::found) {
      ASSERT_EQ(plan->best().top, -prices->best().top);
      ASSERT_EQ(plan->best().bottom, prices->best().bottom);
    }
  }
  std::vector<std::int64_t> memory(reloco::simplex::memory_for(1, 1));
  EXPECT_EQ(reloco::simplex::try_create(1, 2, memory).error(), error::capacity_exceeded);
  auto plan = reloco::simplex::try_create(1, 1, memory);
  ASSERT_TRUE(plan);
  const reloco::array<std::int64_t, 1> least{{std::numeric_limits<std::int64_t>::min()}};
  EXPECT_EQ(plan->set_goal(least.as_span()).error(), error::integer_overflow);
  EXPECT_EQ(plan->set_limit(0, least.as_span(), 0).error(), error::integer_overflow);
  EXPECT_EQ(plan->set_limit(1, least.as_span(), 0).error(), error::out_of_range);
}

} // namespace
