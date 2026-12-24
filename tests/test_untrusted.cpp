// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/memory_map.hpp>
#include <reloco/scope.hpp>
#include <reloco/untrusted.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace app {
struct header {
  std::uint32_t magic;
  std::uint16_t length;
  std::uint16_t flags;
};
} // namespace app
RELOCO_FROM_BYTES(app::header);

namespace {

using reloco::error;
using reloco::untrusted;
using reloco::untrusted_bytes;
using reloco::untrusted_bytes_mut;

static_assert(!std::is_copy_constructible_v<untrusted<int>>);
static_assert(!std::is_convertible_v<untrusted<int>, int>);
static_assert(!std::is_constructible_v<untrusted_bytes, reloco::span<const std::byte>>);

TEST(Untrusted, GivesUpTheValueOnlyThroughACheck) {
  EXPECT_EQ(untrusted<unsigned>(7).below(8).value(), 7U);
  EXPECT_EQ(untrusted<unsigned>(8).below(8).error(), error::out_of_range);
  EXPECT_EQ(untrusted<unsigned>(0).below(0).error(), error::out_of_range);
  EXPECT_EQ(untrusted<unsigned>(8).at_most(8).value(), 8U);
  EXPECT_EQ(untrusted<unsigned>(9).at_most(8).error(), error::out_of_range);
  EXPECT_EQ(untrusted<int>(-1).within(0, 5).error(), error::out_of_range);
  EXPECT_EQ(untrusted<int>(5).within(0, 5).value(), 5);
  EXPECT_FALSE(untrusted<double>(std::numeric_limits<double>::quiet_NaN()).within(0.0, 1.0));
  EXPECT_EQ(untrusted<int>(4).validate([](const int &v) noexcept { return v % 2 == 0; }).value(), 4);
  EXPECT_EQ(untrusted<int>(5).validate([](const int &v) noexcept { return v % 2 == 0; }).error(),
            error::security_violation);
  const auto parsed = untrusted<int>(3).parse([](const int &v) noexcept -> reloco::result<bool> {
    if (v > 1) {
      return reloco::unexpected(error::invalid_argument);
    }
    return v == 1;
  });
  EXPECT_EQ(parsed.error(), error::invalid_argument);
}

TEST(Untrusted, ReadsAndWritesWithinBoundsAtAnyAlignment) {
  reloco::array<std::byte, 16> memory{};
  const untrusted_bytes_mut view(memory);
  ASSERT_TRUE(view.write(3, app::header{0xCAFE, 12, 1}));
  auto header = view.read<app::header>(3);
  ASSERT_TRUE(header);
  const auto good = std::move(*header).validate([](const app::header &h) noexcept { return h.magic == 0xCAFE; });
  ASSERT_TRUE(good);
  EXPECT_EQ(good->length, 12);

  EXPECT_TRUE(view.read<std::uint64_t>(8));
  EXPECT_EQ(view.read<std::uint64_t>(9).error(), error::out_of_bounds);
  EXPECT_EQ(view.read<std::uint8_t>(16).error(), error::out_of_bounds);
  EXPECT_EQ(view.read<std::uint8_t>(std::numeric_limits<std::size_t>::max()).error(), error::out_of_bounds);
  EXPECT_EQ(view.write(13, std::uint32_t{1}).error(), error::out_of_bounds);

  EXPECT_EQ(view.subview(8, 9).error(), error::out_of_bounds);
  EXPECT_EQ(view.subview(std::numeric_limits<std::size_t>::max(), 2).error(), error::out_of_bounds);
  const auto part = view.subview(12, 4);
  ASSERT_TRUE(part);
  EXPECT_EQ(part->size(), 4U);
  EXPECT_EQ(part->read<std::uint64_t>(0).error(), error::out_of_bounds);
  const auto rest = view.subview(16, 0);
  ASSERT_TRUE(rest);
  EXPECT_TRUE(rest->empty());
}

TEST(Untrusted, ADefaultViewIsEmpty) {
  const untrusted_bytes none;
  EXPECT_TRUE(none.empty());
  EXPECT_EQ(none.read<std::uint8_t>(0).error(), error::out_of_bounds);
  EXPECT_TRUE(none.read(0, reloco::span<std::byte>()));
}

TEST(Untrusted, TheOtherSideMayWriteMeanwhile) {
  reloco::array<std::byte, 8> memory{};
  const untrusted_bytes_mut ours(memory);
  const untrusted_bytes_mut &theirs = ours;
  std::atomic<bool> stop{false};
  const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    auto writer = threads.spawn([&theirs, &stop]() noexcept {
      for (std::uint64_t i = 0; !stop.load(); ++i) {
        (void)theirs.write(0, i);
      }
    });
    ASSERT_TRUE(writer);
    for (int i = 0; i < 20000; ++i) {
      auto length = ours.read<std::uint8_t>(0);
      ASSERT_TRUE(length);
      // The value that was checked is the value that is used, whatever is in memory by now.
      const auto checked = std::move(*length).below(100);
      EXPECT_TRUE(!checked || *checked < 100);
    }
    stop.store(true);
  });
  ASSERT_TRUE(ran);
}

#if RELOCO_HAS_POSIX_MMAP
TEST(Untrusted, FetchesFromASharedMapping) {
  const auto map = reloco::shared_memory_map_mut::anonymous(64);
  ASSERT_TRUE(map);
  ASSERT_TRUE(map->write(8, reloco::span<const std::uint32_t>({5U}).as_bytes()));
  auto value = reloco::fetch<std::uint32_t>(*map, 8);
  ASSERT_TRUE(value);
  EXPECT_EQ(std::move(*value).at_most(5).value(), 5U);
  EXPECT_EQ(reloco::fetch<std::uint32_t>(*map, map->size() - 3).error(), error::out_of_bounds);
}
#endif

} // namespace
