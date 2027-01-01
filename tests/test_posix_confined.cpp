// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/posix/confined_directory.hpp>
#include <reloco/posix/dynamic_library.hpp>
#include <reloco/scope.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <set>
#include <string>
#include <utility>

#if RELOCO_HAS_POSIX_OS

namespace {

using namespace reloco::posix;
using reloco::error;
using reloco::fd_open_options;
using reloco::file_kind;
using reloco::string_view;

reloco::string str(const std::string &text) {
  auto made = reloco::string::try_create(text);
  EXPECT_TRUE(made);
  return std::move(*made);
}

std::string text_of(string_view view) {
  std::string text;
  for (const char c : view) {
    text.push_back(c);
  }
  return text;
}

file_kind kind_of(const reloco::result<reloco::file_metadata> &found) {
  EXPECT_TRUE(found);
  return found ? found->kind : file_kind::unknown;
}

// base/ has secret (a file) and root/, the directory to stay in:
//   root/file  root/sub/inner  root/sub/deep/
class RELOCO_OWNER Confined : public ::testing::Test {
protected:
  void SetUp() override {
    base_ = ::testing::TempDir() + "reloco_confined_" + std::to_string(::getpid());
    for (const char *const dir : {"", "/root", "/root/sub", "/root/sub/deep"}) {
      ASSERT_TRUE(create_directory(str(base_ + dir)));
    }
    for (const char *const file : {"/secret", "/root/file", "/root/sub/inner"}) {
      write(base_ + file, file);
    }
    auto root = confined_directory::open(str(base_ + "/root"));
    ASSERT_TRUE(root);
    root_ = std::move(*root);
  }
  void TearDown() override { remove_all(base_); }

  static void write(const std::string &path, string_view text) {
    const auto fd = reloco::owned_c_fd::open(str(path), fd_open_options::create_truncate());
    ASSERT_TRUE(fd);
    EXPECT_TRUE(fd->borrow().write_all(text));
  }
  void link(const std::string &target, const std::string &name) const {
    RELOCO_UNSAFE("both are NUL-terminated and outlive the call") {
      ASSERT_EQ(::symlink(target.c_str(), (base_ + "/root/" + name).c_str()), 0);
    }
  }
  // What is in the file, or the error.
  [[nodiscard]] std::string read(string_view path) const {
    const auto fd = root().open_file(path, fd_open_options::read_only());
    if (!fd) {
      return "error " + std::to_string(static_cast<int>(fd.error()));
    }
    reloco::vector<char> text;
    EXPECT_TRUE(fd->borrow().read_to_end(text));
    return std::string(text.begin(), text.end());
  }
  static std::string failed(error e) { return "error " + std::to_string(static_cast<int>(e)); }
  [[nodiscard]] const confined_directory &root() const RELOCO_LIFETIMEBOUND { return *root_; }

  // NOLINTNEXTLINE(misc-no-recursion)
  static void remove_all(const std::string &path) { // the tree is a few levels deep
    if (remove_file(str(path))) {
      return;
    }
    std::set<std::string> names;
    {
      auto dir = directory::open(str(path));
      ASSERT_TRUE(dir);
      for (;;) {
        const auto entry = dir->next();
        ASSERT_TRUE(entry);
        if (!*entry) {
          break;
        }
        names.insert(text_of((*entry)->name()));
      }
    }
    for (const std::string &name : names) {
      remove_all(path + "/" + name);
    }
    EXPECT_TRUE(remove_directory(str(path)));
  }

  std::string base_;
  reloco::optional<confined_directory> root_;
};

TEST_F(Confined, OpensWhatIsInside) {
  EXPECT_EQ(read("file"), "/root/file");
  EXPECT_EQ(read("sub/inner"), "/root/sub/inner");
  EXPECT_EQ(read(".//sub/./deep/../inner"), "/root/sub/inner");
  EXPECT_EQ(read("sub/../sub/deep/../../file"), "/root/file");
  EXPECT_EQ(read("missing"), failed(error::not_found));
  EXPECT_EQ(read("missing/../file"), failed(error::not_found)); // unlike a check of the text alone
  EXPECT_EQ(read("file/x"), failed(error::not_a_directory));
  EXPECT_EQ(read("file/"), failed(error::is_a_directory));
  EXPECT_EQ(read(""), failed(error::invalid_argument));
  EXPECT_EQ(read(string_view("fi\0le", 5)), failed(error::invalid_argument));
}

TEST_F(Confined, RefusesToLeave) {
  const std::string out = failed(error::security_violation);
  EXPECT_EQ(read(".."), out);
  EXPECT_EQ(read("../secret"), out);
  EXPECT_EQ(read("../root/file"), out); // even to come back
  EXPECT_EQ(read("sub/../../secret"), out);
  const std::string absolute = base_ + "/secret";
  EXPECT_EQ(read(absolute), out);
  EXPECT_EQ(read("/"), out);

  link("../secret", "up");
  link(base_ + "/secret", "absolute");
  link("..", "parent");
  link("sub/../../secret", "zigzag");
  EXPECT_EQ(read("up"), out);
  EXPECT_EQ(read("absolute"), out);
  EXPECT_EQ(read("parent/secret"), out);
  EXPECT_EQ(read("zigzag"), out);
  EXPECT_EQ(root().metadata("up").error(), error::security_violation);
  EXPECT_EQ(root().open_directory("parent").error(), error::security_violation);
  EXPECT_EQ(root().list("parent").error(), error::security_violation);
  EXPECT_EQ(root().create_directory("parent/new").error(), error::security_violation);
  EXPECT_EQ(root().create_directory("../new").error(), error::security_violation);
  EXPECT_EQ(root().remove_file("parent/secret").error(), error::security_violation);
  EXPECT_EQ(root().remove_directory("../root/sub/deep").error(), error::security_violation);
  EXPECT_EQ(root().rename("file", "parent/stolen").error(), error::security_violation);
  EXPECT_EQ(root().rename("parent/secret", "stolen").error(), error::security_violation);
  EXPECT_EQ(root().open_file("up", fd_open_options::create_truncate()).error(), error::security_violation);
  EXPECT_TRUE(metadata(str(base_ + "/secret")));
}

TEST_F(Confined, FollowsLinksThatStayInside) {
  link("sub", "s");
  link("../file", "sub/back");
  link("s/deep/../back", "chain");
  link("loop2", "loop");
  link("loop", "loop2");
  link("sub/", "slashed");
  EXPECT_EQ(read("s/inner"), "/root/sub/inner");
  EXPECT_EQ(read("s/back"), "/root/file");
  EXPECT_EQ(read("chain"), "/root/file");
  EXPECT_EQ(read("slashed/inner"), "/root/sub/inner");
  EXPECT_EQ(read("loop"), failed(error::symlink_loop));
  EXPECT_EQ(read("loop/x"), failed(error::symlink_loop));

  EXPECT_EQ(kind_of(root().metadata("s")), file_kind::directory);
  EXPECT_EQ(kind_of(root().symlink_metadata("s")), file_kind::symlink);
  EXPECT_EQ(kind_of(root().symlink_metadata("s/")), file_kind::directory);
  EXPECT_EQ(kind_of(root().metadata(".")), file_kind::directory);
  EXPECT_EQ(root().metadata("file/").error(), error::not_a_directory);

  EXPECT_TRUE(root().remove_file("s")); // the link, not what it leads to
  EXPECT_EQ(read("sub/inner"), "/root/sub/inner");
}

TEST_F(Confined, CreatesOnlyInside) {
  fd_open_options fresh = fd_open_options::create_truncate();
  fresh.create_new = true;
  EXPECT_TRUE(root().open_file("sub/new", fresh));
  EXPECT_EQ(root().open_file("sub/new", fresh).error(), error::already_exists);
  link("made", "dangling");
  EXPECT_EQ(root().open_file("dangling", fresh).error(), error::already_exists);
  EXPECT_TRUE(root().open_file("dangling", fd_open_options::create_truncate()));
  EXPECT_EQ(kind_of(root().symlink_metadata("made")), file_kind::regular);

  EXPECT_TRUE(root().create_directory("sub/a/"));
  EXPECT_TRUE(root().rename("sub/new", "sub/a/newer"));
  EXPECT_EQ(root().rename("file", "sub/x/").error(), error::not_a_directory);
  EXPECT_TRUE(root().rename("sub/a/", "b/"));
  EXPECT_EQ(root().remove_directory("b").error(), error::directory_not_empty);
  EXPECT_TRUE(root().remove_file("b/newer"));
  EXPECT_TRUE(root().remove_directory("b"));
  for (const char *const path : {".", "sub/..", "sub/."}) {
    EXPECT_EQ(root().remove_directory(path).error(), error::invalid_argument) << path;
  }
}

TEST_F(Confined, ADirectoryInsideIsConfinedToItself) {
  const auto sub = root().open_directory("sub");
  ASSERT_TRUE(sub);
  EXPECT_TRUE(sub->metadata("inner"));
  EXPECT_EQ(sub->metadata("../file").error(), error::security_violation);
  auto listing = sub->list(".");
  ASSERT_TRUE(listing);
  std::set<std::string> names;
  for (;;) {
    const auto entry = listing->next();
    ASSERT_TRUE(entry);
    if (!*entry) {
      break;
    }
    names.insert(text_of((*entry)->name()));
  }
  EXPECT_EQ(names, (std::set<std::string>{"deep", "inner"}));
  EXPECT_EQ(root().list("file").error(), error::not_a_directory);
}

// Someone swaps a directory for a link to the outside, again and again, while paths through it are opened.
TEST_F(Confined, CannotBeRacedOut) {
  ASSERT_TRUE(root().create_directory("x"));
  write(base_ + "/root/x/secret", "inside");
  link("..", "y");
  std::atomic<bool> stop{false};
  const confined_directory &shared = root();
  const auto ran = reloco::scope([&](reloco::thread_scope &threads) noexcept {
    const auto swapper = threads.spawn([&shared, &stop]() noexcept {
      while (!stop.load()) {
        (void)shared.rename("x", "t");
        (void)shared.rename("y", "x");
        (void)shared.rename("x", "y");
        (void)shared.rename("t", "x");
      }
    });
    ASSERT_TRUE(swapper);
    // Bounded by time too: where renaming waits for the disk (OpenBSD), each open waits behind it.
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (int i = 0; i < 5000 && std::chrono::steady_clock::now() < end; ++i) {
      const std::string got = read("x/secret");
      // The last two: a link when it was opened, but a directory when the link was to be read.
      EXPECT_TRUE(got == "inside" || got == failed(error::not_found) || got == failed(error::security_violation) ||
                  got == failed(error::not_a_directory) || got == failed(error::symlink_loop))
          << got;
    }
    stop.store(true);
  });
  ASSERT_TRUE(ran);
}

#if RELOCO_HAS_DYNAMIC_LIBRARY
#if defined(__linux__)
const char *const math_library = "libm.so.6";
#else
const char *const math_library = "libm.so";
#endif

TEST(DynamicLibrary, CallsWhatItFinds) {
  RELOCO_UNSAFE("the C library's cos is a double(double), and signgam an int nobody else uses") {
    auto math = dynamic_library::open(str(math_library));
    if (!math) {
      GTEST_SKIP() << "no " << math_library << ", as in a static program";
    }
    {
      const auto cosine = math->symbol<double(double)>(str("cos"));
      ASSERT_TRUE(cosine);
      EXPECT_EQ((*cosine)(0.0), 1.0);
      EXPECT_TRUE(math->object<int>(str("signgam")));
    }
    EXPECT_EQ(math->symbol<void()>(str("reloco_no_such_symbol")).error(), error::not_found);
    EXPECT_EQ(math->symbol<void()>(str("")).error(), error::invalid_argument);
    EXPECT_TRUE(std::move(*math).close());
  }
}

TEST(DynamicLibrary, ExplainsAFailure) {
  RELOCO_UNSAFE("there is no such library to run") {
    reloco::string why;
    EXPECT_EQ(dynamic_library::open(str("/nonexistent/lib.so"), {}, why).error(), error::not_found);
    EXPECT_FALSE(why.empty());
    EXPECT_EQ(dynamic_library::open(str("/nonexistent/lib.so")).error(), error::not_found);
  }
}
#endif

} // namespace

#endif // RELOCO_HAS_POSIX_OS
