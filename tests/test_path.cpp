// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/path.hpp>

#include <string>

namespace {

using reloco::error;
using reloco::path_buf;
using reloco::path_component_kind;
using reloco::path_view;
using reloco::string_view;

std::string text(string_view v) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(v.begin(), v.end());
  }
}
std::string text(const reloco::result<path_buf> &p) { return p ? text(p->view().text()) : "error"; }
template <typename T> std::string text(const reloco::optional<T> &v) {
  if constexpr (std::is_same_v<T, path_view>) {
    return v.has_value() ? text(v->text()) : "none";
  } else {
    return v.has_value() ? text(*v) : "none";
  }
}

std::string forward(string_view p) {
  std::string out;
  for (const auto c : path_view(p).components()) {
    out += "[" + text(c.text) + "]";
  }
  return out;
}
std::string backward(string_view p) {
  std::string out;
  auto all = path_view(p).components();
  while (const auto c = all.next_back()) {
    out = "[" + text(c->text) + "]" + out;
  }
  return out;
}

// What Rust's Path::components gives for each.
TEST(PathTest, ComponentsFromBothEnds) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const struct {
      const char *path;
      const char *parts;
    } cases[] = {
        {"", ""},
        {"/", "[/]"},
        {"//", "[/]"},
        {".", "[.]"},
        {"./", "[.]"},
        {"./.", "[.]"},
        {"/.", "[/]"},
        {"/./a", "[/][a]"},
        {"a", "[a]"},
        {"a/", "[a]"},
        {"a//b", "[a][b]"},
        {"a/./b", "[a][b]"},
        {"a/b/.", "[a][b]"},
        {"./a", "[.][a]"},
        {"..", "[..]"},
        {"../a", "[..][a]"},
        {"a/..", "[a][..]"},
        {"/a/b", "[/][a][b]"},
        {"//a", "[/][a]"},
        {".a", "[.a]"},
        {"a/.b", "[a][.b]"},
        {"a/b.", "[a][b.]"},
        {"...", "[...]"},
        {"././a/./", "[.][a]"},
        {"/..", "[/][..]"},
    };
    for (const auto &c : cases) {
      EXPECT_EQ(forward(c.path), c.parts) << c.path;
      EXPECT_EQ(backward(c.path), c.parts) << c.path;
    }
  }
}

TEST(PathTest, EndsMeetInTheMiddle) {
  auto all = path_view("/a/./b/c").components();
  EXPECT_EQ(all.next()->kind, path_component_kind::root);
  EXPECT_EQ(text(all.next_back()->text), "c");
  EXPECT_EQ(text(all.next()->text), "a");
  EXPECT_EQ(text(all.rest()), "b");
  EXPECT_EQ(text(all.next_back()->text), "b");
  EXPECT_FALSE(all.next().has_value());
  EXPECT_FALSE(all.next_back().has_value());
}

TEST(PathTest, ParentAndNames) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const struct {
      const char *path, *parent, *name, *stem, *extension;
    } cases[] = {
        {"/usr/lib/libc.so.6", "/usr/lib", "libc.so.6", "libc.so", "6"},
        {"a", "", "a", "a", "none"},
        {"a.txt/", "", "a.txt", "a", "txt"},
        {"/a", "/", "a", "a", "none"},
        {"/", "none", "none", "none", "none"},
        {"", "none", "none", "none", "none"},
        {".", "", "none", "none", "none"},
        {"a/..", "a", "none", "none", "none"},
        {"a/./b", "a", "b", "b", "none"},
        {".profile", "", ".profile", ".profile", "none"},
        {"a/.x.y", "a", ".x.y", ".x", "y"},
        {"a.", "", "a.", "a", ""},
        {"./a", ".", "a", "a", "none"},
    };
    for (const auto &c : cases) {
      const path_view p(c.path);
      EXPECT_EQ(text(p.parent()), c.parent) << c.path;
      EXPECT_EQ(text(p.file_name()), c.name) << c.path;
      EXPECT_EQ(text(p.file_stem()), c.stem) << c.path;
      EXPECT_EQ(text(p.extension()), c.extension) << c.path;
    }
  }
}

TEST(PathTest, Comparing) {
  EXPECT_EQ(path_view("a//b/./"), path_view("a/b"));
  EXPECT_NE(path_view("./a"), path_view("a"));
  EXPECT_NE(path_view("/a"), path_view("a"));
  EXPECT_NE(path_view("a"), path_view("a/b"));
  EXPECT_TRUE(path_view("/etc/passwd").starts_with("/etc/"));
  EXPECT_FALSE(path_view("/etc/passwd").starts_with("/et"));
  EXPECT_FALSE(path_view("/etc").starts_with("/etc/passwd"));
  EXPECT_TRUE(path_view("/etc/passwd").ends_with("etc/passwd"));
  EXPECT_FALSE(path_view("/etc/passwd").ends_with("/passwd"));
  EXPECT_FALSE(path_view("/etc/passwd").ends_with("wd"));
  EXPECT_EQ(text(path_view("/etc//conf/x").strip_prefix("/etc")), "conf/x");
  EXPECT_EQ(text(path_view("/etc").strip_prefix("/etc")), "");
  EXPECT_EQ(text(path_view("/etc").strip_prefix("etc")), "none");
}

TEST(PathTest, Joining) {
  EXPECT_EQ(text(path_view("a").join("b/c")), "a/b/c");
  EXPECT_EQ(text(path_view("a/").join("b")), "a/b");
  EXPECT_EQ(text(path_view("a").join("/b")), "/b");
  EXPECT_EQ(text(path_view("").join("b")), "b");
  EXPECT_EQ(text(path_view("a").join("")), "a/");
  EXPECT_EQ(text(path_view("/").join("a")), "/a");
}

TEST(PathTest, Changing) {
  EXPECT_EQ(text(path_view("a/b.txt").with_extension("md")), "a/b.md");
  EXPECT_EQ(text(path_view("a/b.txt/./").with_extension("")), "a/b");
  EXPECT_EQ(text(path_view("a/b").with_extension("md")), "a/b.md");
  EXPECT_EQ(text(path_view("a/..").with_extension("md")), "a/..");
  EXPECT_EQ(path_view("a").with_extension("x/y").error(), error::invalid_argument);
  EXPECT_EQ(text(path_view("a/b.txt").with_file_name("c")), "a/c");
  EXPECT_EQ(text(path_view("/a").with_file_name("c")), "/c");
  EXPECT_EQ(text(path_view("/").with_file_name("c")), "/c");
  EXPECT_EQ(text(path_view("a/..").with_file_name("c")), "a/../c");

  auto p = path_buf::try_create("/a//b/");
  ASSERT_TRUE(p);
  EXPECT_TRUE(p->pop());
  EXPECT_EQ(text(p->view().text()), "/a");
  EXPECT_TRUE(p->pop());
  EXPECT_FALSE(p->pop());
  EXPECT_EQ(text(p->as_string().view()), "/");
  const auto changed = p->try_set_extension("x");
  ASSERT_TRUE(changed);
  EXPECT_FALSE(*changed);
}

TEST(PathTest, Normalizing) {
  EXPECT_EQ(text(path_view("/a/./b//../c/").try_normalize()), "/a/c");
  EXPECT_EQ(text(path_view("./a/b/../..").try_normalize()), "");
  EXPECT_EQ(text(path_view("/").try_normalize()), "/");
  EXPECT_EQ(path_view("a/../..").try_normalize().error(), error::invalid_argument);
  EXPECT_EQ(path_view("/..").try_normalize().error(), error::invalid_argument);
}

} // namespace
