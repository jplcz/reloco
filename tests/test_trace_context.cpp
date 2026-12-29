// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/trace_context.hpp>

#include <string>

namespace {

using reloco::error;
using reloco::string_view;
using reloco::trace_context;

std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out += c;
  }
  return out;
}
error refused(string_view text) {
  const auto c = trace_context::parse(text);
  return c ? error{} : c.error();
}
constexpr string_view sample = "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01";

TEST(TraceContext, Text) {
  const auto c = trace_context::parse(sample);
  ASSERT_TRUE(c);
  EXPECT_TRUE(c->sampled());
  EXPECT_EQ(str(c->to_text().view()), str(sample));
  EXPECT_EQ(str(c->trace_id_text().view()), "0af7651916cd43dd8448eb211c80319c");
  EXPECT_EQ(str(c->span_id_text().view()), "b7ad6b7169203331");
  const auto later = trace_context::parse("cc-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-fe-more");
  ASSERT_TRUE(later);
  EXPECT_FALSE(later->sampled());
  EXPECT_EQ(str(later->to_text().view()), "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-02");
}

TEST(TraceContext, Refused) {
  for (const string_view text : {"", "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-0",
                                 "00-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01-x",
                                 "ff-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01",
                                 "00-00000000000000000000000000000000-b7ad6b7169203331-01",
                                 "00-0af7651916cd43dd8448eb211c80319c-0000000000000000-01",
                                 "00-0AF7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01",
                                 "00-0af7651916cd43dd8448eb211c80319c_b7ad6b7169203331-01",
                                 "00-0af7651916cd43dd8448eb211c80319g-b7ad6b7169203331-01",
                                 "cc-0af7651916cd43dd8448eb211c80319c-b7ad6b7169203331-01.x"}) {
    EXPECT_EQ(refused(text), error::bad_message) << str(text);
  }
}

TEST(TraceContext, StartAndChild) {
  reloco::splitmix64 random(7);
  const auto a = trace_context::start(random);
  const auto b = a.child(random);
  EXPECT_TRUE(a.trace_id() == b.trace_id());
  EXPECT_FALSE(a.span_id() == b.span_id());
  EXPECT_TRUE(b.sampled());
  EXPECT_FALSE(trace_context::start(random, false).sampled());
  EXPECT_FALSE(trace_context::start(random) == a);
  const auto text = b.to_text();
  const auto again = trace_context::parse(text.view());
  ASSERT_TRUE(again);
  EXPECT_TRUE(*again == b);
  EXPECT_TRUE(trace_context::from_parts(a.trace_id(), a.span_id(), true));
  const auto nothing = trace_context::from_parts(trace_context::trace_id_type{}, a.span_id(), true);
  EXPECT_EQ(nothing.error(), error::invalid_argument);
}

std::string set(string_view state, string_view key, string_view value) {
  reloco::array<char, 32> room{};
  const auto r = reloco::set_trace_state(state, key, value, room.as_span());
  if (!r) {
    EXPECT_TRUE(r.error() == error::invalid_argument || r.error() == error::capacity_exceeded);
    return r.error() == error::invalid_argument ? std::string("wrong") : std::string("full");
  }
  return str(*r);
}

TEST(TraceContext, State) {
  static_assert(reloco::find_trace_state("a=1, b@x=2 ,,c=3", "b@x") == string_view("2"));
  EXPECT_FALSE(reloco::find_trace_state("a=1", "b").has_value());
  EXPECT_FALSE(reloco::find_trace_state("", "b").has_value());
  EXPECT_EQ(set("a=1,b=2", "me", "x y"), "me=x y,a=1,b=2");
  EXPECT_EQ(set("a=1 , me=0,\tb=2", "me", "3"), "me=3,a=1,b=2");
  EXPECT_EQ(set("", "me", "3"), "me=3");
  EXPECT_EQ(set("a=1,b=123456789012345678901234567,c=3", "me", "3"), "me=3,a=1");
  EXPECT_EQ(set("", "Me", "3"), "wrong");
  EXPECT_EQ(set("", "", "3"), "wrong");
  EXPECT_EQ(set("", "me", "a,b"), "wrong");
  EXPECT_EQ(set("", "me", "a "), "wrong");
  EXPECT_EQ(set("", "me", "123456789012345678901234567890"), "full");
}

TEST(TraceContext, NotTooManyStates) {
  std::string state;
  for (int i = 0; i < 40; ++i) {
    state += "k" + std::to_string(i) + "=1,";
  }
  reloco::array<char, 512> room{};
  const auto r = reloco::set_trace_state(string_view(state), "me", "1", room.as_span());
  ASSERT_TRUE(r);
  EXPECT_TRUE(reloco::find_trace_state(*r, "k30").has_value());
  EXPECT_FALSE(reloco::find_trace_state(*r, "k31").has_value());
}

} // namespace
