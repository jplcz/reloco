// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/posix/atomic_file.hpp>

#include <string>
#include <utility>
#include <vector>

#if RELOCO_HAS_POSIX_OS

namespace {

using namespace reloco::posix;
using reloco::error;

reloco::string str(const std::string &text) {
  auto r = reloco::string::try_create(text);
  EXPECT_TRUE(r);
  return std::move(*r);
}

template <typename M> unsigned permissions_of(const M &m) { return m ? m->permissions : ~0U; }

class RELOCO_OWNER AtomicFile : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = ::testing::TempDir() + "reloco_atomic_" + std::to_string(::getpid());
    ASSERT_TRUE(create_directory(str(dir_)));
  }
  void TearDown() override {
    for (const auto &name : names()) {
      EXPECT_TRUE(remove_file(at(name)));
    }
    EXPECT_TRUE(remove_directory(str(dir_)));
  }

  [[nodiscard]] reloco::string at(const std::string &name) const { return str(dir_ + "/" + name); }
  [[nodiscard]] std::vector<std::string> names() const {
    std::vector<std::string> out;
    auto dir = directory::open(str(dir_));
    EXPECT_TRUE(dir);
    for (;;) {
      auto entry = dir->next();
      if (!entry || !entry->has_value()) {
        return out;
      }
      const auto name = (*entry)->name();
      out.emplace_back(name.begin(), name.end());
    }
  }
  [[nodiscard]] std::string read(const std::string &name) const {
    const auto dir = open_directory(str(dir_));
    EXPECT_TRUE(dir);
    const auto fd = open_at(dir->borrow(), str(name), reloco::fd_open_options::read_only());
    if (!fd) {
      return "error";
    }
    reloco::vector<char> all;
    EXPECT_TRUE(fd->borrow().read_to_end(all));
    return std::string(all.begin(), all.end());
  }

  std::string dir_;
};

TEST_F(AtomicFile, ReplacesOnlyOnCommit) {
  ASSERT_TRUE(replace_file(at("f"), "old"));
  EXPECT_EQ(read("f"), "old");
  {
    auto next = atomic_file::create(at("f"));
    ASSERT_TRUE(next);
    ASSERT_TRUE(next->file().write_all("new"));
    EXPECT_EQ(read("f"), "old");
    EXPECT_EQ(names().size(), 2U);
  } // not committed
  EXPECT_EQ(read("f"), "old");
  EXPECT_EQ(names().size(), 1U);

  auto next = atomic_file::create(at("f"));
  ASSERT_TRUE(next);
  ASSERT_TRUE(next->file().write_all("new"));
  ASSERT_TRUE(std::move(*next).commit());
  EXPECT_EQ(read("f"), "new");
  EXPECT_EQ(names().size(), 1U);
}

TEST_F(AtomicFile, KeepsPermissions) {
  ASSERT_TRUE(replace_file(at("f"), "a"));
  const auto f = at("f");
  RELOCO_UNSAFE("test code: the path is NUL-terminated") { ASSERT_EQ(::chmod(f.unsafe_c_str(), 04640), 0); }
  ASSERT_TRUE(replace_file(at("f"), "b"));
  EXPECT_EQ(permissions_of(metadata(at("f"))), 0640U);
  auto secret = atomic_file::create(at("s"), 0600);
  ASSERT_TRUE(secret);
  ASSERT_TRUE(std::move(*secret).commit());
  EXPECT_EQ(permissions_of(metadata(at("s"))), 0600U);
}

TEST_F(AtomicFile, ReplacesALinkNotItsTarget) {
  ASSERT_TRUE(replace_file(at("target"), "target"));
  const auto link = at("link");
  RELOCO_UNSAFE("test code: both texts are NUL-terminated") { ASSERT_EQ(::symlink("target", link.unsafe_c_str()), 0); }
  ASSERT_TRUE(replace_file(at("link"), "own"));
  EXPECT_EQ(read("target"), "target");
  EXPECT_EQ(read("link"), "own");
  const auto kind = symlink_metadata(link);
  ASSERT_TRUE(kind);
  EXPECT_EQ(kind->kind, reloco::file_kind::regular);
}

TEST_F(AtomicFile, Failures) {
  EXPECT_EQ(replace_file(str(""), "x").error(), error::invalid_argument);
  EXPECT_EQ(replace_file(str("/"), "x").error(), error::invalid_argument);
  EXPECT_EQ(replace_file(str(dir_ + "/f/"), "x").error(), error::invalid_argument);
  EXPECT_EQ(replace_file(str(dir_ + "/.."), "x").error(), error::invalid_argument);
  EXPECT_EQ(replace_file(at("none/f"), "x").error(), error::not_found);
  ASSERT_TRUE(create_directory(at("d")));
  EXPECT_EQ(replace_file(at("d"), "x").error(), error::is_a_directory);
  EXPECT_TRUE(remove_directory(at("d")));
  EXPECT_TRUE(names().empty()); // nothing left behind
}

TEST_F(AtomicFile, TemporaryFiles) {
  {
    auto a = temporary_file::create_in(str(dir_));
    auto b = temporary_file::create_in(str(dir_));
    ASSERT_TRUE(a && b);
    EXPECT_NE(a->name(), b->name());
    EXPECT_EQ(permissions_of(a->file().metadata()), 0600U);
    temporary_file moved = std::move(*a);
    EXPECT_EQ(names().size(), 2U);

    auto open = std::move(*b).unlink();
    ASSERT_TRUE(open);
    EXPECT_EQ(names().size(), 1U);
    EXPECT_TRUE(open->borrow().write_all("still open"));

    auto kept = std::move(moved).persist(str("kept"));
    ASSERT_TRUE(kept);
    EXPECT_TRUE(kept->borrow().write_all("x"));
  }
  EXPECT_EQ(names(), std::vector<std::string>{"kept"});
  EXPECT_EQ(read("kept"), "x");
}

} // namespace

#endif // RELOCO_HAS_POSIX_OS
