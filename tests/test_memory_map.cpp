// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "test_global.hpp"

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/memory_map.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/string.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <random>
#include <string>
#include <type_traits>
#include <utility>

#if RELOCO_HAS_POSIX_MMAP
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__linux__) && !defined(RELOCO_DISABLE_POSIX_FD)
static_assert(RELOCO_HAS_POSIX_MMAP, "the POSIX half of this file must not be skipped on Linux");
#endif

namespace {

using reloco::error;

// ---- A system without mmap, as a kernel would supply -----------------------------------------------------------

struct fake_state {
  int maps = 0;
  int unmaps = 0;
  std::uint64_t file_size = 0;
  std::uint64_t mapped_offset = 0;
  std::size_t mapped_length = 0;
  std::size_t unmapped_length = 0;
  std::size_t synced_length = 0;
  bool fail_map = false;
  bool fail_protect = false;
};

fake_state &fake() {
  static const test_global<fake_state> state{};
  RELOCO_UNSAFE("test code: tests run on one thread, one at a time") { return state.get(); }
}

struct fake_fd_system {
  static reloco::result<int> open(const char *, const reloco::fd_open_options &) noexcept { return 7; }
  static reloco::result<std::size_t> read(int, reloco::span<std::byte>) noexcept { return std::size_t{0}; }
  static reloco::result<std::size_t> write(int, reloco::span<const std::byte> b) noexcept { return b.size(); }
  static reloco::result<void> close(int) noexcept { return {}; }
};

// Pages of 16 bytes from the heap, so a sanitizer sees a mapping that is leaked or unmapped twice.
struct fake_map_system {
  using fd_system = fake_fd_system;

  static std::size_t page_size() noexcept { return 16; }
  static reloco::result<std::uint64_t> file_size(int) noexcept { return fake().file_size; }
  static reloco::result<std::byte *> map_anonymous(std::size_t length, reloco::map_protection p,
                                                   reloco::map_sharing s) noexcept {
    return map_file(-1, 0, length, p, s);
  }
  static reloco::result<std::byte *> map_file(int, std::uint64_t offset, std::size_t length, reloco::map_protection,
                                              reloco::map_sharing) noexcept {
    if (fake().fail_map) {
      return reloco::unexpected(error::permission_denied);
    }
    ++fake().maps;
    fake().mapped_offset = offset;
    fake().mapped_length = length;
    RELOCO_UNSAFE("test code: unmap frees the block") {
      return static_cast<std::byte *>(::operator new(length, std::align_val_t{16}));
    }
  }
  static reloco::result<void> unmap(std::byte *base, std::size_t length) noexcept {
    ++fake().unmaps;
    fake().unmapped_length = length;
    RELOCO_UNSAFE("test code: map_file allocated the block") { ::operator delete(base, std::align_val_t{16}); }
    return {};
  }
  static reloco::result<void> protect(std::byte *, std::size_t, reloco::map_protection) noexcept {
    if (fake().fail_protect) {
      return reloco::unexpected(error::permission_denied);
    }
    return {};
  }
  static reloco::result<void> sync(std::byte *base, std::size_t length, bool) noexcept {
    EXPECT_EQ(reinterpret_cast<std::uintptr_t>(base) % 16, 0U);
    fake().synced_length = length;
    return {};
  }
  static reloco::result<void> advise(std::byte *, std::size_t, reloco::map_advice) noexcept { return {}; }
};

using fake_mut = reloco::basic_memory_map_mut<fake_map_system>;
using fake_shared = reloco::basic_shared_memory_map<fake_map_system>;
using fake_shared_mut = reloco::basic_shared_memory_map_mut<fake_map_system>;

reloco::basic_c_fd<fake_fd_system> fake_file() {
  RELOCO_UNSAFE("test code: the fake system opens nothing") { return reloco::basic_c_fd<fake_fd_system>::from_raw(7); }
}

static_assert(!std::is_copy_constructible_v<fake_mut> && std::is_nothrow_move_constructible_v<fake_mut>);
static_assert(reloco::is_send_v<fake_shared_mut> && reloco::is_sync_v<fake_shared_mut>);

TEST(BasicMemoryMap, AlignsTheOffsetAndUnmapsOnce) {
  fake() = fake_state{};
  fake().file_size = 100;
  {
    auto map = fake_shared::map_file(fake_file(), 37, 20);
    ASSERT_TRUE(map);
    EXPECT_EQ(map->size(), 20U);
    EXPECT_EQ(fake().mapped_offset, 32U);
    EXPECT_EQ(fake().mapped_length, 25U);
    fake_shared moved = std::move(*map);
    EXPECT_EQ(moved.size(), 20U);
  }
  EXPECT_EQ(fake().maps, 1);
  EXPECT_EQ(fake().unmaps, 1);
  EXPECT_EQ(fake().unmapped_length, 25U);
}

TEST(BasicMemoryMap, MoveAssignmentUnmapsTheOldMapping) {
  fake() = fake_state{};
  auto a = fake_mut::anonymous(10);
  auto b = fake_mut::anonymous(20);
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  *a = std::move(*b);
  EXPECT_EQ(fake().unmaps, 1);
  EXPECT_EQ(fake().unmapped_length, 10U);
  EXPECT_EQ(a->size(), 20U);
  EXPECT_TRUE(a->unmap());
  EXPECT_TRUE(a->empty());
  EXPECT_TRUE(a->as_span().empty());
  EXPECT_TRUE(a->unmap()); // a no-op
  EXPECT_EQ(fake().unmaps, 2);
}

TEST(BasicMemoryMap, RejectsRangesOutsideTheFile) {
  fake() = fake_state{};
  fake().file_size = 100;
  const auto max = std::numeric_limits<std::size_t>::max();
  EXPECT_EQ(fake_shared::map_file(fake_file(), 90, 11).error(), error::out_of_range);
  EXPECT_EQ(fake_shared::map_file(fake_file(), 101, 0).error(), error::out_of_range);
  EXPECT_EQ(fake_shared::map_file(fake_file(), 1, max).error(), error::out_of_range); // the sum would wrap
  fake().file_size = std::numeric_limits<std::uint64_t>::max();
  EXPECT_EQ(fake_shared::map_file(fake_file()).error(), error::file_too_large);
  EXPECT_EQ(fake_mut::anonymous(max).error(), error::allocation_failed);
  EXPECT_EQ(fake().maps, 0);
}

TEST(BasicMemoryMap, EmptyMappingsMapNothing) {
  fake() = fake_state{};
  auto map = fake_shared_mut::map_file(fake_file());
  ASSERT_TRUE(map);
  EXPECT_TRUE(map->empty());
  reloco::array<std::byte, 1> one{};
  EXPECT_TRUE(map->read(0, {}));
  EXPECT_EQ(map->read(0, one.as_span()).error(), error::out_of_bounds);
  EXPECT_EQ(map->write(0, one.as_span()).error(), error::out_of_bounds);
  EXPECT_TRUE(map->flush());
  EXPECT_TRUE(map->advise(reloco::map_advice::random));
  EXPECT_EQ(fake().maps, 0);
  EXPECT_EQ(fake().unmaps, 0);
}

TEST(BasicMemoryMap, FlushCoversWholePages) {
  fake() = fake_state{};
  fake().file_size = 200;
  auto map = fake_shared_mut::map_file(fake_file(), 5, 100);
  ASSERT_TRUE(map);
  ASSERT_TRUE(map->flush(30, 10)); // bytes 35..45 of the mapping's pages
  EXPECT_EQ(fake().synced_length, 13U);
  EXPECT_EQ(map->flush(95, 6).error(), error::out_of_bounds);
}

TEST(BasicMemoryMap, FailuresNeitherLeakNorUnmapTwice) {
  fake() = fake_state{};
  fake().fail_map = true;
  EXPECT_EQ(fake_mut::anonymous(8).error(), error::permission_denied);
  EXPECT_EQ(fake().unmaps, 0);
  fake().fail_map = false;
  fake().fail_protect = true;
  {
    auto map = fake_mut::anonymous(8);
    ASSERT_TRUE(map);
    EXPECT_EQ(std::move(*map).make_read_only().error(), error::permission_denied);
    EXPECT_EQ(fake().unmaps, 1);
  }
  EXPECT_EQ(fake().unmaps, 1);
}

#if RELOCO_HAS_POSIX_MMAP

// A file that is removed when the test ends.
class temp_file {
public:
  temp_file(const char *name, reloco::string_view contents)
      : path_(::testing::TempDir() + name + std::to_string(std::random_device{}())) {
    reloco::fd_open_options options = reloco::fd_open_options::create_truncate();
    options.read = true;
    auto file = reloco::owned_c_fd::open(path(), options);
    EXPECT_TRUE(file && file->borrow().write_all(contents));
  }
  temp_file(const temp_file &) = delete;
  temp_file &operator=(const temp_file &) = delete;
  ~temp_file() {
    RELOCO_UNSAFE("test code: the path is NUL-terminated and alive for the call") { ::unlink(path_.c_str()); }
  }

  [[nodiscard]] reloco::result<reloco::owned_c_fd> open(bool write) const {
    reloco::fd_open_options options = reloco::fd_open_options::read_only();
    options.write = write;
    return reloco::owned_c_fd::open(path(), options);
  }

  [[nodiscard]] std::string contents() const {
    auto file = open(false);
    reloco::vector<char> out;
    EXPECT_TRUE(file && file->borrow().read_to_end(out));
    std::string text;
    for (const char c : out) {
      text.push_back(c);
    }
    return text;
  }

private:
  [[nodiscard]] reloco::string path() const {
    auto path = reloco::string::try_create(path_);
    EXPECT_TRUE(path);
    return std::move(*path);
  }

  std::string path_;
};

std::string text_of(reloco::span<const std::byte> bytes) {
  std::string text;
  for (const std::byte b : bytes) {
    text.push_back(static_cast<char>(b));
  }
  return text;
}

// The bytes of a string literal, without its NUL.
template <std::size_t N> reloco::span<const std::byte> bytes_of(const char (&text RELOCO_LIFETIMEBOUND)[N]) {
  return reloco::span<const char>(text).first(N - 1).as_bytes();
}

TEST(MemoryMap, AnonymousMemoryIsZeroedAndWritable) {
  auto map = reloco::memory_map_mut::anonymous(10000);
  ASSERT_TRUE(map);
  ASSERT_EQ(map->as_span().size(), 10000U);
  for (const std::byte b : std::as_const(*map).as_span()) {
    ASSERT_EQ(b, std::byte{0});
  }
  map->as_span()[9999] = std::byte{42};
  EXPECT_TRUE(map->advise(reloco::map_advice::sequential));
  auto fixed = std::move(*map).make_read_only();
  ASSERT_TRUE(fixed);
  EXPECT_EQ(fixed->as_span()[9999], std::byte{42});
  auto again = std::move(*fixed).make_mut();
  ASSERT_TRUE(again);
  again->as_span()[9999] = std::byte{43};
  EXPECT_EQ(again->as_span()[9999], std::byte{43});
  EXPECT_TRUE(again->unmap());
}

TEST(MemoryMap, ReadOnlyPagesCannotBeWritten) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  auto map = reloco::memory_map_mut::anonymous(1);
  ASSERT_TRUE(map);
  auto fixed = std::move(*map).make_read_only();
  ASSERT_TRUE(fixed);
  RELOCO_UNSAFE("test code: the write must fault") {
    EXPECT_DEATH(*const_cast<volatile std::byte *>(fixed->as_span().data()) = std::byte{1}, "");
  }
}

TEST(MemoryMap, MapsAFileAsSpans) {
  const temp_file file("reloco_memory_map_spans.bin", "hello, mapping");
  RELOCO_UNSAFE("test code: only this test uses the file, and each mapping ends before the next writes") {
    {
      auto fd = file.open(false);
      ASSERT_TRUE(fd);
      auto map = reloco::memory_map::map_file(fd->borrow());
      ASSERT_TRUE(map);
      EXPECT_TRUE(fd->close()); // the mapping does not need it
      EXPECT_EQ(text_of(map->as_span()), "hello, mapping");
      auto copy = std::move(*map).make_mut();
      ASSERT_TRUE(copy);
      copy->as_span()[0] = std::byte{'J'};
      EXPECT_EQ(text_of(copy->as_span()), "Jello, mapping");
    }
    EXPECT_EQ(file.contents(), "hello, mapping");
    {
      auto fd = file.open(true);
      ASSERT_TRUE(fd);
      auto map = reloco::memory_map_mut::map_file(fd->borrow(), 7, 7);
      ASSERT_TRUE(map);
      map->as_span()[0] = std::byte{'M'};
      EXPECT_TRUE(map->flush());
    }
    EXPECT_EQ(file.contents(), "hello, Mapping");
    {
      auto fd = file.open(false);
      ASSERT_TRUE(fd);
      auto map = reloco::memory_map_mut::map_file_copy(fd->borrow());
      ASSERT_TRUE(map);
      map->as_span()[0] = std::byte{'C'};
    }
    EXPECT_EQ(file.contents(), "hello, Mapping");
  }
}

TEST(SharedMemoryMap, SeesWritesThroughAnotherMapping) {
  const temp_file file("reloco_memory_map_shared.bin", "0123456789");
  auto fd = file.open(true);
  ASSERT_TRUE(fd);
  auto writer = reloco::shared_memory_map_mut::map_file(fd->borrow());
  auto reader = reloco::shared_memory_map::map_file(fd->borrow(), 2, 6);
  ASSERT_TRUE(writer);
  ASSERT_TRUE(reader);
  ASSERT_TRUE(writer->write(4, bytes_of("ab")));
  reloco::array<std::byte, 6> got{};
  ASSERT_TRUE(reader->read(0, got.as_span()));
  EXPECT_EQ(text_of(got.as_span()), "23ab67");
  EXPECT_EQ(reader->read(1, got.as_span()).error(), error::out_of_bounds);
  EXPECT_EQ(writer->write(9, bytes_of("xy")).error(), error::out_of_bounds);
  EXPECT_TRUE(writer->flush(4, 2));
  EXPECT_TRUE(writer->flush_async());
  EXPECT_EQ(file.contents(), "0123ab6789");
}

TEST(SharedMemoryMap, MapsFromAnOffsetPastTheFirstPage) {
  const std::size_t page = reloco::posix_map_system::page_size();
  const std::string text = std::string(page + 3, '.') + "tail";
  const temp_file file("reloco_memory_map_offset.bin", text);
  auto fd = file.open(false);
  ASSERT_TRUE(fd);
  auto map = reloco::shared_memory_map::map_file(fd->borrow(), page + 3, 4);
  ASSERT_TRUE(map);
  reloco::array<std::byte, 4> got{};
  ASSERT_TRUE(map->read(0, got.as_span()));
  EXPECT_EQ(text_of(got.as_span()), "tail");
}

TEST(SharedMemoryMap, ReportsFilesItCannotMap) {
  const temp_file file("reloco_memory_map_errors.bin", "data");
  auto fd = file.open(false);
  ASSERT_TRUE(fd);
  EXPECT_EQ(reloco::shared_memory_map_mut::map_file(fd->borrow()).error(), error::permission_denied);
  EXPECT_EQ(reloco::shared_memory_map::map_file(fd->borrow(), 0, 5).error(), error::out_of_range);

  auto null_path = reloco::string::try_create("/dev/null");
  ASSERT_TRUE(null_path);
  auto null = reloco::owned_c_fd::open(*null_path, reloco::fd_open_options::read_only());
  ASSERT_TRUE(null);
  EXPECT_EQ(reloco::shared_memory_map::map_file(null->borrow()).error(), error::unsupported_operation);
}

TEST(SharedMemoryMap, AnonymousMemoryIsSharedWithAChild) {
  auto map = reloco::shared_memory_map_mut::anonymous(3);
  ASSERT_TRUE(map);
  RELOCO_UNSAFE("test code: the child only writes to the mapping and exits") {
    const pid_t child = ::fork();
    ASSERT_GE(child, 0);
    if (child == 0) {
      ::_exit(map->write(0, bytes_of("kid")) ? 0 : 1);
    }
    int status = -1;
    ASSERT_EQ(::waitpid(child, &status, 0), child);
    ASSERT_EQ(status, 0);
  }
  reloco::array<std::byte, 3> got{};
  ASSERT_TRUE(map->read(0, got.as_span()));
  EXPECT_EQ(text_of(got.as_span()), "kid");
}

#endif // RELOCO_HAS_POSIX_MMAP

} // namespace
