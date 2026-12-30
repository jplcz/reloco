// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// civil_time.hpp

#include <gtest/gtest.h>

#include <reloco/civil_time.hpp>

#include <string>
#include <utility>

namespace {

using reloco::civil_time;
using reloco::error;
using reloco::result;
using reloco::string_view;

std::string str(string_view s) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    return std::string(s.begin(), s.end());
  }
}

/** The value of @p r, which has one. */
template <typename T> T get(result<T> r) {
  EXPECT_TRUE(r);
  return std::move(*r);
}

static_assert(civil_time().weekday() == reloco::weekday::thursday);

TEST(CivilTimeTest, FixedPoints) {
  EXPECT_EQ(get(civil_time::from_parts(1970, 1, 1)).unix_seconds(), 0);
  EXPECT_EQ(get(civil_time::from_parts(2000, 2, 29, 12)).unix_seconds(), 951'825'600);
}

TEST(CivilTimeTest, EveryDay) { // of all years, against a plain count
  std::int64_t seconds = get(civil_time::from_parts(0, 1, 1)).unix_seconds();
  EXPECT_EQ(seconds, -62'167'219'200);
  unsigned weekday = 6;
  for (int year = 0; year <= 9999; ++year) {
    for (unsigned month = 1; month <= 12; ++month) {
      for (unsigned day = 1; day <= civil_time::days_in_month(year, month); ++day) {
        const auto t = civil_time::from_unix(seconds + 86'399);
        ASSERT_TRUE(t);
        ASSERT_TRUE(t->year() == year && t->month() == month && t->day() == day && t->hour() == 23 &&
                    t->minute() == 59 && t->second() == 59 && static_cast<unsigned>(t->weekday()) == weekday)
            << year << '-' << month << '-' << day;
        ASSERT_EQ(get(civil_time::from_parts(year, month, day)).unix_seconds(), seconds);
        seconds += 86'400;
        weekday = (weekday + 1) % 7;
      }
    }
  }
  EXPECT_EQ(civil_time::from_unix(seconds).error(), error::out_of_range); // the year 10000
  EXPECT_EQ(civil_time::from_unix(-62'167'219'201).error(), error::out_of_range);
}

TEST(CivilTimeTest, NoSuchTime) {
  EXPECT_EQ(civil_time::from_parts(2026, 2, 29).error(), error::invalid_argument);
  EXPECT_TRUE(civil_time::from_parts(2000, 2, 29));
  EXPECT_FALSE(civil_time::from_parts(1900, 2, 29));
  EXPECT_FALSE(civil_time::from_parts(2026, 13, 1) || civil_time::from_parts(2026, 0, 1) ||
               civil_time::from_parts(2026, 1, 0) || civil_time::from_parts(2026, 1, 1, 24) ||
               civil_time::from_parts(-1, 1, 1) || civil_time::from_parts(2026, 1, 1, 0, 0, 0, 1'000'000'000));
}

std::string through(reloco::string_view text) {
  const auto t = civil_time::parse_rfc3339(text);
  return t ? str(t->to_rfc3339().view()) : "failed";
}

TEST(CivilTimeTest, Rfc3339) {
  EXPECT_EQ(through("2026-12-26T17:21:14Z"), "2026-12-26T17:21:14Z");
  EXPECT_EQ(through("2026-12-26 18:21:14.5+01:00"), "2026-12-26T17:21:14.500Z");
  EXPECT_EQ(through("2026-12-31t23:30:00-00:45"), "2027-01-01T00:15:00Z");
  EXPECT_EQ(through("1985-04-12T23:20:50.520001z"), "1985-04-12T23:20:50.520001Z");
  EXPECT_EQ(through("1985-04-12T23:20:50.1234567899Z"), "1985-04-12T23:20:50.123456789Z");
  EXPECT_EQ(through("1990-12-31T23:59:60Z"), "1991-01-01T00:00:00Z"); // a leap second
  EXPECT_EQ(through("1990-12-31T15:59:60-08:00"), "1991-01-01T00:00:00Z");
  EXPECT_EQ(through("0000-01-01T00:00:00Z"), "0000-01-01T00:00:00Z");
  for (const char *bad :
       {"", "2026-12-26", "2026-12-26T17:21Z", "2026-12-26T17:21:14", "2026-12-26T17:21:14.Z", "2026-12-26T17:21:14Zx",
        "2026-12-26T17:21:14+1:00", "2026-12-26T17:21:14+24:00", "2026-12-26T17:21:14+0100", "2026-02-30T00:00:00Z",
        "26-12-26T17:21:14Z", "2026-12-26T12:00:60Z", "2026-12-26T17:21:61Z", "2026-12-26X17:21:14Z",
        "0000-01-01T00:00:00+01:00", "9999-12-31T23:59:59-01:00", "+026-12-26T17:21:14Z"}) {
    EXPECT_EQ(through(bad), "failed") << bad;
  }
  EXPECT_EQ(get(reloco::from_str<civil_time>("1970-01-02T00:00:00Z")).unix_seconds(), 86'400);
}

TEST(CivilTimeTest, HttpDate) { // the examples of RFC 9110
  const auto want = civil_time::from_parts(1994, 11, 6, 8, 49, 37);
  ASSERT_TRUE(want);
  EXPECT_EQ(str(want->to_http_date().view()), "Sun, 06 Nov 1994 08:49:37 GMT");
  for (reloco::string_view text :
       {"Sun, 06 Nov 1994 08:49:37 GMT", "Sunday, 06-Nov-94 08:49:37 GMT", "Sun Nov  6 08:49:37 1994"}) {
    const auto t = civil_time::parse_http_date(text);
    ASSERT_TRUE(t) << text.to_std();
    EXPECT_EQ(*t, *want) << text.to_std();
  }
  EXPECT_EQ(get(civil_time::parse_http_date("Wed Nov 16 08:49:37 1994")).day(), 16U);
  EXPECT_EQ(get(civil_time::parse_http_date("Saturday, 26-Dec-26 08:49:37 GMT")).year(), 2026);
  for (const char *bad : {"", "Mon, 06 Nov 1994 08:49:37 GMT", "Sun, 6 Nov 1994 08:49:37 GMT",
                          "Sun, 06 Nov 1994 08:49:37", "Sun, 06 Nov 1994 08:49:37 UTC", "Sun, 06 nov 1994 08:49:37 GMT",
                          "Sun, 06-Nov-94 08:49:37 GMT", "Sun", "Sunday", "Xyz, 06 Nov 1994 08:49:37 GMT"}) {
    EXPECT_FALSE(civil_time::parse_http_date(bad)) << bad;
  }
}

TEST(CivilTimeTest, Now) {
  const auto now = civil_time::now();
  ASSERT_TRUE(now);
  EXPECT_GT(now->year(), 2025);
  EXPECT_LE(*now, get(civil_time::now()));
}

} // namespace
