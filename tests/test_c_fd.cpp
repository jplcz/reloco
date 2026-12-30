// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_cell.hpp"
#include "test_global.hpp"

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/c_fd.hpp>
#include <reloco/fmt.hpp>
#include <reloco/string.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <random>
#include <string>
#include <utility>

namespace {

using reloco::fd_open_options;

// ---- A system without errno, as a kernel would supply ---------------------------------------------------------

// What the fake system saw; one test at a time uses it.
struct fake_state {
  int opened = 0;
  int closed = 0;
  int interrupts_left = 0;
  std::string written;
};

fake_state &fake() {
  static const test_global<fake_state> state{};
  RELOCO_UNSAFE("test code: tests run on one thread, one at a time") { return state.get(); }
}

struct fake_fd_system {
  static constexpr int standard_output = 1;

  static reloco::result<int> open(const char *, const fd_open_options &) noexcept {
    ++fake().opened;
    return 7;
  }
  static reloco::result<std::size_t> read(int, reloco::span<std::byte>) noexcept { return std::size_t{0}; }
  static reloco::result<std::size_t> write(int, reloco::span<const std::byte> bytes) noexcept {
    if (fake().interrupts_left > 0) {
      --fake().interrupts_left;
      return reloco::unexpected(reloco::error::interrupted);
    }
    // Takes at most 3 bytes a call, so write_all has to loop.
    const auto taken = bytes.first(bytes.size() < 3 ? bytes.size() : 3);
    for (const std::byte b : taken) {
      fake().written.push_back(static_cast<char>(b));
    }
    return taken.size();
  }
  static reloco::result<void> close(int) noexcept {
    ++fake().closed;
    return {};
  }
};

using fake_owned = reloco::basic_owned_c_fd<fake_fd_system>;
using fake_fd = reloco::basic_c_fd<fake_fd_system>;

TEST(BasicCFd, UsesTheSystemTraits) {
  fake() = fake_state{};
  fake().interrupts_left = 2;
  {
    auto path = reloco::string::try_create("/dev/thing");
    ASSERT_TRUE(path);
    auto file = fake_owned::open(*path, fd_open_options::create_truncate());
    ASSERT_TRUE(file);
    EXPECT_EQ(file->borrow().as_raw(), 7);
    ASSERT_TRUE(file->borrow().write_all("hello, kernel"));
    file->borrow().as_sink().write("!");
  }
  EXPECT_EQ(fake().opened, 1);
  EXPECT_EQ(fake().closed, 1);
  EXPECT_EQ(fake().written, "hello, kernel!");
  EXPECT_EQ(fake_fd::out().as_raw(), 1);
}

TEST(BasicCFd, MovingHandsOverTheClose) {
  fake() = fake_state{};
  {
    auto path = reloco::string::try_create("x");
    ASSERT_TRUE(path);
    auto file = fake_owned::open(*path, fd_open_options::read_only());
    ASSERT_TRUE(file);
    fake_owned moved = test_moved(file);
    EXPECT_FALSE(*file);
    EXPECT_TRUE(moved);
    EXPECT_TRUE(moved.close());
    EXPECT_FALSE(moved);
    EXPECT_TRUE(moved.close()); // closing twice is a no-op
  }
  EXPECT_EQ(fake().closed, 1);
}

TEST(BasicCFd, RejectsBadOptionsAndPaths) {
  fake() = fake_state{};
  auto path = reloco::string::try_create("x");
  ASSERT_TRUE(path);
  fd_open_options none;
  EXPECT_EQ(fake_owned::open(*path, none).error(), reloco::error::invalid_argument);
  fd_open_options truncate_read = fd_open_options::read_only();
  truncate_read.truncate = true;
  EXPECT_EQ(fake_owned::open(*path, truncate_read).error(), reloco::error::invalid_argument);
  fd_open_options truncate_append;
  truncate_append.append = true;
  truncate_append.truncate = true;
  EXPECT_EQ(fake_owned::open(*path, truncate_append).error(), reloco::error::invalid_argument);

  const std::string with_nul("a\0b", 3);
  auto nul_path = reloco::string::try_create(with_nul);
  ASSERT_TRUE(nul_path);
  EXPECT_EQ(fake_owned::open(*nul_path, fd_open_options::read_only()).error(), reloco::error::invalid_argument);
  EXPECT_EQ(fake().opened, 0);
}

#if RELOCO_HAS_POSIX_FD

// Everything left in the descriptor.
std::string read_all(reloco::c_fd fd) {
  std::string out;
  reloco::array<std::byte, 16> chunk{};
  for (;;) {
    const auto got = fd.read(chunk.as_span());
    if (!got) {
      ADD_FAILURE() << "read failed";
      break;
    }
    if (*got == 0) {
      break;
    }
    for (const std::byte b : chunk.as_span().first(*got)) {
      out.push_back(static_cast<char>(b));
    }
  }
  return out;
}

TEST(CFd, WritesAndReadsAFile) {
  const std::string name = ::testing::TempDir() + "reloco_c_fd_test" + std::to_string(std::random_device{}()) + ".bin";
  auto path = reloco::string::try_create(name);
  ASSERT_TRUE(path);
  {
    auto file = reloco::owned_c_fd::open(*path, fd_open_options::create_truncate());
    ASSERT_TRUE(file);
    ASSERT_TRUE(file->borrow().write_all("written "));
    const reloco::sink out = file->borrow().as_sink();
    out.write("through a sink");
    EXPECT_TRUE(file->close());
  }
  {
    auto file = reloco::owned_c_fd::open(*path, fd_open_options::read_only());
    ASSERT_TRUE(file);
    EXPECT_EQ(read_all(file->borrow()), "written through a sink");
  }
  fd_open_options fresh = fd_open_options::create_truncate();
  fresh.create_new = true;
  EXPECT_FALSE(reloco::owned_c_fd::open(*path, fresh)); // it exists
  RELOCO_UNSAFE("test code: the path is NUL-terminated and alive for the call") { ::unlink(path->unsafe_c_str()); }
}

TEST(CFd, ReadsAndWritesAtOffsets) {
  const std::string name =
      ::testing::TempDir() + "reloco_c_fd_offsets" + std::to_string(std::random_device{}()) + ".bin";
  auto path = reloco::string::try_create(name);
  ASSERT_TRUE(path);
  fd_open_options options = fd_open_options::create_truncate();
  options.read = true;
  auto file = reloco::owned_c_fd::open(*path, options);
  ASSERT_TRUE(file);
  const reloco::c_fd fd = file->borrow();
  ASSERT_TRUE(fd.write_all("0123456789"));

  const reloco::string_view ab = "ab";
  ASSERT_TRUE(fd.write_all_at(3, reloco::span<const char>(ab).as_bytes()));
  reloco::array<std::byte, 4> four{};
  ASSERT_TRUE(fd.read_exact_at(2, four.as_span()));
  EXPECT_EQ(four[1], std::byte{'a'});
  EXPECT_EQ(four[3], std::byte{'5'});
  EXPECT_EQ(fd.read_exact_at(8, four.as_span()).error(), reloco::error::out_of_range);
  EXPECT_EQ(fd.read_at(~std::uint64_t{0}, four.as_span()).error(), reloco::error::out_of_range);

  EXPECT_EQ(fd.seek(reloco::seek_from::current(0)), std::uint64_t{10}); // the calls above did not move it
  EXPECT_EQ(fd.seek(reloco::seek_from::end(-2)), std::uint64_t{8});
  auto copy = fd.try_clone();
  ASSERT_TRUE(copy);
  EXPECT_GE(copy->borrow().as_raw(), 3);
  EXPECT_EQ(read_all(copy->borrow()), "89"); // the position is shared
  EXPECT_EQ(fd.seek(reloco::seek_from::start(-1)).error(), reloco::error::invalid_argument);

  ASSERT_TRUE(fd.set_size(4));
  EXPECT_TRUE(fd.sync_data());
  EXPECT_TRUE(fd.sync_all());
  const auto info = fd.metadata();
  ASSERT_TRUE(info);
  EXPECT_EQ(info->size, 4U);
  EXPECT_EQ(info->kind, reloco::file_kind::regular);
  EXPECT_EQ(info->links, 1U);
  EXPECT_GT(info->modified_seconds, 0);
  RELOCO_UNSAFE("test code: the path is NUL-terminated and alive for the call") { ::unlink(path->unsafe_c_str()); }
}

TEST(CFd, ReportsAMissingFile) {
  const std::string name = ::testing::TempDir() + "reloco_c_fd_missing/none.bin";
  auto path = reloco::string::try_create(name);
  ASSERT_TRUE(path);
  const auto file = reloco::owned_c_fd::open(*path, fd_open_options::read_only());
  ASSERT_FALSE(file);
  EXPECT_EQ(file.error(), reloco::error::not_found);
}

TEST(CFd, AdoptsAPipe) {
  reloco::array<int, 2> ends{};
  RELOCO_UNSAFE("test code: pipe fills the two descriptors of ends") { ASSERT_EQ(::pipe(ends.data()), 0); }
  RELOCO_UNSAFE("test code: pipe returned two open descriptors, each owned by one owned_c_fd only") {
    auto reader = reloco::owned_c_fd::from_raw(ends.unsafe_at(0));
    {
      const auto writer = reloco::owned_c_fd::from_raw(ends.unsafe_at(1));
      ASSERT_TRUE(writer.borrow().write_all("piped"));
    } // closes the write end, so the reader sees the end of the file
    EXPECT_EQ(read_all(reader.borrow()), "piped");
  }
}

TEST(CFd, ReadsAPipeToTheEnd) {
  reloco::array<int, 2> ends{};
  RELOCO_UNSAFE("test code: pipe fills the two descriptors of ends") { ASSERT_EQ(::pipe(ends.data()), 0); }
  RELOCO_UNSAFE("test code: pipe returned two open descriptors, each owned by one owned_c_fd only") {
    auto reader = reloco::owned_c_fd::from_raw(ends.unsafe_at(0));
    {
      const auto writer = reloco::owned_c_fd::from_raw(ends.unsafe_at(1));
      ASSERT_TRUE(writer.borrow().write_all("piped"));
    }
    reloco::vector<char> out;
    const auto got = reader.borrow().read_to_end(out);
    ASSERT_TRUE(got);
    EXPECT_EQ(*got, 5U);
    EXPECT_EQ(reloco::string_view(reloco::span<const char>(out)), "piped");
  }
}

TEST(CFd, StandardDescriptors) {
  EXPECT_EQ(reloco::c_fd::in().as_raw(), 0);
  EXPECT_EQ(reloco::c_fd::out().as_raw(), 1);
  EXPECT_EQ(reloco::c_fd::err().as_raw(), 2);
}

#endif // RELOCO_HAS_POSIX_FD

} // namespace
