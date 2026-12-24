// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/broadcast.hpp>
#include <reloco/duration.hpp>
#include <reloco/rc.hpp>
#include <reloco/scope.hpp>
#include <reloco/watch.hpp>

#include <cstdint>
#include <utility>
#include <vector>

namespace {

using reloco::broadcast_channel;
using reloco::duration;
using reloco::error;
using reloco::watch_channel;

static_assert(reloco::is_send_v<reloco::watch_sender<int>> &&
              !reloco::is_send_v<reloco::watch_sender<reloco::rc<int>>>);
static_assert(!reloco::is_sync_v<reloco::broadcast_receiver<int>>);

TEST(Watch, ShowsTheLatestValue) {
  auto ends = watch_channel<int>(1);
  ASSERT_TRUE(ends);
  auto &[tx, rx] = *ends;
  EXPECT_EQ(*rx.borrow(), 1);
  EXPECT_EQ(rx.has_changed().value(), false);
  EXPECT_EQ(rx.changed_timeout(duration::from_millis(1)).error(), error::timed_out);

  EXPECT_TRUE(tx.send(2));
  EXPECT_TRUE(tx.send(3));
  EXPECT_EQ(rx.has_changed().value(), true);
  EXPECT_EQ(*rx.borrow(), 3); // does not count as seen
  auto other = rx.clone();
  EXPECT_TRUE(rx.changed());
  EXPECT_EQ(rx.has_changed().value(), false);
  EXPECT_EQ(other.has_changed().value(), true);
  EXPECT_EQ(*other.borrow_and_update(), 3);
  EXPECT_EQ(other.has_changed().value(), false);

  EXPECT_EQ(tx.send_replace(4), 3);
  tx.send_modify([](int &v) noexcept { v *= 10; });
  EXPECT_EQ(*tx.borrow(), 40);
  EXPECT_EQ(tx.receiver_count(), 2U);
  const auto late = tx.subscribe();
  EXPECT_EQ(late.has_changed().value(), false);
}

TEST(Watch, TellsEachEndWhenTheOtherIsGone) {
  auto ends = watch_channel<int>(1);
  ASSERT_TRUE(ends);
  {
    const auto tx = std::move(ends->first);
    EXPECT_TRUE(tx.send(2));
  }
  auto &rx = ends->second;
  EXPECT_TRUE(rx.changed()); // the last value still arrives
  EXPECT_EQ(rx.changed().error(), error::container_empty);
  EXPECT_EQ(rx.has_changed().error(), error::container_empty);
  EXPECT_EQ(*rx.borrow(), 2);

  auto alone = watch_channel<int>(1);
  ASSERT_TRUE(alone);
  {
    const auto rx2 = std::move(alone->second);
  }
  EXPECT_EQ(alone->first.send(5).error(), error::invalid_state);
  EXPECT_EQ(alone->first.send_replace(6), 1);
}

TEST(Watch, WakesWaitingThreads) {
  auto ends = watch_channel<std::uint64_t>(0);
  ASSERT_TRUE(ends);
  static constexpr std::uint64_t last = 2000;
  reloco::optional<reloco::watch_sender<std::uint64_t>> tx(std::move(ends->first));
  const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    std::vector<reloco::scoped_join_handle<void>> all;
    for (int t = 0; t < 3; ++t) {
      auto reader = threads.spawn([rx = tx->subscribe()]() mutable noexcept {
        std::uint64_t seen = 0;
        while (rx.changed()) {
          const auto now = rx.borrow_and_update();
          EXPECT_GE(*now, seen);
          seen = *now;
        }
        EXPECT_EQ(seen, last); // nobody misses the final value
      });
      ASSERT_TRUE(reader);
      all.push_back(std::move(*reader));
    }
    for (std::uint64_t i = 1; i <= last; ++i) {
      EXPECT_TRUE(tx->send(i));
    }
    tx.reset();
  });
  ASSERT_TRUE(ran);
}

TEST(Broadcast, GivesEveryReceiverEveryValue) {
  EXPECT_EQ(broadcast_channel<int>(0).error(), error::invalid_argument);
  auto ends = broadcast_channel<int>(4);
  ASSERT_TRUE(ends);
  auto &[tx, rx] = *ends;
  EXPECT_EQ(rx.try_recv().error(), error::try_again);
  EXPECT_EQ(tx.send(1).value(), 1U);
  auto late = tx.subscribe();
  EXPECT_EQ(tx.send(2).value(), 2U);
  EXPECT_EQ(rx.recv().value(), 1);
  EXPECT_EQ(rx.recv().value(), 2);
  EXPECT_EQ(late.recv().value(), 2);
  EXPECT_EQ(late.recv_timeout(duration::from_millis(1)).error(), error::timed_out);
  EXPECT_EQ(tx.send(3).value(), 2U);
  auto fresh = late.resubscribe();
  EXPECT_EQ(fresh.try_recv().error(), error::try_again);
  EXPECT_EQ(late.recv().value(), 3);
}

TEST(Broadcast, TellsASlowReceiverWhatItMissed) {
  auto ends = broadcast_channel<int>(3);
  ASSERT_TRUE(ends);
  auto &[tx, rx] = *ends;
  for (int i = 0; i < 8; ++i) {
    EXPECT_TRUE(tx.send(i));
  }
  EXPECT_EQ(rx.recv().error(), error::capacity_exceeded);
  EXPECT_EQ(rx.take_missed(), 5U);
  EXPECT_EQ(rx.take_missed(), 0U);
  for (int i = 5; i < 8; ++i) {
    EXPECT_EQ(rx.recv().value(), i);
  }
  EXPECT_EQ(rx.try_recv().error(), error::try_again);
}

TEST(Broadcast, ClosesWithTheLastSender) {
  auto ends = broadcast_channel<int>(2);
  ASSERT_TRUE(ends);
  auto &rx = ends->second;
  {
    const auto tx = std::move(ends->first);
    {
      auto second = tx;
      second = tx;
      EXPECT_TRUE(second.send(1));
    }
    EXPECT_EQ(rx.recv().value(), 1);
    EXPECT_EQ(rx.try_recv().error(), error::try_again);
    EXPECT_TRUE(tx.send(2));
  }
  EXPECT_EQ(rx.recv().value(), 2);
  EXPECT_EQ(rx.recv().error(), error::container_empty);

  auto alone = broadcast_channel<int>(2);
  ASSERT_TRUE(alone);
  {
    const auto gone = std::move(alone->second);
  }
  EXPECT_EQ(alone->first.send(1).error(), error::invalid_state);
}

TEST(Broadcast, AccountsForEveryValueUnderLoad) {
  auto ends = broadcast_channel<std::uint64_t>(16);
  ASSERT_TRUE(ends);
  static constexpr std::uint64_t count = 5000;
  reloco::optional<reloco::broadcast_sender<std::uint64_t>> tx(std::move(ends->first));
  const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    std::vector<reloco::scoped_join_handle<void>> all;
    for (int t = 0; t < 3; ++t) {
      auto reader = threads.spawn([rx = tx->subscribe()]() mutable noexcept {
        std::uint64_t got = 0;
        std::uint64_t missed = 0;
        for (;;) {
          const auto v = rx.recv();
          if (v) {
            EXPECT_EQ(*v, got + missed);
            ++got;
          } else if (v.error() == error::capacity_exceeded) {
            missed += rx.take_missed();
          } else {
            break;
          }
        }
        EXPECT_EQ(got + missed, count);
      });
      ASSERT_TRUE(reader);
      all.push_back(std::move(*reader));
    }
    for (std::uint64_t i = 0; i < count; ++i) {
      EXPECT_TRUE(tx->send(i));
    }
    tx.reset();
  });
  ASSERT_TRUE(ran);
}

} // namespace
