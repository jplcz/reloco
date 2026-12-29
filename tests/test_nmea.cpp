// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/nmea.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::string_view;
namespace nmea = reloco::nmea;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}

constexpr string_view gga = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
constexpr string_view rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";

TEST(Nmea, Sentence) {
  const auto s = nmea::sentence::parse(gga);
  ASSERT_TRUE(s);
  EXPECT_EQ(str(s->name()), "GPGGA");
  EXPECT_EQ(str(s->talker()), "GP");
  EXPECT_EQ(str(s->type()), "GGA");
  EXPECT_EQ(s->size(), 14U);
  EXPECT_EQ(str(s->field(1)), "123519");
  EXPECT_EQ(str(s->field(14)), "");
  EXPECT_EQ(str(s->field(15)), "");
  const auto maker = nmea::sentence::parse("$PMTK,1");
  ASSERT_TRUE(maker);
  EXPECT_EQ(str(maker->type()), "PMTK");
  EXPECT_EQ(str(maker->talker()), "P");
  EXPECT_FALSE(maker->packed());
  for (const string_view text : {"", "$", "$,1", "GPGGA", "$GPGGA*00", "$GPGGA*5", "$GPGGA*5X", "$GP$GA", "$GPG\tA"}) {
    const auto wrong = nmea::sentence::parse(text);
    ASSERT_FALSE(wrong) << str(text);
    EXPECT_EQ(wrong.error(), error::bad_message);
  }
}

TEST(Nmea, Fix) {
  const auto s = nmea::sentence::parse(gga);
  ASSERT_TRUE(s);
  const auto f = nmea::fix::read(*s);
  ASSERT_TRUE(f);
  EXPECT_EQ(f->time, (12 * 3600 + 35 * 60 + 19) * 1000U);
  EXPECT_EQ(f->position, (nmea::coordinates{481'173'000, 115'166'667}));
  EXPECT_EQ(f->quality, nmea::quality::gps);
  EXPECT_EQ(f->satellites, 8);
  EXPECT_EQ(f->dilution, 90);
  EXPECT_EQ(f->altitude, 545'400);
  EXPECT_EQ(f->separation, 46'900);
  EXPECT_EQ(nmea::motion::read(*s).error(), error::invalid_argument);

  const auto lost = nmea::sentence::parse("$GNGGA,,,,,,0,00,,,M,,M,,");
  ASSERT_TRUE(lost);
  const auto none = nmea::fix::read(*lost);
  ASSERT_TRUE(none);
  EXPECT_FALSE(none->position.has_value() || none->time.has_value() || none->altitude.has_value());
  EXPECT_EQ(none->quality, nmea::quality::none);
}

TEST(Nmea, Motion) {
  const auto s = nmea::sentence::parse(rmc);
  ASSERT_TRUE(s);
  const auto m = nmea::motion::read(*s);
  ASSERT_TRUE(m);
  EXPECT_TRUE(m->valid);
  ASSERT_TRUE(m->time.has_value());
  EXPECT_EQ(str(m->time->to_rfc3339().view()), "1994-03-23T12:35:19Z");
  EXPECT_EQ(m->speed, 22'400);
  EXPECT_EQ(m->course, 8'440);
  const auto south = nmea::sentence::parse("$GNRMC,235960.50,V,3351.5,S,15112.6,W,,,311216,,,N");
  ASSERT_TRUE(south);
  const auto w = nmea::motion::read(*south);
  ASSERT_TRUE(w);
  EXPECT_FALSE(w->valid);
  EXPECT_EQ(w->position, (nmea::coordinates{-338'583'333, -1'512'100'000}));
  ASSERT_TRUE(w->time.has_value());
  EXPECT_EQ(str(w->time->to_rfc3339().view()), "2017-01-01T00:00:00.500Z");
  EXPECT_FALSE(w->speed.has_value());
}

TEST(Nmea, NoSense) {
  for (const string_view text :
       {"$GPGGA,256000,,,,,0", "$GPGGA,126000,,,,,0", "$GPGGA,,4860.0,N,01131.0,E,1", "$GPGGA,,9000.1,N,01131.0,E,1",
        "$GPGGA,,4807.0,X,01131.0,E,1", "$GPGGA,,4807.0,N,,E,1", "$GPGGA,,4807.0,N,18000.1,E,1",
        "$GPGGA,,4807.0,N,-1131.0,E,1", "$GPGGA,,,,,,9", "$GPGGA,,,,,,0,256", "$GPGGA,,,,,,0,1,1.2.3",
        "$GPGGA,,,,,,0,1,1,99999999999999999999"}) {
    const auto s = nmea::sentence::parse(text);
    ASSERT_TRUE(s);
    const auto f = nmea::fix::read(*s);
    ASSERT_FALSE(f) << str(text);
    EXPECT_EQ(f.error(), error::bad_message);
  }
  const auto s = nmea::sentence::parse("$GPRMC,123519,A,,,,,,,310294,,");
  ASSERT_TRUE(s);
  EXPECT_FALSE(nmea::motion::read(*s));
}

TEST(Nmea, Decimals) {
  const auto read = [](string_view text, unsigned decimals) {
    const auto v = nmea::read_decimal(text, decimals);
    return v ? *v : -999;
  };
  EXPECT_EQ(read("12.345", 2), 1234);
  EXPECT_EQ(read("-0.5", 3), -500);
  EXPECT_EQ(read(".5", 1), 5);
  EXPECT_EQ(read("7", 0), 7);
  EXPECT_EQ(read("7.", 1), 70);
  EXPECT_EQ(read("", 0), -999);
  EXPECT_EQ(read(".", 0), -999);
  EXPECT_EQ(read("-", 0), -999);
  EXPECT_EQ(read("1e5", 0), -999);
  EXPECT_EQ(read("1.99999999999999999999999999", 1), 19);
}

TEST(Nmea, Receiver) {
  nmea::receiver<> in;
  std::string line = "9,M,,*47\r\n" + str(gga) + "\r\n$GPGGA,1$" + str(rmc.substr(1)) + "\n$GPGGA*00\r\n$" +
                     std::string(90, 'x') + "\r\n" + str(gga);
  std::vector<std::string> got;
  for (const char c : line) {
    if (const auto s = in.push(c)) {
      got.push_back(str(s->type()));
    }
  }
  EXPECT_EQ(got, (std::vector<std::string>{"GGA", "RMC", "GGA"}));
  EXPECT_EQ(in.errors(), 3U);
}

TEST(Nmea, Writer) {
  reloco::array<char, nmea::max_size> room{};
  nmea::writer w(room.as_span(), "PMTK220");
  w.field(200);
  const auto text = w.finish();
  ASSERT_TRUE(text);
  EXPECT_EQ(str(*text), "$PMTK220,200*2C\r\n");
  nmea::writer all(room.as_span(), "IIXXX");
  all.field(-1234, 2).field(5, 3).field(0).field("").field("a b").field(INT64_MIN);
  const auto long_one = all.finish();
  ASSERT_TRUE(long_one);
  EXPECT_EQ(str(long_one->substr(0, long_one->size() - 5)), "$IIXXX,-12.34,0.005,0,,a b,-9223372036854775808");
  EXPECT_TRUE(nmea::sentence::parse(*long_one));
  nmea::writer wrong(room.as_span(), "IIXXX");
  EXPECT_EQ(wrong.field("a,b").finish().error(), error::invalid_argument);
  nmea::writer small(room.as_span().first(10), "IIXXX");
  EXPECT_EQ(small.finish().error(), error::capacity_exceeded);
  nmea::writer enough(room.as_span().first(11), "IIXXX");
  EXPECT_TRUE(enough.finish());
}

} // namespace
