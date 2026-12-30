// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/c_file.hpp>
#include <reloco/fmt.hpp>
#include <reloco/string.hpp>
#include <reloco/vector.hpp>

#include <cstdio>
#include <random>
#include <string>
#include <utility>

#if RELOCO_HAS_STDIO

namespace {

using reloco::c_file;
using reloco::c_file_mode;
using reloco::owned_c_file;

// Everything in the stream, read from the start.
std::string contents(c_file file) {
  std::string out;
  file.rewind();
  reloco::array<std::byte, 16> chunk{};
  for (;;) {
    const auto got = file.read(chunk.as_span());
    if (!got) {
      ADD_FAILURE() << "read failed";
      break;
    }
    for (const std::byte b : chunk.as_span().first(*got)) {
      out.push_back(static_cast<char>(b));
    }
    if (*got < chunk.size()) {
      break;
    }
  }
  return out;
}

TEST(CFile, WritesTextBytesAndCharacters) {
  auto tmp = owned_c_file::temporary();
  ASSERT_TRUE(tmp);
  const c_file file = tmp->borrow();

  ASSERT_TRUE(file.write("hello"));
  ASSERT_TRUE(file.put(' '));
  const reloco::array<std::byte, 2> raw{std::byte{'o'}, std::byte{'k'}};
  ASSERT_TRUE(file.write(raw.as_span()));
  ASSERT_TRUE(file.flush());

  EXPECT_EQ(contents(file), "hello ok");
}

TEST(CFile, ReadsPastTheEndAsAShortRead) {
  auto tmp = owned_c_file::temporary();
  ASSERT_TRUE(tmp);
  ASSERT_TRUE(tmp->borrow().write("abc"));
  tmp->borrow().rewind();
  reloco::array<std::byte, 8> buffer{};
  const auto got = tmp->borrow().read(buffer.as_span());
  ASSERT_TRUE(got);
  EXPECT_EQ(*got, 3U);
}

TEST(CFile, ReadsToTheEndAppendingAcrossGrowth) {
  auto tmp = owned_c_file::temporary();
  ASSERT_TRUE(tmp);
  reloco::string text;
  for (int i = 0; i < 3000; ++i) {
    ASSERT_TRUE(text.try_append("0123456789"));
  }
  ASSERT_TRUE(tmp->borrow().write(text.view()));
  tmp->borrow().rewind();
  reloco::vector<char> out;
  const reloco::string_view kept = "kept:";
  ASSERT_TRUE(out.try_append(reloco::span<const char>(kept)));
  const auto got = tmp->borrow().read_to_end(out);
  ASSERT_TRUE(got);
  EXPECT_EQ(*got, 30000U);
  ASSERT_EQ(out.size(), 30005U);
  EXPECT_EQ(reloco::string_view(reloco::span<const char>(out)).substr(0, 5), "kept:");
  EXPECT_EQ(reloco::string_view(reloco::span<const char>(out)).substr(5), text.view());
}

TEST(CFile, SinkWritesToTheStream) {
  auto tmp = owned_c_file::temporary();
  ASSERT_TRUE(tmp);
  const reloco::sink out = tmp->borrow().as_sink();
  out.write("via ");
  out.put('a');
  out.write(" sink");

  EXPECT_EQ(contents(tmp->borrow()), "via a sink");
}

TEST(CFile, StandardStreamsAreOpen) {
  EXPECT_NE(c_file::out().as_raw(), nullptr);
  EXPECT_NE(c_file::err().as_raw(), nullptr);
  EXPECT_TRUE(c_file::out().flush());
}

TEST(OwnedCFile, OpensWritesAndReopensAPath) {
  const std::string name =
      ::testing::TempDir() + "reloco_c_file_test" + std::to_string(std::random_device{}()) + ".bin";
  auto path = reloco::string::try_create(name);
  ASSERT_TRUE(path);
  {
    auto file = owned_c_file::open(*path, c_file_mode::write);
    ASSERT_TRUE(file);
    ASSERT_TRUE(file->borrow().write("persisted"));
    EXPECT_TRUE(file->close());
    EXPECT_FALSE(*file);
    EXPECT_TRUE(file->close()); // closing twice is a no-op
  }
  {
    auto file = owned_c_file::open(*path, c_file_mode::read);
    ASSERT_TRUE(file);
    EXPECT_EQ(contents(file->borrow()), "persisted");
  }
  RELOCO_UNSAFE("test code: the path string is NUL-terminated and alive for the call") {
    std::remove(path->unsafe_c_str());
  }
}

TEST(OwnedCFile, ReportsAMissingFile) {
  const std::string name = ::testing::TempDir() + "reloco_c_file_missing/none.bin";
  auto path = reloco::string::try_create(name);
  ASSERT_TRUE(path);
  const auto file = owned_c_file::open(*path, c_file_mode::read);
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error(), reloco::error::not_found);
}

TEST(OwnedCFile, RejectsAPathWithANul) {
  const std::string name("a\0b", 3);
  auto path = reloco::string::try_create(name);
  ASSERT_TRUE(path);
  const auto file = owned_c_file::open(*path, c_file_mode::read);
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error(), reloco::error::invalid_argument);
}

TEST(OwnedCFile, MovesOwnership) {
  auto tmp = owned_c_file::temporary();
  ASSERT_TRUE(tmp);
  owned_c_file first = test_moved(tmp);
  EXPECT_FALSE(*tmp);
  EXPECT_TRUE(first);
  owned_c_file second = std::move(first);
  ASSERT_TRUE(second.borrow().write("moved"));
  EXPECT_EQ(contents(second.borrow()), "moved");
}

TEST(OwnedCFile, FromRawTakesOwnership) {
  std::FILE *raw = nullptr;
  RELOCO_UNSAFE("test code: tmpfile returns a stream the caller owns, or null") { raw = std::tmpfile(); }
  ASSERT_NE(raw, nullptr);
  RELOCO_UNSAFE("test code: raw is open, and only the owned_c_file closes it") {
    const owned_c_file owned = owned_c_file::from_raw(raw);
    EXPECT_TRUE(owned.borrow().write("adopted"));
    EXPECT_EQ(contents(owned.borrow()), "adopted");
  }
}

} // namespace

#endif // RELOCO_HAS_STDIO
