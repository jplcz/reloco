// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/qpack.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>

namespace {

namespace http = reloco::http;
namespace qpack = reloco::qpack;
using reloco::error;
using reloco::span;

struct reader {
  reloco::array<char, 512> text{};
  reloco::array<http::header, 8> list{};
  reloco::result<http::header_list> read(span<const std::byte> block) RELOCO_LIFETIMEBOUND {
    return qpack::decode(block, text.as_span(), list.as_span());
  }
};
template <std::size_t N> reloco::array<std::byte, N> bytes(const reloco::array<int, N> &v) {
  reloco::array<std::byte, N> b{};
  for (std::size_t i = 0; i < N; ++i) {
    b[i] = static_cast<std::byte>(v[i]);
  }
  return b;
}

TEST(Qpack, ExampleOfTheStandard) { // RFC 9204, B.1
  const auto b = bytes<15>({0x00, 0x00, 0x51, 0x0b, 0x2f, 0x69, 0x6e, 0x64, 0x65, 0x78, 0x2e, 0x68, 0x74, 0x6d, 0x6c});
  reader r;
  const auto h = r.read(b.as_span());
  ASSERT_TRUE(h);
  ASSERT_EQ(h->all().size(), 1U);
  EXPECT_EQ(h->all()[0].name, ":path");
  EXPECT_EQ(h->all()[0].value, "/index.html");
}

TEST(Qpack, WhatWasWrittenIsRead) {
  const reloco::array<http::header, 2> first{{{":method", "GET"}, {":path", "/a?b=c"}}};
  const reloco::array<http::header, 5> rest{{{"x-frame-options", "sameorigin"}, // the last one of the table
                                             {"x-frame-options", "other"},
                                             {"authorization", "secret"},
                                             {"x-one-with-a-long-name", "~~~~"}, // is shorter without a code
                                             {"empty", ""}}};
  reloco::array<std::byte, 256> room{};
  const auto n = qpack::encode(first.as_span(), rest.as_span(), room.as_span());
  ASSERT_TRUE(n);
  EXPECT_LE(*n, 2 + qpack::section_size(first.as_span()) + qpack::section_size(rest.as_span()));
  reader r;
  const auto h = r.read(room.as_span().first(*n));
  ASSERT_TRUE(h);
  ASSERT_EQ(h->all().size(), 7U);
  for (std::size_t i = 0; i < 7; ++i) {
    const http::header want = i < 2 ? first[i] : rest[i - 2];
    EXPECT_EQ(h->all()[i].name, want.name);
    EXPECT_EQ(h->all()[i].value, want.value);
  }
  for (std::size_t less = 0; less < *n; ++less) {
    EXPECT_EQ(qpack::encode(first.as_span(), rest.as_span(), room.as_span().first(less)).error(),
              error::capacity_exceeded);
  }
}

TEST(Qpack, RefusesWhatNeedsATable) {
  reader r;
  EXPECT_EQ(r.read(bytes<3>({0x02, 0x00, 0x80}).as_span()).error(), error::bad_message); // needs one entry
  EXPECT_EQ(r.read(bytes<3>({0x00, 0x00, 0x80}).as_span()).error(), error::bad_message); // of the table
  EXPECT_EQ(r.read(bytes<3>({0x00, 0x00, 0x10}).as_span()).error(), error::bad_message);
  EXPECT_EQ(r.read(bytes<4>({0x00, 0x00, 0x40, 0x00}).as_span()).error(), error::bad_message);
  EXPECT_EQ(r.read(bytes<3>({0x00, 0x80, 0xC1}).as_span()).error(), error::bad_message);       // counted from before it
  EXPECT_EQ(r.read(bytes<4>({0x00, 0x00, 0xFF, 0x24}).as_span()).error(), error::bad_message); // number 99
  EXPECT_FALSE(r.read(bytes<1>({0x00}).as_span()));
  const auto last = r.read(bytes<4>({0x00, 0x00, 0xFF, 0x23}).as_span());
  ASSERT_TRUE(last);
  EXPECT_EQ(last->all()[0].value, "sameorigin");
}

TEST(Qpack, NoRoom) {
  reader r;
  reloco::array<std::byte, 11> many{};
  for (std::size_t i = 2; i < many.size(); ++i) {
    many[i] = std::byte{0xC1};
  }
  EXPECT_TRUE(r.read(many.as_span().first(10)));
  EXPECT_EQ(r.read(many.as_span()).error(), error::capacity_exceeded);
}

} // namespace
