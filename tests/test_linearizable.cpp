// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// linearizable.hpp: histories that are known to be right or wrong, all small ones against a search through every
// order, and what reloco's own containers give to real threads. test_model.cpp uses it in the model checker.

#include <gtest/gtest.h>

#include <reloco/default_allocator.hpp>
#include <reloco/inline_vec_deque.hpp>
#include <reloco/linearizable.hpp>
#include <reloco/mpmc_queue.hpp>
#include <reloco/random.hpp>
#include <reloco/scope.hpp>
#include <reloco/sync_atomic.hpp>
#include <reloco/thread.hpp>

#include <algorithm>
#include <initializer_list>
#include <utility>
#include <vector>

namespace {

namespace lin = reloco::linearizable;
using reloco::default_allocator;
using reloco::optional;

/** A register: a write gives 0, a read what is there. */
struct cell_op {
  bool writes = false;
  int value = 0;
};
struct cell_model {
  int value = 0;
  bool step(const cell_op &o, const optional<int> &got) noexcept {
    if (o.writes) {
      value = o.value;
      return true;
    }
    return !got.has_value() || *got == value;
  }
  friend bool operator==(const cell_model &a, const cell_model &b) noexcept { return a.value == b.value; }
};
using cell_call = lin::call<cell_op, int>;
constexpr std::uint64_t never = ~std::uint64_t{0};
cell_call write(int v, std::uint64_t from, std::uint64_t to) {
  return {{true, v}, to == never ? optional<int>() : 0, from, to};
}
cell_call read(int v, std::uint64_t from, std::uint64_t to) { return {{false, 0}, v, from, to}; }
lin::outcome judge(reloco::span<const cell_call> h) {
  const auto r = lin::check(cell_model{}, h, default_allocator());
  EXPECT_TRUE(r);
  return r ? r->what : lin::outcome::unknown;
}

lin::outcome known(std::initializer_list<cell_call> h) {
  const std::vector<cell_call> all(h);
  return judge(reloco::span<const cell_call>(all));
}

TEST(Linearizable, KnownHistories) {
  using lin::outcome;
  EXPECT_EQ(known({}), outcome::good);
  EXPECT_EQ(known({write(1, 1, 2), read(1, 3, 4)}), outcome::good);
  EXPECT_EQ(known({write(1, 1, 2), read(0, 3, 4)}), outcome::bad);  // the write had ended
  EXPECT_EQ(known({write(1, 1, 4), read(0, 2, 3)}), outcome::good); // both at once: either
  EXPECT_EQ(known({write(1, 1, 4), read(1, 2, 3)}), outcome::good);
  // Once one has seen the new value, no later one sees the old.
  EXPECT_EQ(known({write(1, 1, 8), read(1, 2, 3), read(0, 4, 5)}), outcome::bad);
  EXPECT_EQ(known({write(1, 1, 8), read(0, 2, 3), read(1, 4, 5)}), outcome::good);
  // A write that never returned: seen or not, but not taken back.
  EXPECT_EQ(known({write(1, 1, never), read(0, 2, 3)}), outcome::good);
  EXPECT_EQ(known({write(1, 1, never), read(0, 2, 3), read(1, 4, 5)}), outcome::good);
  EXPECT_EQ(known({write(1, 1, never), read(1, 2, 3), read(0, 4, 5)}), outcome::bad);
}

/** The slow way: every order. */
bool any_order(reloco::span<const cell_call> h) {
  reloco::array<std::size_t, 6> order{0, 1, 2, 3, 4, 5};
  EXPECT_EQ(h.size(), order.size());
  do {
    bool good = true;
    cell_model m;
    for (std::size_t i = 0; i < order.size() && good; ++i) {
      for (std::size_t k = i + 1; k < order.size(); ++k) {
        good = good && h[order[k]].ended > h[order[i]].begun;
      }
      good = good && m.step(h[order[i]].op, h[order[i]].result);
    }
    if (good) {
      return true;
    }
  } while (std::next_permutation(order.begin(), order.end()));
  return false;
}
TEST(Linearizable, AsEveryOrderSays) {
  reloco::xoshiro256ss random(5);
  int good = 0;
  int bad = 0;
  for (int round = 0; round < 3000; ++round) {
    // Three threads with two calls each, whose beginnings and ends are mixed.
    reloco::array<cell_call, 6> h{};
    reloco::array<std::size_t, 12> events{0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2};
    reloco::shuffle(events.as_span(), random);
    reloco::array<std::size_t, 3> seen{};
    for (std::size_t t = 0; t < events.size(); ++t) {
      const std::size_t n = seen[events[t]]++;
      cell_call &c = h[events[t] * 2 + n / 2];
      (n % 2 == 0 ? c.begun : c.ended) = t + 1;
    }
    for (cell_call &c : h) {
      c.op = {random() % 2 == 0, static_cast<int>(random() % 3)};
      c.result = static_cast<int>(random() % 3);
    }
    const bool expected = any_order(h.as_span());
    ASSERT_EQ(judge(h.as_span()), expected ? lin::outcome::good : lin::outcome::bad) << round;
    (expected ? good : bad) += 1;
  }
  EXPECT_GT(good, 100);
  EXPECT_GT(bad, 100);
}

TEST(Linearizable, SaysHowFarItCameAndWhenItGaveUp) {
  const std::vector<cell_call> h{write(1, 1, 2), read(1, 3, 4), read(2, 5, 6)};
  const reloco::span<const cell_call> calls(h);
  const auto r = lin::check(cell_model{}, calls, default_allocator());
  ASSERT_TRUE(r);
  EXPECT_FALSE(r->good());
  EXPECT_EQ(r->ordered, 2U);
  EXPECT_EQ(r->order[0], 0);
  EXPECT_EQ(r->order[1], 1);
  const auto soon = lin::check(cell_model{}, calls, default_allocator(), 1);
  ASSERT_TRUE(soon);
  EXPECT_EQ(soon->what, lin::outcome::unknown);
}

/** A queue with room for two: 0 is a pop, any other number is pushed. A push may say that it is full, and a pop that it
 * is empty, at any time: `mpmc_queue` does so while another thread is midway in the cell that is next, even if a later
 * cell was filled already. What goes through has to keep its order, and nothing may be lost or come twice. */
struct queue_model {
  reloco::inline_vec_deque<int, 2> items;
  bool step(int op, const optional<int> &got) noexcept {
    if (got.has_value() && *got == (op != 0 ? 0 : -1)) {
      return true; // refused, and nothing has changed
    }
    if (op != 0) {
      const bool fits = items.size() < 2;
      if (fits) {
        (void)items.try_push_back(op);
      }
      return !got.has_value() || *got == (fits ? 1 : 0);
    }
    const int first = items.empty() ? -1 : items[0];
    if (!items.empty()) {
      (void)items.pop_front();
    }
    return !got.has_value() || *got == first;
  }
  friend bool operator==(const queue_model &a, const queue_model &b) noexcept {
    bool same = a.items.size() == b.items.size();
    for (std::size_t i = 0; same && i < a.items.size(); ++i) {
      same = a.items[i] == b.items[i];
    }
    return same;
  }
  [[nodiscard]] reloco::result<queue_model> try_clone() const noexcept {
    RELOCO_ASSIGN_OR_RETURN(auto all, items.try_clone());
    return queue_model{std::move(all)};
  }
};

/** What three threads get from a queue, many times. */
TEST(Linearizable, MpmcQueue) {
  for (int round = 0; round < 300; ++round) {
    reloco::inline_mpmc_queue<int, 2> q;
    lin::history<int, int, 3, 6> h;
    auto threads = h.threads();
    reloco::sync_atomic<int> inside{0};
    const auto work = [&q, &inside](lin::recorder<int, int> &mine, int first) noexcept {
      for (int i = 0; i < 6; ++i) {
        const int op = i % 2 == 0 ? first + i : 0;
        (void)mine.run(op, [&]() noexcept {
          if (op != 0) {
            const bool in = q.try_push(op).has_value();
            inside.fetch_add(in ? 1 : 0);
            return in ? 1 : 0;
          }
          const auto v = q.try_pop();
          inside.fetch_sub(v ? 1 : 0);
          return v ? *v : -1;
        });
      }
    };
    auto [first, others] = threads.as_span().split_at(1);
    auto [second, third] = std::move(others).split_at(1);
    lin::recorder<int, int> &a = first[0];
    lin::recorder<int, int> &b = second[0];
    lin::recorder<int, int> &c = third[0];
    const auto ran = reloco::scope([&](reloco::thread_scope &s) noexcept {
      const auto t = s.spawn([&work, &a]() noexcept { work(a, 10); });
      const auto u = s.spawn([&work, &b]() noexcept { work(b, 20); });
      EXPECT_TRUE(t && u);
      work(c, 30);
    });
    (void)ran;
    const auto r = h.check(queue_model{}, default_allocator());
    ASSERT_TRUE(r);
    ASSERT_NE(r->what, lin::outcome::bad) << "round " << round << ", explains " << r->ordered;
    while (q.try_pop()) { // nobody is midway any more: all that is left comes
      inside.fetch_sub(1);
    }
    ASSERT_EQ(inside.load(), 0) << "round " << round;
  }
}

/** A counter that reads and writes in two steps loses updates, and an atomic one does not. */
struct counter_model {
  int value = 0;
  bool step(int, const optional<int> &got) noexcept { return !got.has_value() || *got == value++; }
  friend bool operator==(const counter_model &a, const counter_model &b) noexcept { return a.value == b.value; }
};
template <typename F> bool counts(F &&next) {
  bool good = true;
  for (int round = 0; round < 200 && good; ++round) {
    reloco::sync_atomic<int> n{0};
    reloco::sync_atomic<int> ready{0};
    lin::history<int, int, 2, 30> h;
    auto threads = h.threads();
    const auto work = [&](lin::recorder<int, int> &mine) noexcept {
      ready.fetch_add(1);
      while (ready.load() != 2) {
      }
      for (int i = 0; i < 30; ++i) {
        (void)mine.run(0, [&]() noexcept { return next(n); });
      }
    };
    auto [first, second] = threads.as_span().split_at(1);
    lin::recorder<int, int> &a = first[0];
    lin::recorder<int, int> &b = second[0];
    const auto ran = reloco::scope([&](reloco::thread_scope &s) noexcept {
      const auto t = s.spawn([&work, &a]() noexcept { work(a); });
      if (!t) {
        ready.fetch_add(1);
      }
      EXPECT_TRUE(t);
      work(b);
    });
    (void)ran;
    const auto r = h.check(counter_model{}, default_allocator());
    good = r && r->good();
  }
  return good;
}
TEST(Linearizable, FindsLostUpdates) {
  EXPECT_TRUE(counts([](reloco::sync_atomic<int> &n) noexcept { return n.fetch_add(1); }));
  EXPECT_FALSE(counts([](reloco::sync_atomic<int> &n) noexcept {
    const int v = n.load();
    reloco::this_thread::yield();
    n.store(v + 1);
    return v;
  }));
}

} // namespace
