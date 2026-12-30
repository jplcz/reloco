// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/duration.hpp>
#include <reloco/oneshot.hpp>
#include <reloco/thread.hpp>

#include <utility>

TEST(OneshotTest, SendThenRecv) {
  auto ends = reloco::oneshot_channel<int>();
  ASSERT_TRUE(ends.has_value());
  auto [tx, rx] = std::move(ends).value();

  ASSERT_TRUE(std::move(tx).send(7).has_value());
  auto value = rx.recv();
  ASSERT_TRUE(value.has_value());
  EXPECT_EQ(*value, 7);

  auto again = rx.try_recv();
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error(), reloco::error::container_empty);
}

TEST(OneshotTest, TryRecvBeforeSendIsTryAgain) {
  auto ends = reloco::oneshot_channel<int>();
  ASSERT_TRUE(ends.has_value());
  auto [tx, rx] = std::move(ends).value();

  auto early = rx.try_recv();
  ASSERT_FALSE(early.has_value());
  EXPECT_EQ(early.error(), reloco::error::try_again);
  ASSERT_TRUE(std::move(tx).send(1).has_value());
  EXPECT_TRUE(rx.try_recv().has_value());
}

TEST(OneshotTest, DroppedSenderUnblocksReceiver) {
  auto ends = reloco::oneshot_channel<int>();
  ASSERT_TRUE(ends.has_value());
  auto rx = std::move(ends->second);
  {
    auto tx = std::move(ends->first);
  }

  auto value = rx.recv();
  ASSERT_FALSE(value.has_value());
  EXPECT_EQ(value.error(), reloco::error::container_empty);
}

TEST(OneshotTest, SendToDroppedReceiverFails) {
  auto ends = reloco::oneshot_channel<int>();
  ASSERT_TRUE(ends.has_value());
  auto tx = std::move(ends->first);
  {
    auto rx = std::move(ends->second);
  }

  auto sent = std::move(tx).send(1);
  ASSERT_FALSE(sent.has_value());
  EXPECT_EQ(sent.error(), reloco::error::invalid_state);
}

TEST(OneshotTest, RecvTimeoutTimesOut) {
  auto ends = reloco::oneshot_channel<int>();
  ASSERT_TRUE(ends.has_value());
  auto &[tx, rx] = *ends;

  auto value = rx.recv_timeout(reloco::duration::from_millis(10));
  ASSERT_FALSE(value.has_value());
  EXPECT_EQ(value.error(), reloco::error::timed_out);
}

TEST(OneshotTest, DeliversAcrossThreads) {
  auto ends = reloco::oneshot_channel<int>();
  ASSERT_TRUE(ends.has_value());
  auto tx = std::move(ends->first);
  auto rx = std::move(ends->second);

  auto worker =
      reloco::spawn([sender = std::move(tx)]() mutable noexcept { static_cast<void>(test_take(sender).send(99)); });
  ASSERT_TRUE(worker.has_value());

  auto value = rx.recv();
  ASSERT_TRUE(value.has_value());
  EXPECT_EQ(*value, 99);
  std::move(*worker).join();
}
