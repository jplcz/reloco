// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/volatile_cell.hpp>

#include <cstdint>
#include <type_traits>

static_assert(reloco::is_from_bytes_v<reloco::volatile_cell<std::uint32_t>>);
static_assert(!reloco::is_from_bytes_v<reloco::volatile_cell<bool>>);
static_assert(reloco::is_send_v<reloco::volatile_cell<std::uint32_t>>);
static_assert(!reloco::is_sync_v<reloco::volatile_cell<std::uint32_t>>);
static_assert(sizeof(reloco::volatile_cell<std::uint64_t>) == sizeof(std::uint64_t));

namespace {
struct descriptor {
  reloco::volatile_cell<std::uint32_t> status;
  reloco::volatile_cell<std::uint64_t> address;
};
} // namespace

TEST(VolatileCellTest, SetChangesTheValueThroughSharedAccess) {
  const reloco::volatile_cell<std::uint32_t> c(1);
  c.set(7);
  EXPECT_EQ(c.get(), 7u);
}

TEST(VolatileCellTest, DefaultIsZero) {
  const descriptor d{};
  EXPECT_EQ(d.status.get(), 0u);
  EXPECT_EQ(d.address.get(), 0u);
}

TEST(VolatileCellTest, CopyIsASnapshot) {
  const descriptor live{};
  live.status.set(3);
  const descriptor snapshot = live;
  live.status.set(4);
  EXPECT_EQ(snapshot.status.get(), 3u);
  EXPECT_EQ(live.status.get(), 4u);
}

TEST(VolatileCellTest, AssignmentWritesEachWord) {
  descriptor a{};
  const descriptor b{};
  b.address.set(0x1234'5678'9ABCull);
  a = b;
  EXPECT_EQ(a.address.get(), 0x1234'5678'9ABCull);
}
