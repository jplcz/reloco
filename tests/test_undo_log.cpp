// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// undo_log.hpp: changes that are undone, or kept.

#include <gtest/gtest.h>

#include <reloco/undo_log.hpp>

#include <cstddef>
#include <vector>

namespace {

TEST(UndoLog, SnapshotsInEachOther) {
  reloco::undo_vector<int> v;
  ASSERT_TRUE(v.try_push_back(1));
  const auto outer = v.snapshot();
  ASSERT_TRUE(v.try_set(0, 2));
  const auto inner = v.snapshot();
  ASSERT_TRUE(v.try_push_back(5));
  ASSERT_TRUE(v.try_set(0, 3));
  ASSERT_TRUE(v.try_set(1, 6));
  v.roll_back(inner);
  EXPECT_EQ(v.size(), 1U);
  EXPECT_EQ(v[0], 2);
  const auto kept = v.snapshot();
  ASSERT_TRUE(v.try_push_back(7));
  v.commit(kept);
  EXPECT_EQ(v.size(), 2U);
  v.roll_back(outer); // also what was kept inside of it
  EXPECT_EQ(v.size(), 1U);
  EXPECT_EQ(v[0], 1);
}
TEST(UndoLog, RecordsOnlyForSnapshots) {
  reloco::undo_log<int> log;
  EXPECT_FALSE(log.recording());
  ASSERT_TRUE(log.try_record(1));
  EXPECT_EQ(log.size(), 0U);
  const auto s = log.snapshot();
  ASSERT_TRUE(log.try_record(2));
  ASSERT_TRUE(log.try_record(3));
  std::vector<int> undone;
  log.roll_back(s, [&undone](const int &c) noexcept { undone.push_back(c); });
  EXPECT_EQ(undone, (std::vector<int>{3, 2}));
  const auto again = log.snapshot();
  ASSERT_TRUE(log.try_record(4));
  log.commit(again);
  EXPECT_EQ(log.size(), 0U);
}

} // namespace
