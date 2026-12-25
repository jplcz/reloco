// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/posix/entropy.hpp>
#include <reloco/posix/file_lock.hpp>
#include <reloco/posix/filesystem.hpp>
#include <reloco/posix/locked_memory.hpp>
#include <reloco/posix/pipe.hpp>
#include <reloco/posix/shared_memory.hpp>
#include <reloco/posix/terminal.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <set>
#include <string>
#include <utility>

#if defined(__linux__) && !defined(RELOCO_DISABLE_POSIX_FD)
static_assert(RELOCO_HAS_POSIX_OS && RELOCO_HAS_SEALED_MEMORY, "this file must not be skipped on Linux");
#endif

#if RELOCO_HAS_POSIX_OS

namespace {

using namespace reloco::posix;
using reloco::error;
using reloco::fd_open_options;

// The value of a result that must have one.
template <typename T> T must(reloco::result<T> r) {
  EXPECT_TRUE(r);
  return std::move(*r);
}

reloco::string str(const std::string &text) { return must(reloco::string::try_create(text)); }

template <std::size_t N> reloco::span<const std::byte> bytes_of(const char (&text RELOCO_LIFETIMEBOUND)[N]) {
  return reloco::span<const char>(text).first(N - 1).as_bytes();
}

std::string text_of(reloco::span<const std::byte> bytes) {
  std::string text;
  for (const std::byte b : bytes) {
    text.push_back(static_cast<char>(b));
  }
  return text;
}

// An empty directory of its own for each test, open; the test empties it again.
class RELOCO_OWNER PosixFiles : public ::testing::Test {
protected:
  void SetUp() override {
    path_ = ::testing::TempDir() + "reloco_posix_" + std::to_string(::getpid());
    ASSERT_TRUE(create_directory(str(path_)));
    auto dir = open_directory(str(path_));
    ASSERT_TRUE(dir);
    dir_ = std::move(*dir);
  }
  void TearDown() override { EXPECT_TRUE(remove_directory(str(path_))); }

  [[nodiscard]] reloco::c_fd dir() const RELOCO_LIFETIMEBOUND { return dir_->borrow(); }
  [[nodiscard]] reloco::result<reloco::owned_c_fd> create(const std::string &name) const {
    fd_open_options options = fd_open_options::create_truncate();
    options.read = true;
    return open_at(dir(), str(name), options);
  }

  std::string path_;
  reloco::optional<reloco::owned_c_fd> dir_;
};

TEST_F(PosixFiles, ListsRenamesAndRemoves) {
  ASSERT_TRUE(create("a"));
  ASSERT_TRUE(create("b"));
  ASSERT_TRUE(create_directory_at(dir(), str("sub")));
  EXPECT_EQ(create_directory_at(dir(), str("sub")).error(), error::already_exists);
  ASSERT_TRUE(rename_at(dir(), str("b"), dir(), str("c")));

  std::set<std::string> names;
  auto listing = directory::open(str(path_));
  ASSERT_TRUE(listing);
  for (;;) {
    const auto entry = listing->next();
    ASSERT_TRUE(entry);
    if (!*entry) {
      break;
    }
    const auto info = symlink_metadata_at(dir(), str(std::string((*entry)->name())));
    ASSERT_TRUE(info);
    EXPECT_EQ(info->inode, (*entry)->inode());
    EXPECT_TRUE((*entry)->kind() == info->kind || (*entry)->kind() == reloco::file_kind::unknown);
    names.insert(std::string((*entry)->name()));
  }
  EXPECT_EQ(names, (std::set<std::string>{"a", "c", "sub"}));

  EXPECT_EQ(remove_directory(str(path_)).error(), error::directory_not_empty);
  EXPECT_TRUE(remove_file_at(dir(), str("a")));
  EXPECT_TRUE(remove_file(str(path_ + "/c")));
  EXPECT_TRUE(remove_directory_at(dir(), str("sub")));
  EXPECT_EQ(metadata_at(dir(), str("a")).error(), error::not_found);
}

TEST_F(PosixFiles, RejectsBadPaths) {
  EXPECT_EQ(metadata(str("")).error(), error::invalid_argument);
  EXPECT_EQ(remove_file_at(dir(), str(std::string("a\0b", 3))).error(), error::invalid_argument);
  ASSERT_TRUE(create("file"));
  EXPECT_EQ(directory::open_at(dir(), str("file")).error(), error::not_a_directory);
  EXPECT_TRUE(remove_file_at(dir(), str("file")));
}

TEST_F(PosixFiles, LocksExcludeOtherOpenFiles) {
  auto one = create("lock");
  auto two = open_at(dir(), str("lock"), fd_open_options::read_only());
  ASSERT_TRUE(one);
  ASSERT_TRUE(two);
  {
    auto held = file_lock::exclusive(*one);
    ASSERT_TRUE(held);
    EXPECT_TRUE(held->file().write_all("x"));
    EXPECT_EQ(file_lock::try_shared(*two).error(), error::try_again);
    const file_lock moved = std::move(*held);
    EXPECT_EQ(file_lock::try_exclusive(*two).error(), error::try_again);
  }
  {
    auto first = file_lock::shared(*one);
    auto second = file_lock::try_shared(*two);
    EXPECT_TRUE(first);
    EXPECT_TRUE(second);
  }
  EXPECT_TRUE(file_lock::try_exclusive(*two));
  EXPECT_TRUE(remove_file_at(dir(), str("lock")));
}

TEST(PosixEntropy, FillsEveryPart) {
  reloco::array<std::byte, 1000> bytes{}; // more than one getentropy call gives
  ASSERT_TRUE(fill_random(bytes.as_span()));
  std::set<std::byte> tail;
  for (const std::byte b : bytes.as_span().subspan(900)) {
    tail.insert(b);
  }
  EXPECT_GT(tail.size(), 10U);
  const auto a = random_value<std::uint64_t>();
  const auto b = random_value<std::uint64_t>();
  ASSERT_TRUE(a);
  ASSERT_TRUE(b);
  EXPECT_NE(*a, *b);
  EXPECT_TRUE(fill_random({}));
}

TEST(PosixLockedMemory, IsZeroedAndWipes) {
  auto memory = locked_memory::create(100);
  ASSERT_TRUE(memory);
  EXPECT_EQ(memory->size(), 100U);
  memory->as_span()[99] = std::byte{7};
  locked_memory moved = std::move(*memory);
  EXPECT_EQ(moved.as_span()[99], std::byte{7});
  moved.wipe();
  EXPECT_EQ(moved.as_span()[99], std::byte{0});
  auto other = locked_memory::create(1);
  ASSERT_TRUE(other);
  moved = std::move(*other);
  EXPECT_EQ(moved.size(), 1U);
}

TEST(PosixPipe, CarriesBytesToTheEnd) {
  auto ends = make_pipe();
  ASSERT_TRUE(ends);
  ASSERT_TRUE(ends->writer.borrow().write_all("piped"));
  ASSERT_TRUE(ends->writer.close());
  reloco::vector<std::byte> out;
  ASSERT_TRUE(ends->reader.borrow().read_to_end(out));
  EXPECT_EQ(text_of(reloco::span<const std::byte>(out)), "piped");
  EXPECT_FALSE(is_terminal(ends->reader.borrow()));
  EXPECT_EQ(get_terminal_size(ends->reader.borrow()).error(), error::not_a_tty);
  EXPECT_EQ(terminal_mode::raw(ends->reader.borrow()).error(), error::not_a_tty);
}

// Whether typed characters are echoed.
bool echoes(reloco::c_fd terminal) {
  struct termios mode = {};
  RELOCO_UNSAFE("test code: tcgetattr fills mode") { EXPECT_EQ(::tcgetattr(terminal.as_raw(), &mode), 0); }
  return (mode.c_lflag & static_cast<tcflag_t>(ECHO)) != 0;
}

TEST(PosixTerminal, RestoresTheMode) {
  RELOCO_UNSAFE("test code: posix_openpt returns a new descriptor, and ptsname's text is copied at once") {
    const int raw = ::posix_openpt(O_RDWR | O_NOCTTY);
    if (raw < 0) {
      GTEST_SKIP() << "no pseudo-terminals here";
    }
    const auto controller = reloco::owned_c_fd::from_raw(raw);
    ASSERT_EQ(::grantpt(raw), 0);
    ASSERT_EQ(::unlockpt(raw), 0);
    const int raw_terminal = ::open(::ptsname(raw), O_RDWR | O_NOCTTY | O_CLOEXEC);
    ASSERT_GE(raw_terminal, 0);
    const auto terminal = reloco::owned_c_fd::from_raw(raw_terminal);
    EXPECT_TRUE(is_terminal(terminal.borrow()));
    EXPECT_TRUE(get_terminal_size(terminal.borrow()));
    ASSERT_TRUE(echoes(terminal.borrow()));
    {
      auto quiet = terminal_mode::without_echo(terminal.borrow());
      ASSERT_TRUE(quiet);
      EXPECT_FALSE(echoes(terminal.borrow()));
      const terminal_mode moved = std::move(*quiet);
      EXPECT_FALSE(echoes(terminal.borrow()));
    }
    EXPECT_TRUE(echoes(terminal.borrow()));
    auto mode = terminal_mode::raw(terminal.borrow());
    ASSERT_TRUE(mode);
    EXPECT_FALSE(echoes(terminal.borrow()));
    EXPECT_TRUE(mode->restore());
    EXPECT_TRUE(echoes(terminal.borrow()));
  }
}

TEST(PosixSharedMemory, IsSharedByName) {
  const auto name = str("/reloco_test_" + std::to_string(::getpid()));
  auto made = create_shared_memory(name, 100);
  ASSERT_TRUE(made);
  EXPECT_EQ(create_shared_memory(name, 100).error(), error::already_exists);
  auto opened = open_shared_memory(name, false);
  EXPECT_TRUE(unlink_shared_memory(name));
  ASSERT_TRUE(opened);
  EXPECT_EQ(open_shared_memory(name, false).error(), error::not_found);

  auto writer = reloco::shared_memory_map_mut::map_file(made->borrow());
  auto reader = reloco::shared_memory_map::map_file(opened->borrow());
  ASSERT_TRUE(writer);
  ASSERT_TRUE(reader);
#if defined(__APPLE__)
  EXPECT_EQ(reader->size(), reloco::posix_map_system::page_size()); // rounded up to whole pages
#else
  EXPECT_EQ(reader->size(), 100U);
#endif
  auto exact = reloco::shared_memory_map::map_file(opened->borrow(), 0, 100);
  ASSERT_TRUE(exact);
  EXPECT_EQ(exact->size(), 100U);
  ASSERT_TRUE(writer->write(98, bytes_of("hi")));
  reloco::array<std::byte, 2> got{};
  ASSERT_TRUE(reader->read(98, got.as_span()));
  EXPECT_EQ(text_of(got.as_span()), "hi");

  for (const std::string &bad : {std::string(), std::string("/"), std::string("name"), std::string("/a/b")}) {
    EXPECT_EQ(create_shared_memory(str(bad), 1).error(), error::invalid_argument) << bad;
  }
}

#if RELOCO_HAS_SEALED_MEMORY
TEST(PosixSealedMemory, CannotBeChanged) {
  auto file = create_memory_file(str("test"), 5);
  ASSERT_TRUE(file);
  auto other = file->borrow().try_clone();
  ASSERT_TRUE(other);
  ASSERT_TRUE(file->borrow().write_all("seal!"));
  {
    auto writable = reloco::shared_memory_map_mut::map_file(file->borrow());
    ASSERT_TRUE(writable);
    auto again = file->borrow().try_clone();
    ASSERT_TRUE(again);
    EXPECT_EQ(sealed_memory::seal(std::move(*again)).error(), error::busy);
  }
  auto unsealed = file->borrow().try_clone();
  ASSERT_TRUE(unsealed);
  EXPECT_EQ(sealed_memory::from_fd(std::move(*unsealed)).error(), error::permission_denied);

  auto sealed = sealed_memory::seal(std::move(*file));
  ASSERT_TRUE(sealed);
  auto map = sealed->map();
  ASSERT_TRUE(map);
  EXPECT_FALSE(other->borrow().write_all_at(0, bytes_of("x")));
  EXPECT_FALSE(other->borrow().set_size(0));
  EXPECT_FALSE(reloco::shared_memory_map_mut::map_file(other->borrow()));
  EXPECT_EQ(text_of(map->as_span()), "seal!");
  EXPECT_TRUE(sealed_memory::from_fd(std::move(*other)));

  auto ends = make_pipe();
  ASSERT_TRUE(ends);
  EXPECT_EQ(sealed_memory::from_fd(std::move(ends->reader)).error(), error::invalid_argument);
}
#endif

} // namespace

#endif // RELOCO_HAS_POSIX_OS
