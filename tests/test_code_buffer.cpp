// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// code_buffer.hpp: bytes with labels, and the distances to them.

#include <gtest/gtest.h>

#include <reloco/code_buffer.hpp>
#include <reloco/endian.hpp>
#include <reloco/error.hpp>
#include <reloco/random.hpp>
#include <reloco/span.hpp>
#include <reloco/split_field.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using reloco::byte_order;
using reloco::code_buffer;
using reloco::code_patch;
using reloco::error;

constexpr auto branch_distance =
    reloco::make_split_field<std::uint32_t, std::int32_t>({{8, 4, 1}, {25, 6, 5}, {7, 1, 11}, {31, 1, 12}});
constexpr code_patch to_branch = code_patch::field<branch_distance>();
constexpr code_patch rel8 = code_patch::relative<std::int8_t>(1);
constexpr code_patch rel32 = code_patch::relative<std::int32_t>(4);

std::vector<unsigned> all(const code_buffer &code) {
  std::vector<unsigned> out;
  for (const std::byte b : code.bytes()) {
    out.push_back(std::to_integer<unsigned>(b));
  }
  return out;
}
using bytes = std::vector<unsigned>;

TEST(CodeBuffer, ForwardsAndBack) {
  code_buffer code;
  const auto begin = code.try_label_here();
  const auto end = code.try_label();
  ASSERT_TRUE(begin && end);
  ASSERT_TRUE(code.try_put(std::uint8_t{0xE9})); // jmp end
  ASSERT_TRUE(code.try_put_reference(*end, rel32, std::uint32_t{0}));
  ASSERT_TRUE(code.try_put(std::uint8_t{0xEB})); // jmp begin
  ASSERT_TRUE(code.try_put_reference(*begin, rel8, std::uint8_t{0}));
  EXPECT_EQ(code.unresolved(), 1U);
  EXPECT_FALSE(code.position(*end).has_value());
  ASSERT_TRUE(code.try_bind(*end));
  EXPECT_EQ(code.unresolved(), 0U);
  EXPECT_EQ(code.position(*end), 7U);
  EXPECT_EQ(all(code), (bytes{0xE9, 2, 0, 0, 0, 0xEB, 0xF9}));
}
TEST(CodeBuffer, FieldsOfAnInstruction) {
  code_buffer code;
  const auto end = code.try_label();
  ASSERT_TRUE(end);
  ASSERT_TRUE(code.try_put_reference(*end, to_branch, 0x00000063U));
  ASSERT_TRUE(code.try_put(0x00000013U));
  ASSERT_TRUE(code.try_bind(*end));
  EXPECT_EQ(all(code), (bytes{0x63, 0x04, 0, 0, 0x13, 0, 0, 0}));
  // An instruction that does not end on 2 bytes cannot be the target.
  const auto odd = code.try_label();
  ASSERT_TRUE(odd);
  ASSERT_TRUE(code.try_put_reference(*odd, to_branch, 0x00000063U));
  ASSERT_TRUE(code.try_put(std::uint8_t{0}));
  EXPECT_EQ(code.try_bind(*odd).error(), error::invalid_argument);
}
TEST(CodeBuffer, TooFar) {
  code_buffer code;
  const auto begin = code.try_label_here();
  const auto end = code.try_label();
  ASSERT_TRUE(begin && end);
  ASSERT_TRUE(code.try_put_reference(*end, rel8, std::uint8_t{0x55}));
  ASSERT_TRUE(code.try_put_reference(*end, rel32, std::uint32_t{0}));
  const std::vector<std::byte> filler(124);
  ASSERT_TRUE(code.try_put(filler));
  EXPECT_EQ(code.try_bind(*end).error(), error::out_of_range); // 128 bytes from the end of the first
  EXPECT_EQ(all(code).at(0), 0x55U);
  EXPECT_EQ(code.unresolved(), 2U);
  const std::size_t before = code.size();
  EXPECT_EQ(code.try_put_reference(*begin, rel8, std::uint8_t{0}).error(), error::out_of_range);
  EXPECT_EQ(code.size(), before);
}
TEST(CodeBuffer, OrderAndAlignment) {
  code_buffer code;
  ASSERT_TRUE(code.try_put(std::uint16_t{0x1234}, byte_order::big));
  ASSERT_TRUE(code.try_put(std::int16_t{-2}));
  const std::vector<std::byte> nop{std::byte{0xAA}, std::byte{0xBB}};
  ASSERT_TRUE(code.try_align(8, nop));
  EXPECT_EQ(all(code), (bytes{0x12, 0x34, 0xFE, 0xFF, 0xAA, 0xBB, 0xAA, 0xBB}));
  ASSERT_TRUE(code.try_align(8, nop));
  EXPECT_EQ(code.size(), 8U);
  ASSERT_TRUE(code.try_put(std::uint8_t{1}));
  EXPECT_EQ(code.try_align(4, nop).error(), error::invalid_argument);
  const std::vector<std::byte> one{std::byte{7}};
  code.overwrite(0, one);
  EXPECT_EQ(all(code).at(0), 7U);
  constexpr code_patch big = code_patch::relative<std::int16_t>(0, byte_order::big);
  code.clear();
  const auto l = code.try_label();
  ASSERT_TRUE(l);
  ASSERT_TRUE(code.try_put_reference(*l, big, std::uint16_t{0}));
  ASSERT_TRUE(code.try_bind(*l));
  EXPECT_EQ(all(code), (bytes{0, 2}));
}
TEST(CodeBuffer, ManyLabels) {
  struct expected_reference {
    std::size_t at;
    std::size_t to;
  };
  reloco::xoshiro256ss random(5);
  code_buffer code;
  std::vector<code_buffer::label> labels;
  for (int i = 0; i < 50; ++i) {
    const auto l = code.try_label();
    ASSERT_TRUE(l);
    labels.push_back(*l);
  }
  std::vector<expected_reference> references;
  for (int i = 0; i < 5000; ++i) {
    const auto n = static_cast<std::size_t>(reloco::uniform_below(random, labels.size()));
    if (reloco::uniform_below(random, 20) == 0 && !code.position(labels.at(n)).has_value()) {
      ASSERT_TRUE(code.try_bind(labels.at(n)));
    }
    references.push_back({code.size(), n});
    ASSERT_TRUE(code.try_put_reference(labels.at(n), rel32, std::uint32_t{0}));
  }
  for (const auto l : labels) {
    if (!code.position(l).has_value()) {
      ASSERT_TRUE(code.try_bind(l));
    }
  }
  EXPECT_EQ(code.unresolved(), 0U);
  const std::vector<unsigned> out = all(code);
  for (const expected_reference &r : references) {
    const std::uint32_t there =
        out.at(r.at) | out.at(r.at + 1) << 8U | out.at(r.at + 2) << 16U | out.at(r.at + 3) << 24U;
    ASSERT_EQ(static_cast<std::int64_t>(r.at) + 4 + static_cast<std::int32_t>(there),
              static_cast<std::int64_t>(*code.position(labels.at(r.to))));
  }
}

} // namespace
