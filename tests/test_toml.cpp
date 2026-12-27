// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// toml.hpp. The reader also passes the official suite, https://github.com/toml-lang/toml-test, for TOML 1.0 and 1.1.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/fixed_point.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/toml.hpp>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

struct counting_tag {};
long budget = -1; // allocations until they fail; negative: no limit
long outstanding = 0;

} // namespace

template <> struct reloco::allocator_traits<counting_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      if (budget == 0) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      if (budget > 0) {
        --budget;
      }
      ++outstanding;
      return reloco::mem_block{std::malloc(bytes == 0 ? 1 : bytes), bytes};
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test "
                  "made, within their bounds") {
      --outstanding;
      std::free(p);
    }
  }
};

namespace cfg {

struct server {
  reloco::string host;
  std::uint16_t port = 80;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(server, host, port)

struct settings {
  reloco::string title;
  reloco::fixed_point<std::int64_t, 16> ratio;
  reloco::vector<server> servers;
  reloco::optional<bool> debug;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(settings, title, ratio, servers, debug)

struct viewing {
  reloco::string_view name;
};
RELOCO_JSON_FIELDS(viewing, name)

} // namespace cfg

namespace {

using reloco::error;
using reloco::string_view;

string_view view(const std::string &s RELOCO_LIFETIMEBOUND) { return string_view(s.data(), s.size()); }

/** The document as compact JSON, or its error. */
std::string read(const std::string &text) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto j = reloco::parse_toml(view(text));
    if (!j) {
      return reloco::error_name(j.error());
    }
    const auto out = j->dump();
    return out ? std::string(out->view().begin(), out->view().end()) : reloco::error_name(out.error());
  }
}

TEST(Toml, Tables) {
  EXPECT_EQ(read(""), "{}");
  EXPECT_EQ(read("a = 1\nb.c = 2\nb.d = 3 # comment\r\n[t]\nx = true\n[t.u]\n[[l]]\nn = 1\n[l.m]\n[[l]]\n"),
            R"({"a":1,"b":{"c":2,"d":3},"t":{"x":true,"u":{}},"l":[{"n":1,"m":{}},{}]})");
  EXPECT_EQ(read("[a.b]\nx = 1\n[a]\ny = 2\n"), R"({"a":{"b":{"x":1},"y":2}})"); // a after what is in it
  EXPECT_EQ(read("v = [1, [2, {a.b = 3}, ], # inside\n 'x' ,\n]\nw = { p = 1,\n q = {}, }"),
            R"({"v":[1,[2,{"a":{"b":3}}],"x"],"w":{"p":1,"q":{}}})");
  EXPECT_EQ(read("\"a.b\".'c d'.\"\" = 1"), R"({"a.b":{"c d":{"":1}}})");
}

TEST(Toml, Scalars) {
  EXPECT_EQ(read("a = +1_000\nb = -9223372036854775808\nc = 0xFFFFFFFFFFFFFFFF\nd = 0o17\ne = 0b1_01\nf = -0"),
            R"({"a":1000,"b":-9223372036854775808,"c":18446744073709551615,"d":15,"e":5,"f":0})");
  EXPECT_EQ(read("a = 1979-05-27T07:32:00.5-07:00\nb = 1979-05-27 07:32\nc = 2024-02-29\nd = 07:32:60"),
            R"({"a":"1979-05-27T07:32:00.5-07:00","b":"1979-05-27 07:32","c":"2024-02-29","d":"07:32:60"})");
  EXPECT_EQ(read(R"(a = "\u00e9\x41\t\\\e" )"), "{\"a\":\"\xC3\xA9"
                                                "A\\t\\\\\\u001b\"}");
  EXPECT_EQ(read("a = \"\"\"\nx\\\n   \n  y\"\"\"\"\"\nb = '''\n\\n'''"), R"({"a":"xy\"\"","b":"\\n"})");
}

TEST(Toml, ErrorsAndWhereTheyAre) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    struct wrong {
      const char *text;
      error e;
      std::size_t line;
      std::size_t column;
    };
    for (const wrong &w : {
             wrong{"a = 1\nb = \n", error::bad_message, 2, 5},
             wrong{"a = 1\n\na = 2\n", error::already_exists, 3, 1},
             wrong{"[t]\n[u]\n[ t ]\n", error::already_exists, 3, 3},
             wrong{"t = {}\n[t.u]\n", error::already_exists, 2, 2},
             wrong{"t = {a = 1}\nt.b = 1\n", error::already_exists, 2, 1},
             wrong{"[t]\na.b = 1\n[t.a]\n", error::already_exists, 3, 4},
             wrong{"t = []\n[[t]]\n", error::already_exists, 2, 3},
             wrong{"a = 18446744073709551616\n", error::out_of_range, 1, 5},
             wrong{"a = -9223372036854775809\n", error::out_of_range, 1, 5},
             wrong{"a = 012\n", error::bad_message, 1, 5},
             wrong{"a = 1__0\n", error::bad_message, 1, 5},
             wrong{"a = 2023-02-29\n", error::bad_message, 1, 5},
             wrong{"a = \"\\q\"\n", error::bad_message, 1, 6},
             wrong{"a = [1 2]\n", error::bad_message, 1, 8},
             wrong{"a = 1 b = 2\n", error::bad_message, 1, 7},
             wrong{"a = 1 # \x01\n", error::bad_message, 1, 9},
             wrong{"a = '\xFF'\n", error::bad_message, 1, 6},
         }) {
      reloco::toml_location at;
      const auto doc = reloco::toml_document::parse(string_view(w.text), reloco::default_allocator(), at);
      ASSERT_FALSE(doc) << w.text;
      EXPECT_EQ(doc.error(), w.e) << w.text;
      EXPECT_EQ(at.line, w.line) << w.text;
      EXPECT_EQ(at.column, w.column) << w.text;
    }
  }
}

TEST(Toml, DepthIsLimitedAndNothingRecurses) {
  const auto nested = [](std::size_t n) { return "a = " + std::string(n, '[') + std::string(n, ']'); };
  EXPECT_EQ(read(nested(reloco::data_max_depth - 1)).size(), 2 * (reloco::data_max_depth - 1) + 6);
  EXPECT_EQ(read(nested(reloco::data_max_depth)), "capacity_exceeded");
  EXPECT_EQ(read(nested(1'000'000)), "capacity_exceeded");
  std::string key = "a";
  for (int i = 0; i < 100; ++i) {
    key += ".a";
  }
  EXPECT_EQ(read(key + " = 1"), "capacity_exceeded");
  EXPECT_EQ(read("[" + key + "]"), "capacity_exceeded");
}

// Finding a key does not walk the table: this takes minutes if it does.
TEST(Toml, ManyKeys) {
  const test_cell<std::string> text{};
  for (int i = 0; i < 200'000; ++i) {
    *text += "key" + std::to_string(i) + " = 1\n";
  }
  const auto doc = reloco::toml_document::parse(view(*text));
  ASSERT_TRUE(doc);
  *text += "key777 = 1\n";
  EXPECT_FALSE(reloco::toml_document::parse(view(*text)));
}

constexpr const char *site = R"(
title = "caf\u00e9"
ratio = 1_0.25
unknown = [{ a = [1] }, 2]

[[servers]]
host = "a"
port = 8080

[[servers]]
host = 'b'
)";

TEST(Toml, IntoAStruct) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    cfg::settings s;
    ASSERT_TRUE(reloco::read_toml(site, s));
    EXPECT_EQ(s.title.view(), "caf\xC3\xA9");
    EXPECT_EQ(s.ratio.raw(), (10 << 16) + (1 << 14)); // 10.25, without RELOCO_ENABLE_FLOAT
    ASSERT_EQ(s.servers.size(), 2U);
    EXPECT_EQ(s.servers[0].port, 8080);
    EXPECT_EQ(s.servers[1].host.view(), "b");
    EXPECT_EQ(s.servers[1].port, 80);
    EXPECT_FALSE(s.debug.has_value());

    reloco::data_path where;
    EXPECT_EQ(reloco::read_toml("[[servers]]\n[[servers]]\nport = 65536\n", s, where).error(), error::out_of_range);
    EXPECT_EQ(where.view(), "/servers/1/port");
    EXPECT_EQ(reloco::read_toml("title", s, where).error(), error::bad_message);
    EXPECT_EQ(where.view(), "");

    cfg::viewing v;
    const std::string text = "name = 'plain'";
    ASSERT_TRUE(reloco::read_toml(view(text), v));
    EXPECT_EQ(v.name, "plain");
    EXPECT_EQ(v.name.data(), text.data() + 8); // the text itself
    EXPECT_EQ(reloco::read_toml(R"(name = "a\tb")", v).error(), error::unsupported_operation);
  }
}

TEST(Toml, UsesTheGivenAllocatorAndSurvivesItsFailures) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const reloco::allocator<counting_tag> alloc;
    for (long n = 0;; ++n) {
      budget = n;
      bool done = false;
      {
        cfg::settings s;
        const auto ok = reloco::read_toml(site, s, alloc.ref());
        if (!ok) {
          ASSERT_EQ(ok.error(), error::allocation_failed);
        }
        done = ok.has_value();
        if (done) {
          EXPECT_TRUE(s.title.get_allocator() == alloc.ref());
        }
      }
      ASSERT_EQ(outstanding, 0);
      if (done) {
        EXPECT_GT(n, 3);
        break;
      }
    }
    budget = -1;
  }
}

reloco::data_event next(reloco::toml_reader &r) {
  auto e = r.next();
  EXPECT_TRUE(e);
  return std::move(e).unwrap();
}

TEST(Toml, ReaderSkipsAndEnds) {
  const auto doc = reloco::toml_document::parse("a = [1, [2], 3]\nb = 4");
  ASSERT_TRUE(doc);
  auto r = doc->reader();
  using reloco::data_kind;
  std::vector<data_kind> kinds;
  for (int i = 0; i < 4; ++i) { // the table, a, the array, 1
    kinds.push_back(next(r).kind);
  }
  EXPECT_EQ(kinds, (std::vector<data_kind>{data_kind::begin_object, data_kind::text, data_kind::begin_array,
                                           data_kind::unsigned_integer}));
  ASSERT_TRUE(r.skip());
  EXPECT_EQ(next(r).text(), "b");
  ASSERT_TRUE(r.skip());
  EXPECT_EQ(next(r).kind, data_kind::end);
  EXPECT_EQ(next(r).kind, data_kind::end);
}

} // namespace
