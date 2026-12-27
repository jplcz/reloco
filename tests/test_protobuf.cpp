// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/allocator.hpp>
#include <reloco/protobuf.hpp>

#include <vector>

namespace protobuf_tests {

using reloco::error;
using reloco::span;
using bytes = std::vector<unsigned>;

enum class color : std::int8_t { none = 0, red = 1, odd = -1 };

struct point {
  std::int32_t x{0};
  std::int32_t y{0};
};
RELOCO_PROTO_FIELDS(point, (1, x), (2, y))

struct everything {
  std::uint32_t small{0};
  std::int64_t large{0};
  bool flag{false};
  color paint{color::none};
  reloco::proto_sint<std::int32_t> zigzag{};
  reloco::proto_fixed<std::uint32_t> four{};
  reloco::proto_fixed<std::int64_t> eight{};
  reloco::proto_float single{};
  reloco::proto_double twice{};
  reloco::string name{};
  reloco::inline_string<8> tag{};
  reloco::vector<std::byte> blob{};
  point where{};
  reloco::optional<std::uint32_t> perhaps{};
  reloco::vector<std::int32_t> numbers{};
  reloco::vector<reloco::string> words{};
  reloco::vector<point> path{};
  reloco::vector<reloco::proto_fixed<std::uint32_t>> fixed{};
};
RELOCO_PROTO_FIELDS(everything, (1, small), (2, large), (3, flag), (4, paint), (5, zigzag), (6, four), (7, eight),
                    (8, single), (9, twice), (10, name), (11, tag), (12, blob), (13, where), (14, perhaps),
                    (15, numbers), (16, words), (17, path), (1000, fixed))

reloco::string text(reloco::string_view v) {
  auto made = reloco::string::try_create(v);
  EXPECT_TRUE(made);
  return made ? std::move(*made) : reloco::string();
}

struct views {
  reloco::string_view text{};
  span<const std::byte> data{};
};
RELOCO_PROTO_FIELDS(views, (10, text), (12, data))

struct wire {
  explicit wire(const bytes &v) : size(v.size()) {
    for (std::size_t i = 0; i < v.size(); ++i) {
      data[i] = static_cast<std::byte>(v.at(i));
    }
  }
  [[nodiscard]] span<const std::byte> get() const RELOCO_LIFETIMEBOUND { return data.as_span().first(size); }
  reloco::array<std::byte, 512> data{};
  std::size_t size;
};
template <typename T> bytes written(const T &v) {
  reloco::array<std::byte, 512> room{};
  const auto n = reloco::write_proto(v, room.as_span());
  EXPECT_TRUE(n);
  EXPECT_EQ(n.value_or(0), reloco::proto_size(v));
  bytes out;
  for (const std::byte b : span<const std::byte>(room.as_span()).first(n.value_or(0))) {
    out.push_back(std::to_integer<unsigned>(b));
  }
  return out;
}
template <typename T> reloco::result<void> read(const wire &w RELOCO_LIFETIME_CAPTURE_BY(out), T &out) {
  return reloco::read_proto(w.get(), out, reloco::default_allocator());
}

TEST(Protobuf, ExamplesOfTheDocumentation) {
  everything e;
  e.small = 150;
  EXPECT_EQ(written(e), (bytes{0x08, 0x96, 0x01}));
  everything w;
  w.name = text("testing");
  EXPECT_EQ(written(w), (bytes{0x52, 0x07, 't', 'e', 's', 't', 'i', 'n', 'g'}));
  everything p;
  for (const int n : {3, 270, 86942}) {
    ASSERT_TRUE(p.numbers.try_push_back(n));
  }
  EXPECT_EQ(written(p), (bytes{0x7A, 0x06, 0x03, 0x8E, 0x02, 0x9E, 0xA7, 0x05}));
  everything n;
  n.large = -2;
  EXPECT_EQ(written(n), (bytes{0x10, 0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01}));
  n.large = 0;
  n.zigzag.value = -2;
  EXPECT_EQ(written(n), (bytes{0x28, 0x03}));
  EXPECT_EQ(reloco::proto_zigzag(2147483647), 4294967294U);
  EXPECT_EQ(reloco::proto_unzigzag(4294967295U), -2147483648LL);
  EXPECT_EQ(written(everything{}), bytes{});
}

TEST(Protobuf, ThereAndBack) {
  everything e;
  e.small = 4294967295U;
  e.large = -9223372036854775807LL - 1;
  e.flag = true;
  e.paint = color::odd;
  e.zigzag.value = -2147483647 - 1;
  e.four.value = 0x01020304;
  e.eight.value = -5;
  e.single.bits = 0x3F800000;
  e.twice.bits = 0x3FF0000000000000ULL;
  e.name = text("zażółć");
  ASSERT_TRUE(e.tag.try_assign("tag"));
  ASSERT_TRUE(e.blob.try_push_back(std::byte{0}));
  e.where = {-1, 7};
  e.perhaps = 0U; // there, and zero
  for (const int n : {0, -1, 100000}) {
    ASSERT_TRUE(e.numbers.try_push_back(n));
    ASSERT_TRUE(e.path.try_push_back(point{n, 1}));
    ASSERT_TRUE(e.fixed.try_push_back({static_cast<std::uint32_t>(n)}));
  }
  ASSERT_TRUE(e.words.try_push_back(text("")));
  ASSERT_TRUE(e.words.try_push_back(text("b")));
  const bytes first = written(e);
  const wire in1(first);
  everything back;
  ASSERT_TRUE(read(in1, back));
  EXPECT_EQ(written(back), first);
  EXPECT_EQ(back.small, e.small);
  EXPECT_EQ(back.large, e.large);
  EXPECT_TRUE(back.flag && back.paint == color::odd && back.zigzag == e.zigzag && back.eight == e.eight);
  EXPECT_TRUE(back.name.view() == e.name.view() && back.tag.view() == "tag");
  EXPECT_EQ(back.where.y, 7);
  ASSERT_TRUE(back.perhaps.has_value());
  EXPECT_EQ(*back.perhaps, 0U);
  ASSERT_EQ(back.words.size(), 2U);
  EXPECT_EQ(back.path.size(), 3U);
  EXPECT_EQ(back.numbers[1], -1);

  const wire w(first);
  views v;
  ASSERT_TRUE(reloco::read_proto(w.get(), v, reloco::default_allocator())); // skips all it does not know
  EXPECT_TRUE(v.text == "zażółć");
  EXPECT_EQ(v.data.size(), 1U);
  reloco::array<std::byte, 20> small{};
  EXPECT_EQ(reloco::write_proto(e, small.as_span()).error(), error::capacity_exceeded);
}

TEST(Protobuf, ReadsNumbersEitherWay) {
  const wire in2({0x78, 1, 0x7A, 2, 2, 3, 0x78, 4});
  everything e;
  ASSERT_TRUE(read(in2, e)); // one, two packed, one
  ASSERT_EQ(e.numbers.size(), 4U);
  EXPECT_EQ(e.numbers[3], 4);
  point p;
  const wire in3({0x08, 1, 0x08, 2});
  ASSERT_TRUE(read(in3, p)); // the last one counts
  EXPECT_EQ(p.x, 2);
  const wire in4({0x6A, 2, 0x08, 5, 0x6A, 2, 0x10, 6});
  everything m;
  ASSERT_TRUE(read(in4, m)); // parts of one message
  EXPECT_TRUE(m.where.x == 5 && m.where.y == 6);
}

TEST(Protobuf, RefusesNonsense) {
  for (const bytes &bad : std::vector<bytes>{{0x08},
                                             {0x08, 0x80},
                                             {0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02},
                                             {0x00, 0x01},
                                             {0x0B},                   // a group
                                             {0x52, 5, 'a'},           // longer than all
                                             {0x52, 1, 0xFF},          // no UTF-8
                                             {0x0A, 1, 0},             // bytes where a number belongs
                                             {0x50, 1},                // and the other way round
                                             {0x7A, 1, 0x80},          // cut off within
                                             {0xC2, 0x3E, 3, 1, 2, 3}, // three quarters of a fixed32
                                             {0x5A, 9, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i'}}) {
    const wire in5(bad);
    everything e;
    EXPECT_FALSE(read(in5, e)) << bad.size() << " " << bad.at(0);
  }
}

} // namespace protobuf_tests
