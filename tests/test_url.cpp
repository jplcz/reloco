// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// url.hpp

#include <gtest/gtest.h>

#include <reloco/lifetime.hpp>
#include <reloco/url.hpp>

#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::error;
using reloco::result;
using reloco::string_view;
using reloco::url_view;

std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(s.begin(), s.end());
  }
}

/** The value of @p r, which has one. */
template <typename T> T get(result<T> r) {
  EXPECT_TRUE(r);
  T value = std::move(*r);
  return value;
}
std::string str(const result<reloco::string> &s) { return s ? str(s->view()) : "failed"; }
string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return string_view(s); }

TEST(UrlTest, Parts) {
  const auto u = url_view::parse("https://me:pw@Example.org:8443/a%20b/c;d?x=1&y=/?#top?");
  ASSERT_TRUE(u);
  EXPECT_EQ(u->scheme(), "https");
  EXPECT_TRUE(u->is_scheme("HTTPS"));
  EXPECT_EQ(u->user_info(), string_view("me:pw"));
  EXPECT_EQ(u->host(), "Example.org");
  EXPECT_EQ(u->host_and_port(), "Example.org:8443");
  EXPECT_FALSE(u->is_ipv6_host());
  EXPECT_EQ(u->port(), std::uint16_t{8443});
  EXPECT_EQ(u->path(), "/a%20b/c;d");
  EXPECT_EQ(u->query(), string_view("x=1&y=/?"));
  EXPECT_EQ(u->path_and_query(), "/a%20b/c;d?x=1&y=/?");
  EXPECT_EQ(u->fragment(), string_view("top?"));

  const auto bare = url_view::parse("http://a");
  ASSERT_TRUE(bare);
  EXPECT_EQ(bare->path(), "");
  EXPECT_FALSE(bare->query().has_value() || bare->fragment().has_value() || bare->port().has_value() ||
               bare->user_info().has_value());
  EXPECT_EQ(bare->port_or_default(), std::uint16_t{80});
  EXPECT_EQ(get(url_view::parse("WSS://a:/?")).port_or_default(), std::uint16_t{443});
  EXPECT_EQ(get(url_view::parse("WSS://a:/?")).query(), string_view(""));
  EXPECT_FALSE(get(url_view::parse("ftp://a")).port_or_default().has_value());
  EXPECT_EQ(get(url_view::parse("file:///etc/hosts")).path(), "/etc/hosts");

  const auto six = url_view::parse("http://[::ffff:1.2.3.4]:81/");
  ASSERT_TRUE(six);
  EXPECT_TRUE(six->is_ipv6_host());
  EXPECT_EQ(six->host(), "::ffff:1.2.3.4");
  EXPECT_EQ(six->port(), std::uint16_t{81});
}

TEST(UrlTest, Refuses) {
  for (const char *bad : {"",
                          "a",
                          "/a",
                          "//a",
                          "http:",
                          "http:/a",
                          "http://",
                          "http:///a",
                          "http://:80",
                          "1http://a",
                          "://a",
                          "ht tp://a",
                          "http://a b",
                          "http://a/ b",
                          "http://a/\n",
                          "http://a/%",
                          "http://a/%2",
                          "http://a/%2g",
                          "http://a\\b",
                          "http://a:65536",
                          "http://a:-1",
                          "http://a:8o",
                          "http://a:1:2",
                          "http://[::1",
                          "http://[::1]x",
                          "http://[]",
                          "http://[12]",
                          "http://a]",
                          "http://u@v@a",
                          "http://a/<b>",
                          "http://a/?\"",
                          "http://a/#\x7f",
                          "http://\xc4\x85"}) {
    EXPECT_EQ(url_view::parse(bad).error(), error::invalid_argument) << bad;
  }
}

TEST(UrlTest, Query) {
  const auto pairs = [](const char *query) {
    std::string out;
    const std::string text = std::string("http://a/?") + query;
    const auto u = url_view::parse(sv(text));
    for (const reloco::query_pair p : u->query_pairs()) {
      out += "[" + str(p.name) + "|" + str(p.value) + "]";
    }
    return out;
  };
  EXPECT_EQ(pairs("a=1&b=2"), "[a|1][b|2]");
  EXPECT_EQ(pairs("a&&b=&=c&d=e=f&"), "[a|][b|][|c][d|e=f]");
  EXPECT_EQ(pairs(""), "");
  EXPECT_EQ(pairs("&&"), "");
}

TEST(UrlTest, Escapes) {
  EXPECT_EQ(str(reloco::percent_decode("a%20b+%C4%85%2f")), "a b+\xc4\x85/");
  EXPECT_EQ(str(reloco::form_decode("a+b%2B")), "a b+");
  EXPECT_EQ(str(reloco::percent_decode("%00")), std::string(1, '\0'));
  for (const char *bad : {"%", "%1", "%x1", "%1x", "ab%"}) {
    EXPECT_EQ(reloco::percent_decode(bad).error(), error::invalid_argument) << bad;
  }
  EXPECT_EQ(str(reloco::percent_encode("a b/\xc4\x85-._~&")), "a%20b%2F%C4%85-._~%26");
  EXPECT_EQ(str(reloco::percent_encode("/a b/c", reloco::url_part::path)), "/a%20b/c");
  std::string every;
  for (int i = 0; i < 256; ++i) {
    every += static_cast<char>(i);
  }
  const auto encoded = reloco::percent_encode(sv(every));
  ASSERT_TRUE(encoded);
  EXPECT_EQ(str(reloco::percent_decode(encoded->view())), every);
}

TEST(UrlTest, Resolves) { // the examples of RFC 3986, 5.4
  const auto base = url_view::parse("http://a/b/c/d;p?q");
  ASSERT_TRUE(base);
  const std::vector<std::pair<const char *, const char *>> all = {{"g", "http://a/b/c/g"},
                                                                  {"./g", "http://a/b/c/g"},
                                                                  {"g/", "http://a/b/c/g/"},
                                                                  {"/g", "http://a/g"},
                                                                  {"//g", "http://g"},
                                                                  {"?y", "http://a/b/c/d;p?y"},
                                                                  {"g?y", "http://a/b/c/g?y"},
                                                                  {"#s", "http://a/b/c/d;p?q#s"},
                                                                  {"g#s", "http://a/b/c/g#s"},
                                                                  {"g?y#s", "http://a/b/c/g?y#s"},
                                                                  {";x", "http://a/b/c/;x"},
                                                                  {"", "http://a/b/c/d;p?q"},
                                                                  {".", "http://a/b/c/"},
                                                                  {"./", "http://a/b/c/"},
                                                                  {"..", "http://a/b/"},
                                                                  {"../g", "http://a/b/g"},
                                                                  {"../..", "http://a/"},
                                                                  {"../../g", "http://a/g"},
                                                                  {"../../../g", "http://a/g"},
                                                                  {"/./g", "http://a/g"},
                                                                  {"/../g", "http://a/g"},
                                                                  {"g.", "http://a/b/c/g."},
                                                                  {"..g", "http://a/b/c/..g"},
                                                                  {"./../g", "http://a/b/g"},
                                                                  {"g/./h", "http://a/b/c/g/h"},
                                                                  {"g/../h", "http://a/b/c/h"},
                                                                  {"g;x=1/../y", "http://a/b/c/y"},
                                                                  {"g?y/../x", "http://a/b/c/g?y/../x"},
                                                                  {"https://z:1/x/../y?k", "https://z:1/y?k"}};
  for (const auto &[reference, wanted] : all) {
    EXPECT_EQ(str(reloco::resolve_url(*base, reference)), wanted) << reference;
  }
  EXPECT_EQ(str(reloco::resolve_url(get(url_view::parse("http://a")), "g")), "http://a/g");
  EXPECT_EQ(str(reloco::resolve_url(get(url_view::parse("http://u@a:1/x")), "g")), "http://a:1/g"); // no user info
  for (const char *bad : {"mailto:x", "g h", "http:g", "//", "/%"}) {
    EXPECT_EQ(reloco::resolve_url(*base, bad).error(), error::invalid_argument) << bad;
  }
}

} // namespace
