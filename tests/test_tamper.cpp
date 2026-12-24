// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <cerrno>
#include <cstdint>
#include <reloco/tamper.hpp>

#include <cstdint>

namespace {

enum class vm_state : uint8_t {
  stopped,
  running,
  suspended,
};

} // namespace

TEST(TamperTest, MaskedIntegralSupportsArithmeticAndBitwiseUpdates) {
  reloco::masked_integral<uint32_t> value = 12;
  value += 4;
  value *= 2;
  EXPECT_EQ(static_cast<uint32_t>(value), 32u);

  value ^= 0x0Fu;
  EXPECT_EQ(static_cast<uint32_t>(value), 47u);
  EXPECT_EQ(value++, 47u);
  EXPECT_EQ(static_cast<uint32_t>(value), 48u);
  EXPECT_EQ(--value, 47u);
}

TEST(TamperTest, ProtectedStateSupportsConstructionAndAssignment) {
  reloco::tamper_proof_state<vm_state> state(vm_state::stopped);
  EXPECT_EQ(state.get(), vm_state::stopped);

  state = vm_state::running;
  EXPECT_EQ(state.get(), vm_state::running);
  EXPECT_EQ(static_cast<vm_state>(state), vm_state::running);
}

TEST(TamperTest, ProtectedBooleanSupportsBitwiseAndLogicalOperations) {
  reloco::tamper_bool enabled(true);
  reloco::tamper_bool disabled(false);

  EXPECT_TRUE(static_cast<bool>(enabled & enabled));
  EXPECT_FALSE(static_cast<bool>(enabled & disabled));
  EXPECT_TRUE(static_cast<bool>(enabled | disabled));
  EXPECT_TRUE(static_cast<bool>(enabled ^ disabled));
  EXPECT_FALSE(static_cast<bool>(!enabled));

  disabled = true;
  EXPECT_TRUE(static_cast<bool>(disabled));
}

TEST(TamperCookies, AreDistinctAndStable) {
  using cookies = reloco::security::os_integer_region_cookie;
  EXPECT_NE(cookies::integer_region_cookie(), cookies::integer_region_cookie1());
  EXPECT_NE(cookies::integer_region_cookie(), cookies::integer_region_cookie2());
  EXPECT_NE(cookies::integer_region_cookie1(), cookies::integer_region_cookie2());
  EXPECT_EQ(cookies::integer_region_cookie1(), cookies::integer_region_cookie1());
}

#if RELOCO_HAS_POSIX_OS
TEST(TamperCookies, UseSystemRandomness) {
  errno = 1234;
  const std::uint64_t a = reloco::detail::mix_system_random(0);
  EXPECT_EQ(errno, 1234);
  EXPECT_NE(a, 0U);
  EXPECT_NE(a, reloco::detail::mix_system_random(0));
}
#endif
