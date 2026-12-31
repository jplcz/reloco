// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/http_range.hpp>
#include <reloco/property.hpp>

#include <gtest/gtest.h>

namespace {

namespace http = reloco::http;
using reloco::array;
using reloco::error;
using reloco::span;
using reloco::string_view;

/** `offset+length`, `-` for one that is ignored, `!` for one that cannot be. */
std::string range(string_view text, std::uint64_t size) {
  const auto r = http::parse_range(text, size);
  if (!r) {
    EXPECT_EQ(r.error(), error::out_of_range);
    return "!";
  }
  return r->has_value() ? std::to_string((*r)->offset) + "+" + std::to_string((*r)->length) : "-";
}

TEST(HttpRange, Parses) {
  EXPECT_EQ(range("bytes=0-99", 1000), "0+100");
  EXPECT_EQ(range("bytes=100-", 1000), "100+900");
  EXPECT_EQ(range("bytes=-50", 1000), "950+50");
  EXPECT_EQ(range("bytes=-5000", 1000), "0+1000");
  EXPECT_EQ(range("Bytes=990-5000", 1000), "990+10");
  EXPECT_EQ(range("bytes=999-999", 1000), "999+1");
  EXPECT_EQ(range("bytes=0-99999999999999999999999", 1000), "0+1000");
  EXPECT_EQ(range("bytes=0-18446744073709551615", UINT64_MAX), "0+18446744073709551615");
}
TEST(HttpRange, HasNoSuchBytes) {
  for (const string_view text : {string_view("bytes=1000-"), string_view("bytes=1000-2000"), string_view("bytes=-0"),
                                 string_view("bytes=99999999999999999999999-")}) {
    EXPECT_EQ(range(text, 1000), "!");
  }
  EXPECT_EQ(range("bytes=0-", 0), "!");
  EXPECT_EQ(range("bytes=-1", 0), "!");
}
TEST(HttpRange, IgnoresWhatItDoesNotKnow) {
  for (const string_view text :
       {string_view(""), string_view("bytes"), string_view("bytes="), string_view("bytes=-"), string_view("lines=0-1"),
        string_view("bytes=5-4"), string_view("bytes=0-1,5-6"), string_view("bytes=a-b"), string_view("bytes=1 -2"),
        string_view("bytes=--1"), string_view("bytes=5")}) {
    EXPECT_EQ(range(text, 1000), "-");
  }
}

TEST(HttpRange, ContentRanges) {
  const auto a = http::parse_content_range("bytes 100-199/500");
  ASSERT_TRUE(a && a->bytes.has_value());
  EXPECT_EQ(a->bytes->offset, 100U);
  EXPECT_EQ(a->bytes->length, 100U);
  EXPECT_EQ(a->size.value_or(0), 500U);
  const auto b = http::parse_content_range("bytes 0-0/*");
  EXPECT_TRUE(b && b->bytes.has_value() && !b->size.has_value());
  const auto c = http::parse_content_range("bytes */500");
  EXPECT_TRUE(c && !c->bytes.has_value() && c->size.value_or(0) == 500U);
  for (const string_view text :
       {string_view(""), string_view("bytes"), string_view("bytes 1-2"), string_view("bytes */*"),
        string_view("bytes 2-1/5"), string_view("bytes 0-5/5"), string_view("bytes 0/5"),
        string_view("bytes 0-18446744073709551615/*"), string_view("bytes=0-1/5")}) {
    EXPECT_FALSE(http::parse_content_range(text));
  }
}

TEST(HttpRange, ContentRangesAreReadAsTheyWereWritten) {
  array<std::uint64_t, 64> choices{};
  const auto r = reloco::property::check(choices.as_span(), [](reloco::property::source &s) noexcept {
    const std::uint64_t size = s.in(std::uint64_t{1}, UINT64_MAX);
    const std::uint64_t offset = s.up_to(size - 1U);
    const http::file_answer a{206, {offset, s.in(std::uint64_t{1}, size - offset)}};
    const auto text = http::content_range_for(a, size);
    const auto back = http::parse_content_range(text.view());
    return back && back->bytes.has_value() && back->bytes->offset == offset && back->bytes->length == a.bytes.length &&
           back->size.value_or(0) == size;
  });
  EXPECT_TRUE(r);
}

class HttpAnswers : public ::testing::Test {
protected:
  /** `status offset+length` for a request with these headers. */
  template <std::size_t N> std::string ask(const array<http::header, N> &headers, string_view method = "GET") const {
    http::request_head q;
    q.method = method;
    q.headers = http::header_list(headers.as_span());
    const http::file_answer a = http::answer_for(q, file());
    return std::to_string(a.status) + (a.status == 200 || a.status == 206
                                           ? " " + std::to_string(a.bytes.offset) + "+" + std::to_string(a.bytes.length)
                                           : "");
  }
  std::string ask(string_view name, string_view value, string_view method = "GET") const {
    return ask(array<http::header, 1>{{{name, value}}}, method);
  }
  [[nodiscard]] static http::file_facts file() {
    http::file_facts f;
    f.size = 1000;
    f.modified = reloco::civil_time::from_parts(2026, 12, 31, 10, 0, 0).value();
    f.etag = "\"tag\"";
    return f;
  }
};

constexpr string_view then = "Thu, 31 Dec 2026 10:00:00 GMT";
constexpr string_view before = "Thu, 31 Dec 2026 09:59:59 GMT";

TEST_F(HttpAnswers, NoneMatch) {
  EXPECT_EQ(ask("If-None-Match", "\"tag\""), "304");
  EXPECT_EQ(ask("If-None-Match", "\"a,b\", W/\"tag\""), "304");
  EXPECT_EQ(ask("If-None-Match", "*"), "304");
  EXPECT_EQ(ask("If-None-Match", "\"tag\"", "PUT"), "412");
  EXPECT_EQ(ask("If-None-Match", "\"other\""), "200 0+1000");
  EXPECT_EQ(ask("If-None-Match", "tag"), "200 0+1000");
  EXPECT_EQ(ask("If-None-Match", "\"tag"), "200 0+1000");
  EXPECT_EQ(ask(array<http::header, 2>{{{"if-none-match", "\"x\""}, {"IF-NONE-MATCH", "\"tag\""}}}), "304");
  // The date does not count then.
  EXPECT_EQ(ask(array<http::header, 2>{{{"If-None-Match", "\"x\""}, {"If-Modified-Since", then}}}), "200 0+1000");
}
TEST_F(HttpAnswers, Match) {
  EXPECT_EQ(ask("If-Match", "\"tag\""), "200 0+1000");
  EXPECT_EQ(ask("If-Match", "W/\"tag\""), "412");
  EXPECT_EQ(ask("If-Match", "\"other\""), "412");
}
TEST_F(HttpAnswers, Dates) {
  EXPECT_EQ(ask("If-Modified-Since", then), "304");
  EXPECT_EQ(ask("If-Modified-Since", before), "200 0+1000");
  EXPECT_EQ(ask("If-Modified-Since", "yesterday"), "200 0+1000");
  EXPECT_EQ(ask("If-Unmodified-Since", then), "200 0+1000");
  EXPECT_EQ(ask("If-Unmodified-Since", before), "412");
}
TEST_F(HttpAnswers, Ranges) {
  EXPECT_EQ(ask("Range", "bytes=10-19"), "206 10+10");
  EXPECT_EQ(ask("Range", "bytes=10-19", "HEAD"), "200 0+1000");
  EXPECT_EQ(ask("Range", "bytes=1000-"), "416");
  EXPECT_EQ(ask("Range", "bytes=0-1,3-4"), "200 0+1000");
  const auto ranged = [&](string_view condition) {
    return ask(array<http::header, 2>{{{"Range", "bytes=10-"}, {"If-Range", condition}}});
  };
  EXPECT_EQ(ranged("\"tag\""), "206 10+990");
  EXPECT_EQ(ranged("W/\"tag\""), "200 0+1000");
  EXPECT_EQ(ranged("\"old\""), "200 0+1000");
  EXPECT_EQ(ranged(then), "206 10+990");
  EXPECT_EQ(ranged(before), "200 0+1000");
}

TEST(HttpRange, MediaTypes) {
  EXPECT_TRUE(http::media_type_of("/a/b.HTML") == "text/html; charset=utf-8");
  EXPECT_TRUE(http::media_type_of("x.tar.gz") == "application/gzip");
  EXPECT_TRUE(http::media_type_of("dir.png/file") == "application/octet-stream");
  EXPECT_TRUE(http::media_type_of("") == "application/octet-stream");
  EXPECT_TRUE(http::media_type_of("a.") == "application/octet-stream");
}
TEST(HttpRange, Tags) {
  const auto tag = http::etag_of(0x5a3, reloco::civil_time::from_unix(0x1234, 255).value());
  EXPECT_TRUE(tag.view() == "\"5a3-1234-ff\"");
  const auto longest = http::etag_of(UINT64_MAX, reloco::civil_time::from_unix(-1, 999'999'999).value());
  EXPECT_TRUE(longest.view().ends_with("\""));
}

} // namespace
