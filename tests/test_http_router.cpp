// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// http_router.hpp

#include <gtest/gtest.h>

#include <reloco/http_router.hpp>

#include <string>

namespace {

namespace http = reloco::http;
using reloco::string_view;

/** "no", or the values that the names stood for. */
std::string match(const char *pattern, const char *path) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    http::path_params params;
    if (!http::match_path(pattern, path, params)) {
      return "no";
    }
    std::string out;
    for (const http::path_param &p : params.all()) {
      out += std::string(p.name.begin(), p.name.end()) + "=" + std::string(p.value.begin(), p.value.end()) + ";";
    }
    return out;
  }
}

TEST(HttpRouterTest, Matches) {
  EXPECT_EQ(match("/", "/"), "");
  EXPECT_EQ(match("/a/b", "/a/b"), "");
  EXPECT_EQ(match("/users/:id", "/users/42"), "id=42;");
  EXPECT_EQ(match("/:a/x/:b", "/1/x/2%2F3"), "a=1;b=2%2F3;");
  EXPECT_EQ(match("/files/*path", "/files/a/b.txt"), "path=a/b.txt;");
  EXPECT_EQ(match("/files/*path", "/files/"), "path=;");
  EXPECT_EQ(match("/*", "/anything/at/all"), "=anything/at/all;");
  for (const auto &[pattern, path] :
       {std::pair("/", ""), std::pair("/", "/a"), std::pair("/a", "/"), std::pair("/a", "/a/"), std::pair("/a/", "/a"),
        std::pair("/a", "/ab"), std::pair("/users/:id", "/users/"), std::pair("/users/:id", "/users/1/2"),
        std::pair("/files/*path", "/files"), std::pair("/a", "a"), std::pair("*", "/a"),
        std::pair("/:1/:2/:3/:4/:5/:6/:7/:8/:9", "/1/2/3/4/5/6/7/8/9")}) {
    EXPECT_EQ(match(pattern, path), "no") << pattern << ' ' << path;
  }
}

TEST(HttpRouterTest, Targets) {
  EXPECT_EQ(http::path_of("/a/b?c=/d?"), "/a/b");
  EXPECT_EQ(http::query_of("/a/b?c=/d?"), "c=/d?");
  EXPECT_EQ(http::path_of("http://host:80/a?b"), "/a");
  EXPECT_EQ(http::path_of("http://host"), "/");
  EXPECT_EQ(http::path_of("http://host?q"), "/");
  EXPECT_EQ(http::query_of("http://host?q"), "q");
  EXPECT_EQ(http::path_of("*"), "*");
  EXPECT_EQ(http::query_of("/"), "");
}

} // namespace
