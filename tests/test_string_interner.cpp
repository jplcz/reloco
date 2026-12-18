// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <cstdint>
#include <gtest/gtest.h>
#include <reloco/string_interner.hpp>

#include <string>
#include <utility>

namespace {

reloco::string_interner::symbol intern(reloco::string_interner &in, reloco::string_view text) {
  const auto r = in.try_intern(text);
  EXPECT_TRUE(r.has_value());
  return r.has_value() ? *r : reloco::string_interner::symbol{};
}

} // namespace

TEST(StringInternerTest, EqualStringsShareOneSymbol) {
  reloco::string_interner in;
  EXPECT_TRUE(in.empty());
  const auto a = intern(in, "cpu.load");
  const auto b = intern(in, "mem.free");
  std::string copy = "cpu.load"; // different storage, same text
  const auto c = intern(in, reloco::string_view(copy));
  EXPECT_EQ(a, c);
  EXPECT_NE(a, b);
  EXPECT_EQ(0u, a.index);
  EXPECT_EQ(1u, b.index);
  EXPECT_EQ(2u, in.size());
  EXPECT_EQ(reloco::string_view("cpu.load"), in.resolve(a));
  EXPECT_EQ(reloco::string_view("mem.free"), in.resolve(b));
}

TEST(StringInternerTest, StoresItsOwnCopy) {
  reloco::string_interner in;
  std::string text = "temporary";
  const auto s = intern(in, reloco::string_view(text));
  text.assign("overwritten");
  EXPECT_EQ(reloco::string_view("temporary"), in.resolve(s));
}

TEST(StringInternerTest, FindDoesNotIntern) {
  reloco::string_interner in;
  EXPECT_FALSE(in.find("x").has_value());
  EXPECT_EQ(0u, in.size());
  const auto x = intern(in, "x");
  const auto found = in.find("x");
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(x, *found);
  EXPECT_TRUE(in.contains(x));
  EXPECT_FALSE(in.contains(reloco::string_interner::symbol{7}));
}

TEST(StringInternerTest, EmptyStringIsASymbolToo) {
  reloco::string_interner in;
  const auto e = intern(in, "");
  EXPECT_EQ(e, intern(in, reloco::string_view()));
  EXPECT_TRUE(in.resolve(e).empty());
  EXPECT_EQ(1u, in.size());
}

TEST(StringInternerTest, ViewsStayValidAcrossGrowthAndMoves) {
  reloco::string_interner in(reloco::default_allocator(), 256);
  const auto first = intern(in, "the-first-string");
  // The address as an integer (Rust: `as_ptr() as usize`), which borrows nothing: the text never moves.
  std::uintptr_t first_address = 0;
  {
    const reloco::string_view text = in.resolve(first);
    first_address = reinterpret_cast<std::uintptr_t>(text.data());
  }
  for (int i = 0; i < 2000; ++i)
    (void)intern(in, reloco::string_view(std::to_string(i).c_str()));
  EXPECT_EQ(2001u, in.size());
  EXPECT_GT(in.text_bytes_reserved(), 256u);
  reloco::string_interner moved = std::move(in);
  EXPECT_EQ(reinterpret_cast<std::uintptr_t>(moved.resolve(first).data()), first_address); // same address
  EXPECT_EQ(reloco::string_view("the-first-string"), moved.resolve(first));
  const auto found = moved.find("1999");
  ASSERT_TRUE(found.has_value());
  EXPECT_EQ(reloco::string_view("1999"), moved.resolve(*found));
}

TEST(StringInternerTest, ClearForgetsEverything) {
  reloco::string_interner in;
  (void)intern(in, "a");
  (void)intern(in, "b");
  in.clear();
  EXPECT_TRUE(in.empty());
  EXPECT_FALSE(in.find("a").has_value());
  EXPECT_EQ(0u, in.text_bytes_reserved());
  EXPECT_EQ(0u, intern(in, "b").index);
}

TEST(StringInternerTest, SymbolsHash) {
  std::hash<reloco::string_interner::symbol> h;
  EXPECT_EQ(h(reloco::string_interner::symbol{3}), h(reloco::string_interner::symbol{3}));
}
