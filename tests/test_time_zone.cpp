// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// time_zone.hpp, and cron.hpp with it. All zones of a system were compared with Python's zoneinfo once, by hand.

#include <reloco/array.hpp>
#include <reloco/cron.hpp>
#include <reloco/time_zone.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using reloco::civil_time;
using reloco::cron_schedule;
using reloco::cron_timer;
using reloco::error;
using reloco::local_match_kind;
using reloco::string_view;
using reloco::time_zone;

constexpr string_view warsaw = "CET-1CEST,M3.5.0,M10.5.0/3";

std::string str(string_view text) {
  std::string out;
  for (const char c : text) {
    out += c;
  }
  return out;
}
civil_time when(string_view text) {
  const auto t = civil_time::parse_rfc3339(text);
  EXPECT_TRUE(t) << str(text);
  return t ? *t : civil_time();
}
time_zone rule(string_view text) {
  const auto z = time_zone::parse(text);
  EXPECT_TRUE(z) << str(text);
  return z ? *z : time_zone();
}
std::string local(const time_zone &z, string_view t) {
  const auto l = z.to_local(when(t));
  return l ? str(l->to_rfc3339().view()) + " " + str(l->offset.name.view()) : "error";
}
std::string text_of(const reloco::optional<civil_time> &t) {
  return t.has_value() ? str(t->to_rfc3339().view()) : "never";
}

// Made by zic from these lines: changes in 1915, 1977 and 1996, and the rule of Warsaw after that.
//   Rule X 1977 only - Apr 3 0:00 1:00 S
//   Rule X 1977 only - Sep 25 1:00u 0 -
//   Rule X 1996 max - Mar lastSun 1:00u 1:00 S
//   Rule X 1996 max - Oct lastSun 1:00u 0 -
//   Zone Test/Town 1:24 - LMT 1915 Aug 5
//    1:00 X CE%sT
constexpr reloco::array<unsigned char, 190> town{
    {0x54, 0x5a, 0x69, 0x66, 0x32, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x5a, 0x69, 0x66, 0x32, 0x00,
     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
     0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x0d,
     0xff, 0xff, 0xff, 0xff, 0x99, 0xa8, 0x2a, 0xd0, 0x00, 0x00, 0x00, 0x00, 0x0d, 0xa4, 0x47, 0x70, 0x00, 0x00, 0x00,
     0x00, 0x0e, 0x8b, 0x1a, 0x10, 0x00, 0x00, 0x00, 0x00, 0x31, 0x5d, 0xd9, 0x10, 0x02, 0x01, 0x02, 0x01, 0x00, 0x00,
     0x13, 0xb0, 0x00, 0x00, 0x00, 0x00, 0x1c, 0x20, 0x01, 0x04, 0x00, 0x00, 0x0e, 0x10, 0x00, 0x09, 0x4c, 0x4d, 0x54,
     0x00, 0x43, 0x45, 0x53, 0x54, 0x00, 0x43, 0x45, 0x54, 0x00, 0x0a, 0x43, 0x45, 0x54, 0x2d, 0x31, 0x43, 0x45, 0x53,
     0x54, 0x2c, 0x4d, 0x33, 0x2e, 0x35, 0x2e, 0x30, 0x2c, 0x4d, 0x31, 0x30, 0x2e, 0x35, 0x2e, 0x30, 0x2f, 0x33, 0x0a}};

std::vector<std::byte> file() {
  std::vector<std::byte> out;
  for (const unsigned char c : town) {
    out.push_back(static_cast<std::byte>(c));
  }
  return out;
}
reloco::span<const std::byte> in(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

TEST(TimeZone, FollowsARule) {
  const time_zone z = rule(warsaw);
  EXPECT_EQ(local(z, "2026-12-26T17:21:14Z"), "2026-12-26T18:21:14+01:00 CET");
  EXPECT_EQ(local(z, "2026-07-01T12:00:00Z"), "2026-07-01T14:00:00+02:00 CEST");
  EXPECT_EQ(local(z, "2027-03-28T00:59:59Z"), "2027-03-28T01:59:59+01:00 CET");
  EXPECT_EQ(local(z, "2027-03-28T01:00:00Z"), "2027-03-28T03:00:00+02:00 CEST");
  EXPECT_EQ(local(z, "2027-10-31T00:59:59Z"), "2027-10-31T02:59:59+02:00 CEST");
  EXPECT_EQ(local(z, "2027-10-31T01:00:00Z"), "2027-10-31T02:00:00+01:00 CET");
  EXPECT_EQ(local(z, "2026-12-31T23:30:00.25Z"), "2027-01-01T00:30:00.250+01:00 CET");
  EXPECT_EQ(text_of(z.next_change(when("2027-01-01T00:00:00Z"))), "2027-03-28T01:00:00Z");
  EXPECT_EQ(text_of(z.next_change(when("2027-03-28T01:00:00Z"))), "2027-10-31T01:00:00Z");
  const auto p = z.period_at(when("2027-06-01T00:00:00Z"));
  EXPECT_EQ(text_of(p.begin), "2027-03-28T01:00:00Z");
  EXPECT_TRUE(p.offset.is_daylight);
}

TEST(TimeZone, KnowsAllFormsOfARule) {
  EXPECT_EQ(local(rule("UTC0"), "2027-01-01T00:00:00Z"), "2027-01-01T00:00:00+00:00 UTC");
  EXPECT_EQ(local(time_zone(), "2027-01-01T00:00:00Z"), "2027-01-01T00:00:00+00:00 UTC");
  EXPECT_EQ(local(rule("<+0545>-5:45"), "2027-01-01T00:00:00Z"), "2027-01-01T05:45:00+05:45 +0545");
  EXPECT_EQ(local(rule("<-03>3"), "2027-01-01T00:00:00Z"), "2026-12-31T21:00:00-03:00 -03");
  // Summer in the south: it goes over the new year.
  const time_zone sydney = rule("AEST-10AEDT,M10.1.0,M4.1.0/3");
  EXPECT_EQ(local(sydney, "2027-01-01T00:00:00Z"), "2027-01-01T11:00:00+11:00 AEDT");
  EXPECT_EQ(local(sydney, "2027-07-01T00:00:00Z"), "2027-07-01T10:00:00+10:00 AEST");
  // Half an hour of summer time, and a winter that is set back from a standard of summer.
  EXPECT_EQ(local(rule("<+1030>-10:30<+11>-11,M10.1.0,M4.1.0"), "2027-01-01T00:00:00Z"),
            "2027-01-01T11:00:00+11:00 +11");
  EXPECT_EQ(local(rule("IST-1GMT0,M10.5.0,M3.5.0/1"), "2027-01-01T00:00:00Z"), "2027-01-01T00:00:00+00:00 GMT");
  // Hours before the day and after it.
  const time_zone nuuk = rule("<-02>2<-01>,M3.5.0/-1,M10.5.0/0");
  EXPECT_EQ(text_of(nuuk.next_change(when("2027-01-01T00:00:00Z"))), "2027-03-28T01:00:00Z");
  const time_zone gaza = rule("EET-2EEST,M3.4.4/50,M10.4.4/50");
  EXPECT_EQ(text_of(gaza.next_change(when("2027-01-01T00:00:00Z"))), "2027-03-27T00:00:00Z");
  // Days of the year: J60 is always March 1, and 59 is so only in some years.
  EXPECT_EQ(text_of(rule("AAA0BBB,J60/0,J300").next_change(when("2028-01-01T00:00:00Z"))), "2028-03-01T00:00:00Z");
  EXPECT_EQ(text_of(rule("AAA0BBB,J60/0,J300").next_change(when("2027-01-01T00:00:00Z"))), "2027-03-01T00:00:00Z");
  EXPECT_EQ(text_of(rule("AAA0BBB,59/0,J300").next_change(when("2028-01-01T00:00:00Z"))), "2028-02-29T00:00:00Z");
  // How a file says that it is summer all year.
  const time_zone always = rule("XXX3EDT4,0/0,J365/23");
  EXPECT_EQ(local(always, "2027-01-01T03:30:00Z"), "2026-12-31T23:30:00-04:00 EDT");
  EXPECT_FALSE(always.next_change(when("2027-01-01T00:00:00Z")).has_value());
}

TEST(TimeZone, RefusesWhatIsNoRule) {
  for (const string_view text : {"",
                                 "CE-1",
                                 "CET",
                                 "CET-25",
                                 "CET-1:60",
                                 "CET-1:",
                                 "CET-1CEST",
                                 "CET-1CEST,M3.5.0",
                                 "CET-1CEST,M13.5.0,M10.5.0",
                                 "CET-1CEST,M0.5.0,M10.5.0",
                                 "CET-1CEST,M3.6.0,M10.5.0",
                                 "CET-1CEST,M3.0.0,M10.5.0",
                                 "CET-1CEST,M3.5.7,M10.5.0",
                                 "CET-1CEST,M3.5.0,M10.5.0/",
                                 "CET-1CEST,M3.5.0,M10.5.0/168",
                                 "CET-1CEST,M3.5.0,M10.5.0x",
                                 "<+05-5",
                                 "<+0>-5",
                                 "CET-1CEST,J0,J300",
                                 "CET-1CEST,J1,J366",
                                 "CET-1CEST,M3.5,M10.5.0",
                                 "Europe/Warsaw",
                                 " CET-1",
                                 "ABCDEFGHIJKLMNOP0"}) {
    const auto z = time_zone::parse(text);
    ASSERT_FALSE(z) << str(text);
    EXPECT_EQ(z.error(), error::invalid_argument);
  }
  EXPECT_TRUE(reloco::from_str<time_zone>(warsaw));
}

TEST(TimeZone, FindsAWallTime) {
  const time_zone z = rule(warsaw);
  const auto find = [&z](string_view wall) {
    const auto m = z.find(when(wall));
    EXPECT_TRUE(m);
    return m ? *m : reloco::local_match();
  };
  auto m = find("2027-01-01T12:00:00Z");
  EXPECT_EQ(m.kind, local_match_kind::once);
  EXPECT_EQ(m.first, when("2027-01-01T11:00:00Z"));
  EXPECT_EQ(m.last, m.first);
  m = find("2027-03-28T02:30:00.5Z");
  EXPECT_EQ(m.kind, local_match_kind::skipped);
  EXPECT_EQ(m.first, when("2027-03-28T01:30:00.5Z"));
  m = find("2027-10-31T02:30:00Z");
  EXPECT_EQ(m.kind, local_match_kind::twice);
  EXPECT_EQ(m.first, when("2027-10-31T00:30:00Z"));
  EXPECT_EQ(m.last, when("2027-10-31T01:30:00Z"));
  // The ends of both hours.
  EXPECT_EQ(find("2027-03-28T01:59:59Z").kind, local_match_kind::once);
  EXPECT_EQ(find("2027-03-28T02:00:00Z").kind, local_match_kind::skipped);
  EXPECT_EQ(find("2027-03-28T02:59:59Z").kind, local_match_kind::skipped);
  EXPECT_EQ(find("2027-03-28T03:00:00Z").kind, local_match_kind::once);
  EXPECT_EQ(find("2027-10-31T01:59:59Z").kind, local_match_kind::once);
  EXPECT_EQ(find("2027-10-31T02:00:00Z").kind, local_match_kind::twice);
  EXPECT_EQ(find("2027-10-31T03:00:00Z").kind, local_match_kind::once);
  // The ends of the calendar.
  EXPECT_EQ(z.find(when("0000-01-01T00:00:00Z")).error(), error::out_of_range);
  EXPECT_EQ(z.to_local(when("9999-12-31T23:30:00Z")).error(), error::out_of_range);
}

TEST(TimeZone, ReadsAFile) {
  const auto bytes = file();
  const auto z = time_zone::from_tzif(in(bytes));
  ASSERT_TRUE(z);
  EXPECT_EQ(local(*z, "1900-01-01T00:00:00Z"), "1900-01-01T01:24:00+01:24 LMT");
  EXPECT_EQ(local(*z, "1915-08-04T22:35:59Z"), "1915-08-04T23:59:59+01:24 LMT");
  EXPECT_EQ(local(*z, "1915-08-04T22:36:00Z"), "1915-08-04T23:36:00+01:00 CET");
  EXPECT_EQ(local(*z, "1977-06-01T00:00:00Z"), "1977-06-01T02:00:00+02:00 CEST");
  EXPECT_EQ(local(*z, "1990-06-01T00:00:00Z"), "1990-06-01T01:00:00+01:00 CET");
  EXPECT_EQ(local(*z, "2027-06-01T00:00:00Z"), "2027-06-01T02:00:00+02:00 CEST") << "by the rule at its end";
  EXPECT_FALSE(z->period_at(when("1900-01-01T00:00:00Z")).begin.has_value());
  EXPECT_EQ(text_of(z->next_change(when("1900-01-01T00:00:00Z"))), "1915-08-04T22:36:00Z");
  EXPECT_EQ(text_of(z->next_change(when("1977-10-01T00:00:00Z"))), "1996-03-31T01:00:00Z");
  EXPECT_EQ(text_of(z->next_change(when("1996-04-01T00:00:00Z"))), "1996-10-27T01:00:00Z");
}

TEST(TimeZone, RefusesDamagedFiles) {
  const auto good = file();
  for (std::size_t n = 0; n < good.size(); ++n) {
    EXPECT_FALSE(time_zone::from_tzif(in(good).first(n))) << n;
  }
  const auto with = [&good](std::size_t at, unsigned char value) {
    auto bad = good;
    bad.at(at) = static_cast<std::byte>(value);
    const auto z = time_zone::from_tzif(in(bad));
    auto e = error::timed_out;
    if (!z) {
      e = z.error();
    }
    return e;
  };
  const std::size_t second = 44 + 7; // the header that counts
  EXPECT_EQ(with(0, 'X'), error::bad_message);
  EXPECT_EQ(with(second, 'X'), error::bad_message);
  EXPECT_EQ(with(second + 31, 1), error::unsupported_operation) << "leap seconds";
  EXPECT_EQ(with(second + 39, 0), error::bad_message) << "no type at all";
  EXPECT_EQ(with(second + 32, 0xFF), error::bad_message) << "more than there can be";
  const std::size_t body = second + 44;
  EXPECT_EQ(with(body + 8, 0xFF), error::bad_message) << "not in order";
  EXPECT_EQ(with(body + 32, 3), error::bad_message) << "no such type";
  EXPECT_EQ(with(body + 36, 0x7F), error::bad_message) << "years from UTC";
  EXPECT_EQ(with(body + 36 + 4, 2), error::bad_message);
  EXPECT_EQ(with(body + 36 + 5, 99), error::bad_message) << "no such name";
  EXPECT_EQ(with(good.size() - 2, 'x'), error::bad_message) << "its rule";
}

// A minute at a time, with what the documentation says: what is left out is done when clocks are set, and what comes
// twice is done once; unless the hours are any.
std::vector<civil_time> by_hand(string_view schedule, const time_zone &z, civil_time from, int minutes) {
  const auto plan = cron_schedule::parse(schedule).value();
  const auto space = schedule.find(' ');
  const bool is_any = space != string_view::npos && schedule.substr(space).starts_with(" *");
  std::vector<civil_time> out;
  std::int64_t latest = from.unix_seconds() + z.at(from).seconds;
  for (int i = 1; i <= minutes; ++i) {
    const auto t = civil_time::from_unix(from.unix_seconds() + std::int64_t{i} * 60).value();
    const std::int64_t wall = t.unix_seconds() + z.at(t).seconds;
    bool due = false;
    if (is_any) {
      due = plan.matches(civil_time::from_unix(wall).value());
    } else {
      for (std::int64_t w = latest + 60; w <= wall; w += 60) {
        due = due || plan.matches(civil_time::from_unix(w).value());
      }
    }
    latest = std::max(latest, wall);
    if (due) {
      out.push_back(t);
    }
  }
  return out;
}

TEST(CronTimeZone, FollowsClocksThatAreSet) {
  for (const string_view zone :
       {warsaw, string_view("AEST-10AEDT,M10.1.0,M4.1.0/3"), string_view("<+1030>-10:30<+11>-11,M10.1.0,M4.1.0"),
        string_view("<-02>2<-01>,M3.5.0/-1,M10.5.0/0"), string_view("IST-1GMT0,M10.5.0,M3.5.0/1")}) {
    const time_zone z = rule(zone);
    auto change = z.next_change(when("2027-01-01T00:00:00Z"));
    for (int k = 0; k < 2; ++k, change = z.next_change(*change)) {
      ASSERT_TRUE(change.has_value());
      const auto from = civil_time::from_unix(change->unix_seconds() - 30 * 3600).value();
      for (const string_view s :
           {"30 2 * * *", "0 3 * * *", "0 2 * * *", "59 1 * * *", "*/15 * * * *", "0 */2 * * *", "*/20 1-3 * * *",
            "0 0 * * *", "30 23 * * sun", "10 2 * * sun", "45 22,23,0,1 * * *"}) {
        const auto plan = cron_schedule::parse(s).value();
        std::vector<civil_time> found;
        const auto end = civil_time::from_unix(from.unix_seconds() + 60 * 3600).value();
        for (auto t = plan.next_after(from, z); t.has_value() && *t <= end; t = plan.next_after(*t, z)) {
          EXPECT_TRUE(plan.matches(*t, z));
          found.push_back(*t);
        }
        EXPECT_EQ(found, by_hand(s, z, from, 3600)) << str(zone) << ": " << str(s);
      }
    }
  }
}

TEST(CronTimeZone, GoesOnForYears) {
  const time_zone z = rule(warsaw);
  const auto leap = cron_schedule::parse("0 12 29 2 *").value();
  EXPECT_EQ(text_of(leap.next_after(when("2097-01-01T00:00:00Z"), z)), "2104-02-29T11:00:00Z");
  const auto daily = cron_schedule::parse("@daily").value();
  EXPECT_EQ(text_of(daily.next_after(when("9999-12-31T12:00:00Z"), z)), "never");
  EXPECT_FALSE(daily.matches(when("2027-01-01T00:00:00Z"), z));
  EXPECT_TRUE(daily.matches(when("2026-12-31T23:00:00Z"), z));
}

TEST(CronTimeZone, TimersUseIt) {
  const time_zone z = rule(warsaw);
  cron_timer job(cron_schedule::parse("30 2 * * *").value(), when("2027-03-27T12:00:00Z"), z);
  EXPECT_EQ(text_of(job.next()), "2027-03-28T01:00:00Z") << "2:30 is left out";
  EXPECT_FALSE(job.take(when("2027-03-28T00:59:59Z")).has_value());
  EXPECT_EQ(text_of(job.take(when("2027-03-28T01:00:05Z"))), "2027-03-28T01:00:00Z");
  EXPECT_EQ(text_of(job.next()), "2027-03-29T00:30:00Z");
  job.set_utc_offset(0, when("2027-03-28T01:00:05Z"));
  EXPECT_EQ(text_of(job.next()), "2027-03-28T02:30:00Z");
}

} // namespace
