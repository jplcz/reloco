// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// model.hpp: that it finds the classic mistakes and not their correct forms; then reloco's own lock-free types.

#include <gtest/gtest.h>

#include <reloco/arc_swap.hpp>
#include <reloco/atomic_ring_buffer.hpp>
#include <reloco/barrier.hpp>
#include <reloco/concurrent_hash_map.hpp>
#include <reloco/condvar.hpp>
#include <reloco/epoch_reclaim.hpp>
#include <reloco/event.hpp>
#include <reloco/guarded_mutex.hpp>
#include <reloco/id_allocator.hpp>
#include <reloco/intrusive_ptr.hpp>
#include <reloco/linearizable.hpp>
#include <reloco/model.hpp>
#include <reloco/mpmc_queue.hpp>
#include <reloco/once.hpp>
#include <reloco/oneshot.hpp>
#include <reloco/radix_map.hpp>
#include <reloco/semaphore.hpp>
#include <reloco/seqlock.hpp>
#include <reloco/shared_ptr.hpp>
#include <reloco/spin_lock.hpp>
#include <reloco/work_pool.hpp>

#include <set>
#include <utility>

namespace {

namespace model = reloco::model;
using model::failure;
using model::run_threads;
using model::tracked;
using order = std::memory_order;
template <typename T> using atomic = reloco::sync_atomic<T>;

/** All orders were tried, and none failed. */
template <typename F> void holds(const model::options &how, F &&body) {
  const model::report r = model::explore(how, body);
  EXPECT_TRUE(r) << r.text();
  EXPECT_TRUE(r.complete()) << r.executions();
  testing::Test::RecordProperty("executions", std::to_string(r.executions()));
}
template <typename F> void holds(F &&body) { holds(model::options{}, body); }
template <typename F> void fails(failure what, F &&body) {
  const model::report r = model::explore(body);
  EXPECT_EQ(r.what(), what) << r.text();
  EXPECT_FALSE(r.text().empty());
}

// --- the checker
// ------------------------------------------------------------------------------------------------------

// Which results two threads can give, over all executions.
template <typename F> std::set<std::pair<int, int>> results(F &&body) {
  std::set<std::pair<int, int>> seen;
  const model::report r = model::explore({.preemptions = 4}, [&] { seen.insert(body()); });
  EXPECT_TRUE(r) << r.text();
  EXPECT_TRUE(r.complete());
  return seen;
}
using pairs = std::set<std::pair<int, int>>;

pairs store_buffering(order store, order load, bool fences) {
  return results([=] {
    atomic<int> x{0};
    atomic<int> y{0};
    int a = 0;
    int b = 0;
    run_threads(
        [&] {
          x.store(1, store);
          if (fences) {
            reloco::sync_fence(order::seq_cst);
          }
          a = y.load(load);
        },
        [&] {
          y.store(1, store);
          if (fences) {
            reloco::sync_fence(order::seq_cst);
          }
          b = x.load(load);
        });
    return std::pair(a, b);
  });
}

TEST(Model, StoreBuffering) {
  const pairs all{{0, 0}, {0, 1}, {1, 0}, {1, 1}};
  const pairs ordered{{0, 1}, {1, 0}, {1, 1}};
  EXPECT_EQ(store_buffering(order::relaxed, order::relaxed, false), all);
  EXPECT_EQ(store_buffering(order::release, order::acquire, false), all);
  EXPECT_EQ(store_buffering(order::seq_cst, order::acquire, false), all);
  EXPECT_EQ(store_buffering(order::seq_cst, order::seq_cst, false), ordered);
  EXPECT_EQ(store_buffering(order::relaxed, order::relaxed, true), ordered);
}

pairs message_passing(order store, order load, bool fences) {
  return results([=] {
    atomic<int> data{0};
    atomic<int> flag{0};
    int a = 0;
    int b = 0;
    run_threads(
        [&] {
          data.store(1, order::relaxed);
          if (fences) {
            reloco::sync_fence(order::release);
          }
          flag.store(1, store);
        },
        [&] {
          a = flag.load(load);
          if (fences) {
            reloco::sync_fence(order::acquire);
          }
          b = data.load(order::relaxed);
        });
    return std::pair(a, b);
  });
}

TEST(Model, MessagePassing) {
  const pairs all{{0, 0}, {0, 1}, {1, 0}, {1, 1}};
  const pairs ordered{{0, 0}, {0, 1}, {1, 1}};
  EXPECT_EQ(message_passing(order::release, order::acquire, false), ordered);
  EXPECT_EQ(message_passing(order::relaxed, order::relaxed, true), ordered);
  EXPECT_EQ(message_passing(order::relaxed, order::acquire, false), all);
  EXPECT_EQ(message_passing(order::release, order::relaxed, false), all);
}

TEST(Model, OneAtomicIsCoherent) { // two loads never go back
  holds([] {
    atomic<int> x{0};
    run_threads(
        [&] {
          x.store(1, order::relaxed);
          x.store(2, order::relaxed);
        },
        [&] {
          const int a = x.load(order::relaxed);
          const int b = x.load(order::relaxed);
          RELOCO_ASSERT(a <= b, "went back in time");
        });
    RELOCO_ASSERT(x.load(order::relaxed) == 2, "after the join, the newest");
  });
}

TEST(Model, FourThreadsAgreeOnlyWhenOrdered) { // independent reads of independent writes
  const auto body = [](order o) {
    return [o] {
      atomic<int> x{0};
      atomic<int> y{0};
      int a = 0;
      int b = 0;
      int c = 0;
      int d = 0;
      run_threads([&] { x.store(1, o); }, [&] { y.store(1, o); },
                  [&] {
                    a = x.load(o == order::seq_cst ? o : order::acquire);
                    b = y.load(o == order::seq_cst ? o : order::acquire);
                  },
                  [&] {
                    c = y.load(o == order::seq_cst ? o : order::acquire);
                    d = x.load(o == order::seq_cst ? o : order::acquire);
                  });
      RELOCO_ASSERT(!(a == 1 && b == 0 && c == 1 && d == 0), "saw the stores in different orders");
    };
  };
  holds(body(order::seq_cst));
  fails(failure::assertion, body(order::release));
}

TEST(Model, ReadModifyWriteKeepsTheRelease) {
  holds([] {
    tracked<int> data(0);
    atomic<int> flag{0};
    run_threads(
        [&] {
          data.set(1);
          flag.store(1, order::release);
        },
        [&] { (void)flag.fetch_add(10, order::relaxed); },
        [&] {
          if (flag.load(order::acquire) % 10 != 0) {
            RELOCO_ASSERT(data.get() == 1, "not published");
          }
        });
  });
}

TEST(Model, FindsLostUpdates) {
  fails(failure::assertion, [] {
    atomic<int> n{0};
    const auto add = [&] { n.store(n.load() + 1); };
    run_threads(add, add);
    RELOCO_ASSERT(n.load() == 2, "an update was lost");
  });
  holds([] {
    atomic<int> n{0};
    const auto add = [&] { ++n; };
    run_threads(add, add);
    RELOCO_ASSERT(n.load() == 2, "an update was lost");
  });
}

TEST(Model, FindsDataRaces) {
  const auto publish = [](order store, order load) {
    return [=] {
      tracked<int> data(0);
      atomic<bool> ready{false};
      run_threads(
          [&] {
            data.set(1);
            ready.store(true, store);
          },
          [&] {
            if (ready.load(load)) {
              RELOCO_ASSERT(data.get() == 1, "not published");
            }
          });
    };
  };
  holds(publish(order::release, order::acquire));
  fails(failure::data_race, publish(order::relaxed, order::acquire));
  fails(failure::data_race, publish(order::release, order::relaxed));
}

TEST(Model, FindsDeadlocks) {
  const auto body = [](bool same) {
    return [same] {
      reloco::mutex a;
      reloco::mutex b;
      const auto both = [](const reloco::mutex &first, const reloco::mutex &second) {
        const reloco::unique_lock<reloco::mutex> one(first);
        const reloco::unique_lock<reloco::mutex> two(second);
      };
      run_threads([&] { both(a, b); }, [&] { same ? both(a, b) : both(b, a); });
    };
  };
  holds(body(true));
  fails(failure::deadlock, body(false));
}

TEST(Model, FindsLostWakeUps) {
  // The flag is not looked at under the lock, so the notification can come before the wait.
  fails(failure::deadlock, [] {
    reloco::mutex m;
    reloco::condition_variable c;
    atomic<bool> ready{false};
    run_threads(
        [&] {
          if (!ready.load()) {
            reloco::unique_lock<reloco::mutex> held(m);
            (void)c.wait(held);
          }
        },
        [&] {
          ready.store(true);
          c.notify_one();
        });
  });
}

TEST(Model, FindsEndlessLoops) {
  fails(failure::livelock, [] {
    atomic<bool> never{false};
    run_threads([&] {
      while (!never.load()) {
        reloco::hint::spin_loop();
      }
    });
  });
}

TEST(Model, WaitingLoopsEnd) {
  holds([] {
    atomic<bool> ready{false};
    run_threads([&] { ready.store(true, order::relaxed); },
                [&] {
                  while (!ready.load(order::relaxed)) {
                    reloco::hint::spin_loop();
                  }
                });
  });
}

TEST(Model, FindsUsesOfFreedMemory) {
  struct node {
    atomic<int> value{0};
  };
  fails(failure::use_after_free, [] {
    auto made = reloco::unique_ptr<node>::try_create();
    RELOCO_ASSERT(made.has_value(), "memory");
    RELOCO_UNSAFE("the mistake that this looks for: a pointer to what another thread frees; the engine stops before "
                  "the access") {
      node *const raw = made->get();
      atomic<bool> gone{false};
      run_threads(
          [&] {
            made->reset();
            gone.store(true, order::release);
          },
          [&] {
            if (gone.load(order::acquire)) {
              (void)raw->value.load();
            }
          });
    }
  });
}

TEST(Model, TimeMovesOnlyWithTimeouts) {
  holds([] {
    const reloco::event never;
    const reloco::instant start = reloco::instant::now();
    run_threads([&] { RELOCO_ASSERT(!never.wait_for(reloco::duration::from_secs(3600)), "nobody set it"); });
    RELOCO_ASSERT(start.elapsed() == reloco::duration::from_secs(3600), "an hour passed");
  });
}

TEST(Model, SaysWhenItIsNotComplete) {
  const model::report r = model::explore({.max_executions = 3}, [] {
    atomic<int> n{0};
    const auto add = [&] { ++n; };
    run_threads(add, add, add);
  });
  EXPECT_TRUE(r);
  EXPECT_FALSE(r.complete());
  EXPECT_EQ(r.executions(), 3U);
}

TEST(Model, RefusesBodiesThatDiffer) {
  int runs = 0;
  fails(failure::not_repeatable, [&] {
    atomic<int> n{0};
    const bool more = ++runs % 2 == 0;
    run_threads([&] { ++n; },
                [&] {
                  ++n;
                  if (more) {
                    (void)n.load();
                  }
                },
                [&] { ++n; });
  });
}

TEST(Model, AtomicsAreOrdinaryOutside) {
  atomic<int> n{1};
  EXPECT_EQ(n.fetch_add(2), 1);
  int expected = 3;
  EXPECT_TRUE(n.compare_exchange_strong(expected, 7));
  EXPECT_EQ(n.load(), 7);
  static_assert(sizeof(atomic<int>) == sizeof(std::atomic<int>));
  const reloco::guarded_mutex<int> m(1);
  *m.lock() = 2;
  EXPECT_EQ(*m.lock(), 2);
}

// --- reloco
// -----------------------------------------------------------------------------------------------------------

TEST(ModelReloco, SpinLock) {
  holds([] {
    reloco::guarded_mutex<tracked<int>, reloco::spin_lock> n{tracked<int>(0)};
    const auto add = [&] {
      const auto held = n.lock();
      held->set(held->get() + 1);
    };
    run_threads(add, add);
    RELOCO_ASSERT(n.lock()->get() == 2, "an update was lost");
  });
}

TEST(ModelReloco, MpmcQueue) {
  holds([] {
    reloco::inline_mpmc_queue<tracked<int>, 2> q;
    int got = 0;
    run_threads([&] { RELOCO_ASSERT(q.try_push(1).has_value(), "room for both"); },
                [&] { RELOCO_ASSERT(q.try_push(2).has_value(), "room for both"); },
                [&] {
                  for (int i = 0; i < 2; ++i) {
                    if (const auto v = q.try_pop()) {
                      got += v->get();
                    }
                  }
                });
    while (const auto v = q.try_pop()) {
      got += v->get();
    }
    RELOCO_ASSERT(got == 3, "each one once");
  });
}

int taken(const reloco::mpmc_queue<tracked<int>> &q) {
  const auto v = q.try_pop();
  return v ? v->get() : 0;
}
TEST(ModelReloco, MpmcQueueReusesCells) {
  holds([] {
    reloco::inline_mpmc_queue<tracked<int>, 2> q;
    RELOCO_ASSERT(q.try_push(1).has_value() && q.try_push(2).has_value(), "full");
    int popped = 0;
    run_threads([&] { popped = taken(q); }, [&] { (void)q.try_push(3); });
    RELOCO_ASSERT(popped == 1 && taken(q) == 2, "in order");
  });
}

TEST(ModelReloco, RingBuffer) {
  holds([] {
    reloco::inline_spsc_ring_buffer<int, 2> ring;
    auto ends = ring.split();
    run_threads(
        [&] {
          int next = 1;
          for (int i = 0; i < 3; ++i) {
            next += ends.first.try_push(next) ? 1 : 0;
          }
        },
        [&] {
          int last = 0;
          for (int i = 0; i < 3; ++i) {
            if (const auto v = ends.second.try_pop()) {
              RELOCO_ASSERT(*v == last + 1, "in order, and each one once");
              last = *v;
            }
          }
        });
  });
}

// How seqlock.hpp works, with a payload that the checker sees: two relaxed atomics.
template <bool Fence> void sequence_lock() {
  atomic<unsigned> sequence{0};
  atomic<int> a{0};
  atomic<int> b{0};
  run_threads(
      [&] {
        (void)sequence.fetch_add(1, order::acquire);
        if (Fence) {
          reloco::sync_fence(order::release);
        }
        a.store(1, order::relaxed);
        b.store(1, order::relaxed);
        (void)sequence.fetch_add(1, order::release);
      },
      [&] {
        const unsigned before = sequence.load(order::acquire);
        const int x = a.load(order::relaxed);
        const int y = b.load(order::relaxed);
        reloco::sync_fence(order::acquire);
        if (before % 2 == 0 && sequence.load(order::relaxed) == before) {
          RELOCO_ASSERT(x == y, "a torn snapshot was taken for a good one");
        }
      });
}
TEST(ModelReloco, SeqlockNeedsItsFence) {
  holds(sequence_lock<true>);
  fails(failure::assertion, sequence_lock<false>);
}

TEST(ModelReloco, SharedPtr) {
  holds([] {
    auto made = reloco::try_allocate_shared<tracked<int>>(reloco::default_allocator(), 5);
    RELOCO_ASSERT(made.has_value(), "memory");
    reloco::weak_ptr<tracked<int>> weak = *made;
    reloco::shared_ptr<tracked<int>> a = *made;
    reloco::shared_ptr<tracked<int>> b = std::move(*made);
    run_threads(
        [&] {
          RELOCO_ASSERT((*a).get() == 5, "alive");
          a = nullptr;
        },
        [&] {
          RELOCO_ASSERT((*b).get() == 5, "alive");
          b = nullptr;
        },
        [&] {
          if (const auto again = weak.lock()) {
            RELOCO_ASSERT((**again).get() == 5, "alive");
          }
        });
    RELOCO_ASSERT(weak.expired(), "nobody has it");
  });
}

TEST(ModelReloco, ArcSwap) {
  holds([] {
    const auto make = [](int v) {
      auto p = reloco::try_allocate_shared<tracked<int>>(reloco::default_allocator(), v);
      RELOCO_ASSERT(p.has_value(), "memory");
      return std::move(*p);
    };
    const reloco::arc_swap<tracked<int>> current(make(1));
    auto next = make(2);
    run_threads([&] { current.store(std::exchange(next, nullptr)); },
                [&] {
                  const auto seen = current.load();
                  RELOCO_ASSERT((*seen).get() == 1 || (*seen).get() == 2, "one of the two");
                });
    const auto last = current.load();
    RELOCO_ASSERT((*last).get() == 2, "the new one");
  });
}

TEST(ModelReloco, EpochReclaim) {
  holds([] {
    const reloco::epoch_collector collector;
    const auto value = reloco::epoch_ptr<tracked<int>>::try_create(collector, 1);
    RELOCO_ASSERT(value.has_value(), "memory");
    const auto reader = collector.try_register();
    RELOCO_ASSERT(reader.has_value(), "memory");
    run_threads(
        [&] {
          const auto pinned = reader->pin();
          const auto seen = value->load(pinned);
          RELOCO_ASSERT(seen.has_value() && (*seen).get() >= 1, "freed too early");
        },
        [&] {
          RELOCO_ASSERT(value->try_store(2).has_value(), "memory");
          collector.collect();
        });
    collector.collect();
    RELOCO_ASSERT(collector.pending() == 0, "no reader is left");
  });
}

TEST(ModelReloco, RadixMap) {
  holds([] {
    const reloco::epoch_collector collector;
    const reloco::radix_map<tracked<int>> map(collector);
    RELOCO_ASSERT(map.try_insert(1, 1).has_value(), "memory");
    const auto reader = collector.try_register();
    RELOCO_ASSERT(reader.has_value(), "memory");
    run_threads(
        [&] {
          const auto pinned = reader->pin();
          if (const auto v = map.find(pinned, 1)) {
            RELOCO_ASSERT((*v).get() == 1, "freed too early");
          }
        },
        [&] {
          RELOCO_ASSERT(map.try_insert(100, 2).has_value(), "memory"); // a node above
          (void)map.erase(1);
          collector.collect();
        });
  });
}

TEST(ModelReloco, ConcurrentHashMap) {
  using map_type = reloco::concurrent_hash_map<int, tracked<int>, reloco::hash<int>, std::equal_to<>, 1>;
  holds([] { // a value is replaced and erased while it is read
    const reloco::epoch_collector collector;
    const map_type map(collector);
    RELOCO_ASSERT(map.try_insert(1, 1).has_value(), "memory");
    const auto reader = collector.try_register();
    RELOCO_ASSERT(reader.has_value(), "memory");
    run_threads(
        [&] {
          const auto pinned = reader->pin();
          if (const auto v = map.find(pinned, 1)) {
            RELOCO_ASSERT((*v).get() == 1 || (*v).get() == 2, "freed too early");
          }
        },
        [&] {
          RELOCO_ASSERT(map.try_insert_or_assign(1, 2).has_value(), "memory");
          (void)map.erase(1);
          collector.collect();
        });
  });
  holds([] { // the table is replaced while it is read
    const reloco::epoch_collector collector;
    const map_type map(collector);
    for (int i = 0; i < 6; ++i) {
      RELOCO_ASSERT(map.try_insert(i, i + 1).has_value(), "memory");
    }
    const auto reader = collector.try_register();
    RELOCO_ASSERT(reader.has_value(), "memory");
    run_threads(
        [&] {
          const auto pinned = reader->pin();
          const auto v = map.find(pinned, 3);
          RELOCO_ASSERT(v.has_value() && (*v).get() == 4, "it was there all the time");
        },
        [&] {
          RELOCO_ASSERT(map.try_insert(6, 7).has_value(), "memory");
          RELOCO_ASSERT(map.try_insert(7, 8).has_value(), "memory");
          collector.collect();
        });
  });
}

TEST(ModelReloco, WorkPool) {
  holds([] { // a thread that comes at any moment works with the caller, or finds nothing
    const reloco::work_pool pool;
    reloco::array<tracked<int>, 2> all{};
    run_threads([&] { pool.serve(); },
                [&] {
                  for (int round = 1; round < 3; ++round) {
                    pool.for_each(all.as_span(), [](tracked<int> &v) noexcept { v.set(v.get() + 1); }, 1);
                    RELOCO_ASSERT(all[0].get() == round && all[1].get() == round, "each once");
                  }
                  pool.stop();
                });
  });
}

TEST(ModelReloco, IdAllocator) {
  holds([] {
    const reloco::inline_id_allocator<2> ids;
    reloco::array<tracked<int>, 2> slots{};
    auto use = [&](int mark) {
      return [&, mark] {
        for (int i = 0; i < 2; ++i) {
          if (const auto id = ids.try_lease()) {
            tracked<int> &mine = slots[id->id()];
            mine.set(mark);
            RELOCO_ASSERT(mine.get() == mark, "two have the same id");
          } else {
            RELOCO_ASSERT(false, "two threads, two ids");
          }
        }
      };
    };
    run_threads(use(1), use(2));
    RELOCO_ASSERT(ids.size() == 0, "all came back");
  });
}

TEST(ModelReloco, Once) {
  holds([] {
    const reloco::once start;
    tracked<int> value(0);
    atomic<int> runs{0};
    const auto use = [&] {
      start.call_once([&] {
        ++runs;
        value.set(7);
      });
      RELOCO_ASSERT(value.get() == 7, "not ready");
    };
    run_threads(use, use, use);
    RELOCO_ASSERT(runs.load() == 1, "once");
  });
}

TEST(ModelReloco, Event) {
  holds([] {
    const reloco::event ready;
    tracked<int> value(0);
    run_threads(
        [&] {
          value.set(7);
          ready.set();
        },
        [&] {
          ready.wait();
          RELOCO_ASSERT(value.get() == 7, "not ready");
        });
  });
  holds([] {
    const reloco::auto_reset_event turn;
    run_threads([&] { turn.set(); }, [&] { turn.wait(); });
    RELOCO_ASSERT(!turn.try_wait(), "only one");
  });
}

TEST(ModelReloco, Semaphore) {
  holds([] {
    const reloco::semaphore one(1);
    tracked<int> value(0);
    const auto use = [&] {
      one.acquire();
      value.set(value.get() + 1);
      one.release();
    };
    run_threads(use, use);
    RELOCO_ASSERT(value.get() == 2, "an update was lost");
  });
}

TEST(ModelReloco, Barrier) {
  holds([] {
    const reloco::barrier both(2);
    tracked<int> a(0);
    tracked<int> b(0);
    run_threads(
        [&] {
          a.set(1);
          (void)both.wait();
          RELOCO_ASSERT(b.get() == 1, "not there yet");
        },
        [&] {
          b.set(1);
          (void)both.wait();
          RELOCO_ASSERT(a.get() == 1, "not there yet");
        });
  });
}

TEST(ModelReloco, Oneshot) {
  holds([] {
    auto ends = reloco::oneshot_channel<tracked<int>>();
    RELOCO_ASSERT(ends.has_value(), "memory");
    reloco::optional<reloco::oneshot_sender<tracked<int>>> sender(std::move(ends->first));
    reloco::oneshot_receiver<tracked<int>> receiver(std::move(ends->second));
    run_threads(
        [&] {
          auto mine = sender.take();
          (void)std::move(*mine).send(7);
        },
        [&] {
          const auto got = receiver.recv();
          RELOCO_ASSERT(got.has_value() && got->get() == 7, "sent");
        });
  });
}

// --- linearizable.hpp
// ------------------------------------------------------------------------------------------------------

/** A number that each call reads and makes one more. */
struct ticket_model {
  int value = 0;
  bool step(int, const reloco::optional<int> &got) noexcept { return !got.has_value() || *got == value++; }
  friend bool operator==(const ticket_model &a, const ticket_model &b) noexcept { return a.value == b.value; }
};
template <typename F> void take_tickets(F &&next) {
  reloco::linearizable::history<int, int, 2, 2> h;
  atomic<int> n{0};
  auto threads = h.threads();
  auto [first, second] = threads.as_span().split_at(1);
  auto &a = first[0];
  auto &b = second[0];
  run_threads(
      [&] {
        (void)a.run(0, [&] { return next(n); });
        (void)a.run(0, [&] { return next(n); });
      },
      [&] { (void)b.run(0, [&] { return next(n); }); });
  const auto r = h.check(ticket_model{}, reloco::default_allocator());
  RELOCO_ASSERT(r && r->good(), "no order explains it");
}
TEST(ModelLinearizable, EveryHistoryOfASmallTest) {
  holds([] { take_tickets([](atomic<int> &n) { return n.fetch_add(1, order::relaxed); }); });
  fails(failure::assertion, [] {
    take_tickets([](atomic<int> &n) {
      const int v = n.load(order::relaxed);
      n.store(v + 1, order::relaxed);
      return v;
    });
  });
}

} // namespace
