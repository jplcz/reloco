// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/qpack.hpp>
#include <reloco/random.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace http = reloco::http;
namespace qpack = reloco::qpack;
using reloco::error;
using reloco::span;
using reloco::string_view;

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

/** @brief Everything that is needed to read. */
struct side {
  reloco::array<std::byte, 220> room{};
  reloco::array<char, 512> text{};
  reloco::array<http::header, 16> list{};
  qpack::decoder in{room.as_span()};
  side() = default;
  side(const side &) = delete;
  side &operator=(const side &) = delete;
  ~side() = default;
  bool hear(span<const std::byte> lines) {
    while (!lines.empty()) {
      const auto n = in.hear(lines, text.as_span());
      if (!n || *n == 0) {
        return false;
      }
      lines = lines.subspan(*n);
    }
    return true;
  }
};
template <std::size_t N> bool says(span<const std::byte> what, const reloco::array<int, N> &v) {
  const auto want = bytes(v);
  return std::equal(what.begin(), what.end(), want.begin(), want.end());
}

TEST(Qpack, ExampleOfTheStandardWithATable) { // RFC 9204, B.2 to B.5
  side s;
  reloco::array<std::byte, 16> out{};
  std::size_t n = 0;
  EXPECT_TRUE(s.hear(
      bytes<34>({0x3f, 0xbd, 0x01, 0xc0, 0x0f, 0x77, 0x77, 0x77, 0x2e, 0x65, 0x78, 0x61, 0x6d, 0x70, 0x6c, 0x65, 0x2e,
                 0x63, 0x6f, 0x6d, 0xc1, 0x0c, 0x2f, 0x73, 0x61, 0x6d, 0x70, 0x6c, 0x65, 0x2f, 0x70, 0x61, 0x74, 0x68})
          .as_span()));
  const auto block = bytes<4>({0x03, 0x81, 0x10, 0x11});
  EXPECT_TRUE(s.in.can_decode(block.as_span()).value_or(false));
  auto h = s.in.decode(block.as_span(), s.text.as_span(), s.list.as_span());
  ASSERT_TRUE(h && h->size() == 2);
  EXPECT_EQ(h->all()[0].name, ":authority");
  EXPECT_EQ(h->all()[0].value, "www.example.com");
  EXPECT_EQ(h->all()[1].name, ":path");
  EXPECT_EQ(h->all()[1].value, "/sample/path");
  n = s.in.acknowledge(4, block.as_span(), out.as_span());
  EXPECT_TRUE(says<1>(out.as_span().first(n), {0x84}));
  EXPECT_EQ(s.in.report(out.as_span()), 0U); // that said it, too
  EXPECT_TRUE(s.hear(bytes<24>({0x4a, 0x63, 0x75, 0x73, 0x74, 0x6f, 0x6d, 0x2d, 0x6b, 0x65, 0x79, 0x0c,
                                0x63, 0x75, 0x73, 0x74, 0x6f, 0x6d, 0x2d, 0x76, 0x61, 0x6c, 0x75, 0x65})
                         .as_span()));
  n = s.in.report(out.as_span());
  EXPECT_TRUE(says<1>(out.as_span().first(n), {0x01}));
  const auto later = bytes<5>({0x05, 0x00, 0x80, 0xc1, 0x81});
  EXPECT_FALSE(s.in.can_decode(later.as_span()).value_or(true));
  EXPECT_FALSE(s.in.decode(later.as_span(), s.text.as_span(), s.list.as_span()));
  EXPECT_TRUE(s.hear(bytes<1>({0x02}).as_span()));
  EXPECT_TRUE(s.in.can_decode(later.as_span()).value_or(false));
  h = s.in.decode(later.as_span(), s.text.as_span(), s.list.as_span());
  ASSERT_TRUE(h && h->size() == 3);
  EXPECT_EQ(h->all()[0].value, "www.example.com");
  EXPECT_EQ(h->all()[1].value, "/");
  EXPECT_EQ(h->all()[2].value, "custom-value");
  n = s.in.give_up(8, out.as_span());
  EXPECT_TRUE(says<1>(out.as_span().first(n), {0x48}));
  EXPECT_TRUE(
      s.hear(bytes<15>({0x81, 0x0d, 0x63, 0x75, 0x73, 0x74, 0x6f, 0x6d, 0x2d, 0x76, 0x61, 0x6c, 0x75, 0x65, 0x32})
                 .as_span())); // drives out the first one
  EXPECT_FALSE(s.in.decode(block.as_span(), s.text.as_span(), s.list.as_span()));
}

TEST(Qpack, LinesThatMakeNoSense) {
  side s;
  EXPECT_FALSE(s.hear(bytes<3>({0x3f, 0xbe, 0x01}).as_span())); // more than the room
  EXPECT_FALSE(s.hear(bytes<1>({0x00}).as_span()));             // nothing to repeat
  EXPECT_FALSE(s.hear(bytes<3>({0x41, 'a', 0x00}).as_span()));  // there may be none yet
  EXPECT_TRUE(s.hear(bytes<2>({0x3f, 0x21}).as_span()));        // 64
  EXPECT_FALSE(s.hear(bytes<3>({0x80, 0x01, 'a'}).as_span()));
  EXPECT_FALSE(s.hear(bytes<4>({0xff, 0x24, 0x01, 'a'}).as_span())); // number 99
  EXPECT_FALSE(s.hear(bytes<12>({0x1f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01}).as_span()));
  const auto line = bytes<5>({0x42, 'a', 'b', 0x01, 'c'});
  for (std::size_t n = 0; n < line.size(); ++n) {
    EXPECT_EQ(s.in.hear(line.as_span().first(n), s.text.as_span()).value_or(9), 0U);
  }
  EXPECT_TRUE(s.hear(line.as_span()));
  for (const auto &bad : {bytes<3>({0x03, 0x00, 0x80}), bytes<3>({0x0f, 0x00, 0x80}), bytes<3>({0x02, 0x81, 0x80}),
                          bytes<3>({0x02, 0x00, 0x81}), bytes<3>({0x02, 0x00, 0x10}), bytes<3>({0x00, 0x01, 0x80})}) {
    EXPECT_FALSE(s.in.decode(bad.as_span(), s.text.as_span(), s.list.as_span()));
  }
  EXPECT_TRUE(s.in.decode(bytes<3>({0x02, 0x00, 0x80}).as_span(), s.text.as_span(), s.list.as_span()));
  EXPECT_TRUE(s.in.decode(bytes<3>({0x02, 0x80, 0x10}).as_span(), s.text.as_span(), s.list.as_span()));

  reloco::array<std::byte, 200> room{};
  reloco::array<qpack::section, 2> sections{};
  qpack::encoder out(room.as_span(), sections.as_span());
  EXPECT_FALSE(out.hear(bytes<1>({0x00}).as_span()));
  EXPECT_FALSE(out.hear(bytes<1>({0x01}).as_span()));
  EXPECT_FALSE(out.hear(bytes<1>({0x80}).as_span()));
  EXPECT_EQ(out.hear(bytes<1>({0x44}).as_span()).value_or(9), 1U);
  EXPECT_EQ(out.hear(bytes<2>({0x7f, 0x80}).as_span()).value_or(9), 0U);
}

void append(std::vector<std::byte> &to, span<const std::byte> what) {
  for (const std::byte b : what) {
    to.push_back(b);
  }
}
void drop_front(std::vector<std::byte> &of, std::size_t n) {
  std::vector<std::byte> rest;
  append(rest, span<const std::byte>(of).subspan(n));
  of = std::move(rest);
}
struct block {
  std::uint64_t stream{0};
  std::vector<std::byte> data{};
  std::vector<std::pair<std::string, std::string>> want{};
};

TEST(Qpack, BothSidesRememberTheSame) {
  reloco::xoshiro256ss random(1);
  std::size_t with_table = 0;
  std::size_t without = 0;
  for (int round = 0; round < 60; ++round) {
    std::vector<std::byte> out_room(64 + random.next() % 1000);
    std::vector<std::byte> in_room(32 + random.next() % 1000);
    std::vector<qpack::section> sections(1 + random.next() % 6);
    qpack::encoder out(out_room, sections);
    qpack::decoder in(in_room);
    out.set_limit(in.capacity());
    reloco::array<std::uint64_t, 4> streams{{0, 1, 2, 3}};
    std::deque<block> blocks; // these three get there in their own time
    std::vector<std::byte> lines;
    std::vector<std::byte> answers;
    for (std::uint64_t step = 0; step < 600; ++step) {
      if (random.next() % 2 == 0 && blocks.size() < 10) {
        block b;
        b.stream = streams[random.next() % 4];
        std::vector<http::header> list;
        const std::size_t n = random.next() % 6;
        for (std::size_t i = 0; i < n; ++i) {
          const auto kind = random.next() % 12;
          std::string name;
          for (const char c : string_view(kind == 0 ? ":status" : kind == 1 ? "server" : kind == 2 ? "cookie" : "x-")) {
            name.push_back(c);
          }
          if (kind > 2) {
            name.push_back(static_cast<char>('a' + random.next() % 5));
          }
          std::string value;
          value.append(random.next() % 30, static_cast<char>('a' + random.next() % 3));
          b.want.emplace_back(name, value);
        }
        list.reserve(n);
        for (const auto &one : b.want) {
          list.push_back({one.first, one.second});
        }
        b.data.resize(reloco::saturating_sum(std::size_t{8}, qpack::section_size(list)));
        reloco::array<std::byte, 200> line_room{};
        reloco::byte_writer w(line_room.as_span().first(random.next() % 201));
        const auto e = out.encode(span<const http::header>(list).first(n / 2),
                                  span<const http::header>(list).subspan(n / 2), b.data, w);
        ASSERT_TRUE(e);
        const std::size_t written = w.position();
        append(lines, line_room.as_span().first(written));
        if (random.next() % 8 != 0) { // or it is not sent after all
          without += qpack::encode({}, list, b.data).value_or(0);
          with_table += e->size;
          b.data.assign(b.data.size(), std::byte{0});
          reloco::byte_writer none(span<std::byte>{});
          const auto again = out.encode({}, list, b.data, none); // now, without lines
          ASSERT_TRUE(again);
          out.sent(b.stream, *again);
          b.data.resize(again->size);
          blocks.push_back(std::move(b));
        }
      }
      if (random.next() % 3 == 0) { // some of the lines come
        const std::size_t n = random.next() % (lines.size() + 1);
        std::size_t used = 0;
        reloco::array<char, 1100> text{};
        for (;;) {
          const auto k = in.hear(span<const std::byte>(lines).first(n).subspan(used), text.as_span());
          ASSERT_TRUE(k);
          if (*k == 0) {
            break;
          }
          used += *k;
        }
        drop_front(lines, used);
        reloco::array<std::byte, 10> said{};
        const std::size_t size = in.report(said.as_span());
        append(answers, said.as_span().first(size));
      }
      if (random.next() % 2 == 0 && !blocks.empty()) {
        const block b = blocks.at(0);
        reloco::array<std::byte, 10> said{};
        std::size_t size = 0;
        if (random.next() % 10 == 0) { // given up, and all of that stream with it
          const std::uint64_t stream = b.stream;
          size = in.give_up(stream, said.as_span());
          std::deque<block> rest;
          for (const block &x : blocks) {
            if (x.stream != stream) {
              rest.push_back(x);
            }
          }
          blocks = std::move(rest);
          for (std::uint64_t &one : streams) {
            one = one == stream ? step + 4 : one; // no stream is used again
          }
        } else {
          reloco::array<char, 400> text{};
          reloco::array<http::header, 8> list{};
          ASSERT_TRUE(in.can_decode(b.data).value_or(false)); // never has to wait
          const auto h = in.decode(b.data, text.as_span(), list.as_span());
          ASSERT_TRUE(h);
          ASSERT_EQ(h->size(), b.want.size());
          for (std::size_t i = 0; i < b.want.size(); ++i) {
            EXPECT_EQ(h->all()[i].name, string_view(b.want.at(i).first));
            EXPECT_EQ(h->all()[i].value, string_view(b.want.at(i).second));
          }
          size = in.acknowledge(b.stream, b.data, said.as_span());
          RELOCO_UNSAFE("it is not empty") { blocks.pop_front(); }
        }
        append(answers, said.as_span().first(size));
      }
      if (random.next() % 2 == 0) {
        std::size_t used = 0;
        for (;;) {
          const auto k = out.hear(span<const std::byte>(answers).subspan(used));
          ASSERT_TRUE(k);
          if (*k == 0) {
            break;
          }
          used += *k;
        }
        drop_front(answers, used);
      }
    }
  }
  EXPECT_LT(with_table, without); // although most values are there only once
}

TEST(Qpack, WhatIsSentAgainIsShort) {
  const reloco::array<http::header, 6> list{{{":method", "GET"},
                                             {":path", "/one"},
                                             {":authority", "www.example.org"},
                                             {"user-agent", "something with a long name/1.0"},
                                             {"x-of-its-own", "and its value"},
                                             {"cookie", "a secret"}}};
  reloco::array<std::byte, 1024> room{};
  reloco::array<qpack::section, 4> sections{};
  qpack::encoder out(room.as_span(), sections.as_span());
  out.set_limit(1024);
  reloco::array<std::byte, 512> to{};
  reloco::array<std::byte, 512> line_room{};
  reloco::byte_writer lines(line_room.as_span());
  const auto first = out.encode({}, list.as_span(), to.as_span(), lines);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->needs, 0U); // nobody waits for the table
  const std::size_t written = lines.position();
  EXPECT_GT(written, 40U);
  EXPECT_LT(written, 100U);
  ASSERT_TRUE(out.hear(bytes<1>({0x03}).as_span())); // three have come
  const auto second = out.encode({}, list.as_span(), to.as_span(), lines);
  ASSERT_TRUE(second);
  EXPECT_EQ(lines.position(), written);
  EXPECT_EQ(second->needs, 3U);
  EXPECT_LE(second->size, 22U); // most of that is the path and the secret
  EXPECT_LT(second->size, first->size / 2);
}

} // namespace
