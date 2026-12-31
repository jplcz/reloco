// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/pem.hpp>
#include <reloco/property.hpp>

#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::pem_reader;
using reloco::span;
using reloco::string_view;

TEST(Pem, SeveralBlocksWithTextBetween) {
  pem_reader in("subject=a\n-----BEGIN A-----\r\naGVs\r\nbG8=\r\n-----END A-----\r\n\n"
                "-----BEGIN PUBLIC KEY-----\n-----END PUBLIC KEY-----");
  array<std::byte, 16> room{};
  const auto a = in.next();
  ASSERT_TRUE(a && a->has_value());
  EXPECT_TRUE((*a)->label == "A");
  const auto bytes = (*a)->decode(room.as_span());
  ASSERT_TRUE(bytes);
  EXPECT_TRUE(string_view::from_bytes(*bytes) == "hello");
  EXPECT_EQ((*a)->decode(room.as_span().first(4)).error(), error::capacity_exceeded);
  const auto b = in.next();
  ASSERT_TRUE(b && b->has_value());
  EXPECT_TRUE((*b)->label == "PUBLIC KEY");
  EXPECT_EQ((*b)->decode(room.as_span()).value().size(), 0U);
  EXPECT_FALSE(in.next().value().has_value());
  EXPECT_FALSE(in.next().value().has_value());
}

TEST(Pem, BadOnes) {
  for (const string_view text :
       {"-----BEGIN A", "-----BEGIN A\n-----", "-----BEGIN A-----\n", "-----BEGIN A-----\n-----END B-----",
        "-----BEGIN A-----\n-----END AB-----", "-----BEGIN A-----\n-----END A"}) {
    EXPECT_EQ(pem_reader(text).next().error(), error::bad_message);
  }
  array<std::byte, 100> room{};
  const string_view line = "QUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUE=";
  ASSERT_EQ(line.size(), 64U);
  const reloco::pem_block good{"A", line};
  EXPECT_EQ(good.decode(room.as_span()).value().size(), 47U);
  const string_view more = "QUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUE=\nQUFB";
  for (const string_view body :
       {string_view("QUF"), string_view("QQ==QQ=="), string_view("Proc-Type: 4,ENCRYPTED"), more}) {
    EXPECT_EQ((reloco::pem_block{"A", body}).decode(room.as_span()).error(), error::invalid_argument);
  }
}

TEST(Pem, WhatIsWrittenIsRead) {
  array<std::uint64_t, 1024> choices{};
  const auto r = reloco::property::check(choices, [](reloco::property::source &any) noexcept {
    std::vector<std::byte> bytes(static_cast<std::size_t>(any.up_to(300)));
    any.fill(span<std::byte>(bytes));
    std::vector<char> text(reloco::pem_size("X Y", bytes.size()));
    const auto n = reloco::pem_write("X Y", span<const std::byte>(bytes), span<char>(text));
    if (!n || *n != text.size() ||
        reloco::pem_write("X Y", span<const std::byte>(bytes), span<char>(text).first(text.size() - 1U))) {
      return false;
    }
    const auto block = pem_reader(string_view(text.data(), text.size())).next();
    std::vector<std::byte> room(bytes.size());
    const auto back = (*block)->decode(span<std::byte>(room));
    return back && back->equals(span<const std::byte>(bytes));
  });
  EXPECT_TRUE(r) << r.seed;
}

} // namespace
