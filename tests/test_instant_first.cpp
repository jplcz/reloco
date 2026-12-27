// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// instant.hpp has to come first here: which clock it takes must not depend on what was included before it.
#include <reloco/instant.hpp>

#include <gtest/gtest.h>

#if defined(__linux__) && !defined(RELOCO_MUTEX_NO_MONOTONIC_CLOCK) && !defined(RELOCO_TIME_BACKEND_CUSTOM)
static_assert(RELOCO_DETAIL_INSTANT_CLOCKID == CLOCK_MONOTONIC);

TEST(InstantIncludedFirst, IsMonotonic) {
  timespec t{};
  RELOCO_UNSAFE("t is a live local that the call fills") { ASSERT_EQ(clock_gettime(CLOCK_MONOTONIC, &t), 0); }
  const auto now = reloco::instant::now().abs_diff(reloco::instant());
  EXPECT_LE(now.as_secs() - static_cast<std::uint64_t>(t.tv_sec), 60U);
}
#endif
