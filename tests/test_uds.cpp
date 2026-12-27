// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/uds.hpp>

#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

namespace uds = reloco::uds;
using reloco::error;
using reloco::span;
using reloco::string_view;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
std::string hex(span<const std::byte> bytes) {
  constexpr string_view digits("0123456789abcdef");
  std::string out;
  for (const std::byte b : bytes) {
    out += digits[std::to_integer<unsigned>(b) >> 4U];
    out += digits[std::to_integer<unsigned>(b) & 15U];
  }
  return out;
}
std::string hex(const uds::message &m) { return m ? hex(*m) : "error"; }
struct RELOCO_OWNER bytes {
  explicit bytes(string_view text) {
    const std::string s = str(text);
    for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
      v.push_back(static_cast<std::byte>(std::stoi(s.substr(i, 2), nullptr, 16)));
    }
  }
  [[nodiscard]] span<const std::byte> view() const RELOCO_LIFETIMEBOUND { return {v.data(), v.size()}; }
  std::vector<std::byte> v;
};

TEST(Uds, Requests) {
  reloco::array<std::byte, 16> room{};
  const auto out = room.as_span();
  const bytes two("abcd");
  EXPECT_EQ(hex(uds::change_session(out, uds::session::extended)), "1003");
  EXPECT_EQ(hex(uds::reset(out, uds::reset_kind::hard)), "1101");
  EXPECT_EQ(hex(uds::tester_present(out)), "3e80");
  EXPECT_EQ(hex(uds::tester_present(out, true)), "3e00");
  EXPECT_EQ(hex(uds::read_data(out, 0xF190)), "22f190");
  EXPECT_EQ(hex(uds::write_data(out, 0x0102, two.view())), "2e0102abcd");
  EXPECT_EQ(hex(uds::security_seed(out, 1)), "2701");
  EXPECT_EQ(hex(uds::security_key(out, 1, two.view())), "2702abcd");
  EXPECT_EQ(hex(uds::control_routine(out, uds::routine::start, 0xFF00, two.view())), "3101ff00abcd");
  EXPECT_EQ(hex(uds::read_trouble_codes(out, 8)), "190208");
  EXPECT_EQ(hex(uds::clear_trouble_codes(out)), "14ffffff");
  EXPECT_EQ(hex(uds::request_download(out, 0x08001000, 0x200)), "3400440800100000000200");
  EXPECT_EQ(hex(uds::transfer_data(out, 1, two.view())), "3601abcd");
  EXPECT_EQ(hex(uds::transfer_exit(out)), "37");
  EXPECT_EQ(uds::write_data(out.first(4), 1, two.view()).error(), error::capacity_exceeded);
  EXPECT_EQ(uds::read_data(out.first(2), 1).error(), error::capacity_exceeded);
}

TEST(Uds, Answers) {
  const auto check = [](string_view request, string_view answer) {
    const bytes q(request);
    const bytes a(answer);
    const auto got = uds::check_answer(q.view(), a.view());
    if (got) {
      return hex(*got);
    }
    return str(got.error() == error::permission_denied ? string_view("no")
               : got.error() == error::try_again       ? string_view("wait")
                                                       : string_view("bad"));
  };
  EXPECT_EQ(check("22f190", "62f190414243"), "414243");
  EXPECT_EQ(check("22f190", "62f191414243"), "bad");
  EXPECT_EQ(check("22f190", "62f1"), "bad");
  EXPECT_EQ(check("22f190", "6ef190"), "bad");
  EXPECT_EQ(check("22f190", "7f2231"), "no");
  EXPECT_EQ(check("22f190", "7f2278"), "wait");
  EXPECT_EQ(check("22f190", "7f2e31"), "bad"); // about something else
  EXPECT_EQ(check("22f190", "7f22"), "bad");
  EXPECT_EQ(check("22f190", "7f2200"), "bad"); // refuses, but does not say so
  EXPECT_EQ(check("1003", "5003003201f4"), "003201f4");
  EXPECT_EQ(check("3e80", "7e00"), "");
  EXPECT_EQ(check("3101ff00", "7101ff0004"), "04");
  EXPECT_EQ(check("3601abcd", "7601"), "");
  EXPECT_EQ(check("14ffffff", "54"), "");
  EXPECT_EQ(check("", "54"), "bad");
  EXPECT_FALSE(uds::wants_answer(bytes("3e80").view()));
  EXPECT_TRUE(uds::wants_answer(bytes("3e00").view()));
  EXPECT_TRUE(uds::wants_answer(bytes("22f190").view())); // that is no sub-function
  EXPECT_EQ(uds::refusal_in(bytes("7f2231").view()), uds::refusal::out_of_range);
  EXPECT_EQ(uds::refusal_in(bytes("62f190").view()), uds::refusal::none);
  EXPECT_EQ(uds::block_size_in(bytes("200102").view()).value(), 0x102U);
  for (const string_view bad : {"", "00", "20", "2001", "50ffffffffff", "200002"}) {
    EXPECT_FALSE(uds::block_size_in(bytes(bad).view())) << str(bad);
  }
}

TEST(Uds, TroubleCodes) {
  const bytes all("ff03010008c1230087");
  const uds::trouble_codes codes(all.view());
  ASSERT_EQ(codes.size(), 2U);
  const auto text = [](const uds::trouble_code &c) {
    const auto t = c.text();
    return str(string_view(t.as_span()));
  };
  EXPECT_EQ(text(codes[0]), "P0301-00");
  EXPECT_EQ(codes[0].status, 8);
  EXPECT_EQ(text(codes[1]), "U0123-00");
  EXPECT_EQ(uds::trouble_codes(span<const std::byte>()).size(), 0U);
}

TEST(Uds, Device) {
  reloco::array<std::byte, 16> room{};
  const bytes vin("414243");
  auto serve = [&](string_view request) {
    const bytes q(request);
    const uds::answer_writer w(room.as_span(), q.view());
    switch (w.service()) {
    case uds::service::read_data:
      return hex(w.id() == 0xF190 ? w.finish(vin.view()) : w.refuse(uds::refusal::out_of_range));
    case uds::service::write_data:
      EXPECT_EQ(hex(w.data()), w.data().empty() ? "" : "aa");
      return hex(w.finish());
    case uds::service::routine_control:
      EXPECT_EQ(w.sub_function(), 1);
      EXPECT_EQ(w.id(), 0xFF00);
      return hex(w.finish(vin.view()));
    case uds::service::transfer_data:
    case uds::service::tester_present:
      return hex(w.finish());
    default:
      return hex(w.refuse(uds::refusal::service_not_supported));
    }
  };
  EXPECT_EQ(serve("22f190"), "62f190414243");
  EXPECT_EQ(serve("22f191"), "7f2231");
  EXPECT_EQ(serve("22f1"), "7f2213");
  EXPECT_EQ(serve("2ef190aa"), "6ef190");
  EXPECT_EQ(serve("2e"), "7f2e13");
  EXPECT_EQ(serve("3101ff0011"), "7101ff00414243");
  EXPECT_EQ(serve("3601aabb"), "7601");
  EXPECT_EQ(serve("3e00"), "7e00");
  EXPECT_EQ(serve("3e80"), "");
  EXPECT_EQ(serve("99"), "7f9911");
  EXPECT_EQ(serve(""), "7f0011");
}

} // namespace
