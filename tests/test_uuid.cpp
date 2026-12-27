// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// uuid.hpp: reading, writing and making UUIDs.

#include <gtest/gtest.h>

#include <reloco/uuid.hpp>

#include <string>

namespace {

using reloco::error;
using reloco::uuid;

constexpr uuid esp = uuid::literal("c12a7328-f81f-11d2-ba4b-00a0c93ec93b");
static_assert(esp.version() == 1 && esp.is_standard() && !esp.is_nil());
static_assert(uuid() < esp && esp < uuid::max() && uuid() == uuid::literal("00000000-0000-0000-0000-000000000000"));
static_assert(uuid::from_guid_bytes(esp.to_guid_bytes()) == esp);

std::string text(const uuid &id) {
  const auto chars = id.to_chars();
  return {chars.begin(), chars.end()};
}

TEST(UuidTest, ReadsAndWrites) {
  EXPECT_EQ(text(esp), "c12a7328-f81f-11d2-ba4b-00a0c93ec93b");
  EXPECT_EQ(esp.bytes()[0], 0xC1);
  EXPECT_EQ(esp.bytes()[15], 0x3B);
  for (const char *same : {"c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
                           "{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}", "urn:uuid:c12a7328-f81f-11d2-ba4b-00a0c93ec93b",
                           "URN:UUID:c12a7328-f81f-11d2-ba4b-00a0c93ec93b"}) {
    const auto got = uuid::parse(reloco::string_view(same));
    ASSERT_TRUE(got) << same;
    EXPECT_EQ(*got, esp) << same;
  }
  EXPECT_EQ(reloco::from_str<uuid>("c12a7328-f81f-11d2-ba4b-00a0c93ec93b").value_or(uuid()), esp);
  EXPECT_EQ(text(uuid::max()), "ffffffff-ffff-ffff-ffff-ffffffffffff");
}

TEST(UuidTest, RefusesOtherText) {
  for (const char *bad : {"", "c12a7328-f81f-11d2-ba4b-00a0c93ec93", "c12a7328-f81f-11d2-ba4b-00a0c93ec93bb",
                          "c12a7328f81f-11d2-ba4b-00a0c93ec93b-", "c12a7328-f81f-11d2-ba4b-00a0c93ec93g",
                          "{c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "{c12a7328-f81f-11d2-ba4b-00a0c93ec93b)",
                          "urn-uuid:c12a7328-f81f-11d2-ba4b-00a0c93ec93b", "c12a7328-f81f-11d2-ba4b-00a0c93ec9 b",
                          "c12a7328_f81f_11d2_ba4b_00a0c93ec93b", "c12a7328f81f11d2ba4b00a0c93ec93b"}) {
    EXPECT_EQ(uuid::parse(reloco::string_view(bad)).error(), error::invalid_argument) << bad;
  }
}

TEST(UuidTest, Made) { // the examples of RFC 9562, appendix A
  reloco::array<std::byte, 16> random{};
  const auto v4 = uuid::literal("919108f7-52d1-4320-9bac-f847db4148a8");
  for (std::size_t i = 0; i < 16; ++i) {
    random[i] = static_cast<std::byte>(v4.bytes()[i]);
  }
  random[6] |= std::byte{0xF0}; // the bits that say version and variant do not come from here
  random[8] |= std::byte{0xC0};
  EXPECT_EQ(uuid::from_random(random), v4);

  const auto v7 = uuid::literal("017f22e2-79b0-7cc3-98c4-dc0c0c07398f");
  reloco::array<std::byte, 10> rest{};
  for (std::size_t i = 0; i < 10; ++i) {
    rest[i] = static_cast<std::byte>(v7.bytes()[6 + i]);
  }
  EXPECT_EQ(uuid::from_time(0x017F22E279B0, rest), v7);
  EXPECT_LT(uuid::from_time(0x017F22E279AF, rest), v7);

  const auto v5 = uuid::from_name(reloco::uuid_namespace::dns, "www.example.com");
  ASSERT_TRUE(v5);
  EXPECT_EQ(text(*v5), "2ed6657d-e927-568b-95e1-2665a8aea6a2");
  EXPECT_EQ(v5->version(), 5U);
}

TEST(UuidTest, GuidBytes) {
  const auto guid = esp.to_guid_bytes();
  const reloco::array<std::uint8_t, 16> gpt{0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
                                            0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
  EXPECT_EQ(guid, gpt);
}

TEST(UuidTest, Hash) {
  EXPECT_EQ(reloco::hash_one(esp), reloco::hash_one(uuid(esp.bytes())));
  EXPECT_NE(reloco::hash_one(esp), reloco::hash_one(uuid()));
}

} // namespace
