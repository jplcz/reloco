// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// semver.hpp. What matches is what the `semver` crate of Rust, version 1, says.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/semver.hpp>

#include <string>

namespace {

using reloco::error;
using reloco::semantic_version;
using reloco::string_view;
using reloco::version_requirement;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
semantic_version version(string_view text RELOCO_LIFETIMEBOUND) {
  const auto v = semantic_version::parse(text);
  EXPECT_TRUE(v) << str(text);
  return v ? *v : semantic_version();
}
error refused(string_view text) {
  const auto v = semantic_version::parse(text);
  return v ? error{} : v.error();
}
bool matches(string_view requirement, string_view v) {
  const auto r = version_requirement::parse(requirement);
  EXPECT_TRUE(r) << str(requirement);
  return r && r->matches(version(v));
}
error requirement_refused(string_view text) {
  const auto r = version_requirement::parse(text);
  return r ? error{} : r.error();
}

TEST(SemanticVersion, Parts) {
  const auto v = version("1.20.3-rc.1.x-y+build.007");
  EXPECT_EQ(v.major, 1U);
  EXPECT_EQ(v.minor, 20U);
  EXPECT_EQ(v.patch, 3U);
  EXPECT_EQ(v.pre, "rc.1.x-y");
  EXPECT_EQ(v.build, "build.007");
  EXPECT_EQ(version("0.0.0+a-b").build, "a-b");
  EXPECT_EQ(version("0.0.0--").pre, "-");
  EXPECT_EQ(version("18446744073709551615.0.0").major, ~std::uint64_t{0});
}

TEST(SemanticVersion, Refused) {
  for (const string_view text :
       {"", "1", "1.2", "1.2.", "1.2.3.4", "v1.2.3", " 1.2.3", "1.2.3 ", "01.2.3", "1.02.3", "1.2.3-", "1.2.3-a..b",
        "1.2.3-01", "1.2.3+", "1.2.3-a_b", "1.2.3+a+b", "a.b.c", "-1.2.3"}) {
    EXPECT_EQ(refused(text), error::invalid_argument) << str(text);
  }
  EXPECT_EQ(refused("18446744073709551616.0.0"), error::out_of_range);
}

TEST(SemanticVersion, Order) {
  // The example of semver.org, and more.
  const reloco::array<string_view, 17> order{
      {"0.0.1", "0.9.0", "1.0.0-0", "1.0.0-2", "1.0.0-10", "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
       "1.0.0-beta", "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.1", "1.2.0", "1.10.0", "2.0.0"}};
  for (std::size_t i = 0; i < order.size(); ++i) {
    for (std::size_t k = 0; k < order.size(); ++k) {
      const auto x = version(order[i]);
      const auto y = version(order[k]);
      EXPECT_EQ(x < y, i < k);
      EXPECT_EQ(x > y, i > k);
      EXPECT_EQ(x == y, i == k);
      EXPECT_EQ(x != y, i != k);
      EXPECT_EQ(x <= y, i <= k);
      EXPECT_EQ(x >= y, i >= k);
    }
  }
  EXPECT_EQ(version("1.0.0+a"), version("1.0.0+b"));
}

TEST(VersionRequirement, Caret) {
  for (const string_view r : {"1.2.3", "^1.2.3", "^ 1.2.3", " 1.2.3 "}) {
    EXPECT_TRUE(matches(r, "1.2.3"));
    EXPECT_TRUE(matches(r, "1.9.0"));
    EXPECT_FALSE(matches(r, "1.2.2"));
    EXPECT_FALSE(matches(r, "2.0.0"));
    EXPECT_FALSE(matches(r, "1.3.0-rc.1"));
  }
  EXPECT_TRUE(matches("1", "1.0.0"));
  EXPECT_FALSE(matches("1", "2.0.0"));
  EXPECT_TRUE(matches("0", "0.9.0"));
  EXPECT_TRUE(matches("0.2.3", "0.2.9"));
  EXPECT_FALSE(matches("0.2.3", "0.3.0"));
  EXPECT_FALSE(matches("0.2.3", "0.2.2"));
  EXPECT_TRUE(matches("0.0", "0.0.9"));
  EXPECT_FALSE(matches("0.0", "0.1.0"));
  EXPECT_TRUE(matches("0.0.3", "0.0.3"));
  EXPECT_FALSE(matches("0.0.3", "0.0.4"));
}

TEST(VersionRequirement, Others) {
  EXPECT_TRUE(matches("~1.2.3", "1.2.9"));
  EXPECT_FALSE(matches("~1.2.3", "1.3.0"));
  EXPECT_FALSE(matches("~1.2.3", "1.2.2"));
  EXPECT_TRUE(matches("~1.2", "1.2.0"));
  EXPECT_FALSE(matches("~1.2", "1.3.0"));
  EXPECT_TRUE(matches("~1", "1.9.0"));
  EXPECT_TRUE(matches("=1.2.3", "1.2.3"));
  EXPECT_FALSE(matches("=1.2.3", "1.2.4"));
  EXPECT_TRUE(matches("=1.2", "1.2.4"));
  EXPECT_TRUE(matches("1.2.*", "1.2.4"));
  EXPECT_FALSE(matches("1.2.*", "1.3.4"));
  EXPECT_TRUE(matches("1.*", "1.3.4"));
  EXPECT_TRUE(matches("1.*.*", "1.3.4"));
  EXPECT_FALSE(matches("1.x", "2.3.4"));
  EXPECT_TRUE(matches(">1.2", "1.3.0"));
  EXPECT_FALSE(matches(">1.2", "1.2.9"));
  EXPECT_TRUE(matches(">=1.2", "1.2.0"));
  EXPECT_TRUE(matches("<=1.2", "1.2.9"));
  EXPECT_FALSE(matches("<1.2", "1.2.0"));
  EXPECT_TRUE(matches("<1.2", "1.1.9"));
  EXPECT_TRUE(matches(">= 1.2, < 1.8", "1.7.0"));
  EXPECT_FALSE(matches(">=1.2,<1.8", "1.8.0"));
  EXPECT_TRUE(matches("*", "9.9.9"));
  EXPECT_TRUE(version_requirement().matches(version("0.0.1")));
}

TEST(VersionRequirement, BeforeARelease) {
  EXPECT_FALSE(matches("*", "1.0.0-rc.1"));
  EXPECT_FALSE(matches(">=1.0.0", "2.0.0-rc.1"));
  EXPECT_TRUE(matches(">=2.0.0-beta", "2.0.0-rc.1"));
  EXPECT_FALSE(matches(">=2.0.0-beta", "2.0.0-alpha"));
  EXPECT_FALSE(matches(">=2.0.0-beta", "2.0.1-rc.1"));
  EXPECT_TRUE(matches(">=2.0.0-beta", "2.0.1"));
  EXPECT_TRUE(matches("^2.0.0-beta", "2.0.0"));
  EXPECT_TRUE(matches("=2.0.0-beta+x", "2.0.0-beta"));
  EXPECT_FALSE(matches("=2.0.0", "2.0.0-beta"));
  EXPECT_TRUE(matches("<=2.0.0-beta", "2.0.0-alpha"));
}

TEST(VersionRequirement, Refused) {
  for (const string_view text : {"", ",", "1.2,", ",1.2", "a", "1.2.3.4", "=>1", "1.2-rc", "1.*.3", ">", "1 2", "~>1",
                                 "==1", "*, 1", "1.2.*-rc", "01"}) {
    EXPECT_EQ(requirement_refused(text), error::invalid_argument) << str(text);
  }
  EXPECT_EQ(requirement_refused(">=99999999999999999999"), error::out_of_range);
}

} // namespace
