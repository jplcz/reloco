// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Class serialization (json_serialize.hpp): field macros, enum names, ADL hooks, json_adapter, built-in types,
// the json value path and the streaming path, error locations, and allocation failures.

#include "reloco/lifetime.hpp"
#include <cstddef>
#include <gtest/gtest.h>
#include <reloco/btree_map.hpp>
#include <reloco/fixed_point.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/json.hpp>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

using reloco::error;
using reloco::json;

namespace cfg {

enum class level { debug, info, warn };
RELOCO_JSON_ENUM(level, debug, info, warn)

enum class mode : std::uint8_t { a = 1, b = 7 }; // no names: an integer

struct addr {
  reloco::inline_string<40> ip;
  std::uint8_t prefix = 0;
};
RELOCO_JSON_FIELDS(addr, ip, prefix)

struct iface {
  reloco::string name;
  std::uint32_t mtu = 1500;
  reloco::optional<bool> up;
  level log = level::info;
  mode m = mode::a;
  reloco::vector<addr> addrs;
  reloco::array<std::uint16_t, 2> vlan{};
  reloco::vector<std::byte> mac;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(iface, name, mtu, up, log, m, addrs, vlan, mac)

struct strict {
  int a = 0;
  reloco::optional<int> b;
};
RELOCO_JSON_FIELDS(strict, a, b)

class secret {
public:
  secret() = default;
  secret(int k, reloco::string_view label) noexcept : key_(k) { (void)label_.try_append(label); }
  [[nodiscard]] int key() const noexcept { return key_; }
  [[nodiscard]] reloco::string_view label() const noexcept RELOCO_LIFETIMEBOUND { return label_.view(); }

private:
  int key_ = 0;
  reloco::inline_string<16> label_;
  RELOCO_JSON_FIELDS_INTRUSIVE(secret, key_, label_)
};

struct hooked { // nlohmann-style hooks: stored as "x,y"
  int x = 0;
  int y = 0;
};
reloco::result<void> to_json(json &out, const hooked &v) noexcept {
  std::string s = std::to_string(v.x) + "," + std::to_string(v.y);
  auto j = json::try_string(reloco::string_view(s.data(), s.size()), out.get_allocator());
  if (!j) {
    return reloco::unexpected(j.error());
  }
  out = std::move(j.value());
  return {};
}
reloco::result<void> from_json(const json &j, hooked &v) noexcept {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    auto s = j.get<reloco::string_view>();
    if (!s) {
      return reloco::unexpected(s.error());
    }
    const std::string text(s.value().data(), s.value().size());
    const auto comma = text.find(',');
    if (comma == std::string::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto to_int = [](const std::string &digits) noexcept {
      int n = 0;
      bool negative = false;
      for (const char c : digits) {
        if (c == '-') {
          negative = true;
        } else {
          n = n * 10 + (c - '0');
        }
      }
      return negative ? -n : n;
    };
    v.x = to_int(text.substr(0, comma));
    v.y = to_int(text.substr(comma + 1));
    return {};
  }
}

struct leaf {
  int v = 0;
};
RELOCO_JSON_FIELDS(leaf, v)
struct branch {
  int v = 0;
  reloco::vector<leaf> kids;
};
RELOCO_JSON_FIELDS(branch, v, kids)
struct tree {
  int v = 0;
  reloco::vector<branch> kids;
};
RELOCO_JSON_FIELDS(tree, v, kids)

/** @brief `vector<vector<...<int>>>`, @p N levels deep. */
template <int N> struct nest {
  using type = reloco::vector<typename nest<N - 1>::type>;
};
template <> struct nest<0> {
  using type = int;
};

struct everything {
  hooked point;
  reloco::flat_map<reloco::string, int> counts;
  json extra;
  reloco::inline_vector<std::int8_t, 4> small;
  reloco::optional<secret> who;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(everything, point, counts, extra, small, who)

/** @brief A kernel-style configuration: fixed capacity everywhere, so reading it never allocates. */
struct boot_config {
  reloco::inline_string<32> root;
  reloco::inline_vector<reloco::inline_string<16>, 4> consoles;
  reloco::array<std::byte, 4> cookie{};
  std::uint64_t mem = 0;
  level log = level::warn;
};
RELOCO_JSON_FIELDS(boot_config, root, consoles, cookie, mem, log)

using q16 = reloco::fixed_point<std::int32_t, 16>;
using q21_11 = reloco::fixed_point<std::uint32_t, 11>;
using q32 = reloco::fixed_point<std::int64_t, 32>;

struct sensor {
  q16 gain;
  q21_11 load;
  reloco::optional<q32> offset;
  reloco::inline_vector<q16, 4> curve;
};
RELOCO_JSON_FIELDS(sensor, gain, load, offset, curve)

} // namespace cfg

namespace vendor {
struct ext { // a type whose namespace we pretend not to own
  int raw = 0;
};
} // namespace vendor

template <> struct reloco::json_adapter<vendor::ext> {
  static reloco::result<void> to_json(json &out, const vendor::ext &v) noexcept {
    out = json(v.raw * 2);
    return {};
  }
  static reloco::result<void> from_json(const json &j, vendor::ext &v) noexcept {
    auto r = j.get<int>();
    if (!r) {
      return reloco::unexpected(r.error());
    }
    v.raw = r.value() / 2;
    return {};
  }
};

namespace {

struct budget_allocator_tag {};
long budget = -1;
long outstanding = 0;

} // namespace

template <> struct reloco::allocator_traits<budget_allocator_tag> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      if (budget == 0) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      if (budget > 0) {
        --budget;
      }
      // malloc, not aligned_alloc: macOS rejects alignments below sizeof(void *), and MSVC has none.
      RELOCO_UNSAFE("a test allocator over malloc: it returns null for alignments malloc cannot give") {
        void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
        if (p == nullptr) {
          return reloco::unexpected(reloco::error::allocation_failed);
        }
        ++outstanding;
        return reloco::mem_block{p, bytes};
      }
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --outstanding;
      RELOCO_UNSAFE("p came from this allocator's malloc or realloc and is freed once") { std::free(p); }
    }
  }
  static reloco::result<reloco::mem_block> reallocate(void *p RELOCO_LIFETIMEBOUND, std::size_t, std::size_t bytes,
                                                      std::size_t) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      if (budget == 0) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      if (budget > 0) {
        --budget;
      }
      RELOCO_UNSAFE("p came from this allocator's malloc; realloc keeps the small alignment this test uses") {
        void *q = std::realloc(p, bytes); // only small alignments are used here
        if (q == nullptr) {
          return reloco::unexpected(reloco::error::allocation_failed);
        }
        return reloco::mem_block{q, bytes};
      }
    }
  }
};

template <int N> struct counted_tag {};
template <int N> long counted_live = 0;

template <int N> struct reloco::allocator_traits<counted_tag<N>> {
  using context_type = void;
  static reloco::result<reloco::mem_block> allocate(std::size_t bytes, std::size_t alignment) noexcept {
    // malloc, not aligned_alloc: macOS rejects alignments below sizeof(void *), and MSVC has none.
    RELOCO_UNSAFE("a test allocator over malloc: it returns null for alignments malloc cannot give") {
      void *p = alignment <= alignof(std::max_align_t) ? std::malloc(bytes == 0 ? 1 : bytes) : nullptr;
      if (p == nullptr) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      ++counted_live<N>;
      return reloco::mem_block{p, bytes};
    }
  }
  static void deallocate(void *p, std::size_t) noexcept {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      --counted_live<N>;
      RELOCO_UNSAFE("p came from this allocator's malloc or realloc and is freed once") { std::free(p); }
    }
  }
  static reloco::result<reloco::mem_block> reallocate(void *p RELOCO_LIFETIMEBOUND, std::size_t, std::size_t bytes,
                                                      std::size_t) noexcept {
    RELOCO_UNSAFE("p came from this allocator's malloc; realloc keeps the small alignment this test uses") {
      void *q = std::realloc(p, bytes);
      if (q == nullptr) {
        return reloco::unexpected(reloco::error::allocation_failed);
      }
      return reloco::mem_block{q, bytes};
    }
  }
};

namespace cfg {

struct tagged { // a hook that takes the caller's allocator
  reloco::string text;
};
reloco::result<void> to_json(json &out, const tagged &v) noexcept {
  auto j = json::try_string(v.text.view(), out.get_allocator());
  if (!j) {
    return reloco::unexpected(j.error());
  }
  out = std::move(j.value());
  return {};
}
reloco::result<void> from_json(const json &j, tagged &v,
                               reloco::allocator_ref a RELOCO_LIFETIME_CAPTURE_BY(v)) noexcept {
  auto s = j.get<reloco::string_view>();
  if (!s) {
    return reloco::unexpected(s.error());
  }
  auto text = reloco::string::try_allocate(a, s.value());
  if (!text) {
    return reloco::unexpected(text.error());
  }
  v.text = std::move(text.value());
  return {};
}

struct owner {
  reloco::string name;
  reloco::vector<reloco::string> tags;
  reloco::optional<reloco::string> note;
  reloco::flat_map<reloco::string, reloco::vector<std::int32_t>> groups;
  reloco::inline_vector<reloco::string, 2> pair;
  json extra;
  tagged mark;
};
RELOCO_JSON_FIELDS(owner, name, tags, note, groups, pair, extra, mark)

} // namespace cfg

namespace {

std::string str(reloco::string_view s) {
  RELOCO_UNSAFE("test code: pointers and iterators passed come from the same live container") {
    return std::string(s.data(), s.size());
  }
}

std::string dump(const json &j) {
  auto s = j.dump();
  EXPECT_TRUE(s);
  return s ? str(s.value().view()) : std::string("<error>");
}

template <typename T> std::string to_text(const T &v) {
  reloco::string out;
  auto r = reloco::write_json(v, out);
  EXPECT_TRUE(r);
  return str(out.view());
}

template <typename T> std::vector<std::byte> to_cbor(const T &v) {
  std::vector<std::byte> out(512);
  auto n = reloco::write_cbor(v, reloco::span<std::byte>(out.data(), out.size()));
  EXPECT_TRUE(n);
  out.resize(n ? n.value() : 0);
  return out;
}

reloco::span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  return {v.data(), v.size()};
}

cfg::iface sample() {
  cfg::iface i;
  (void)i.name.try_append("eth0");
  i.mtu = 9000;
  i.up = true;
  i.log = cfg::level::debug;
  i.m = cfg::mode::b;
  cfg::addr a;
  (void)a.ip.try_append("10.0.0.1");
  a.prefix = 24;
  (void)i.addrs.try_push_back(std::move(a));
  i.vlan[0] = 10;
  i.vlan[1] = 20;
  for (unsigned b : {0x02U, 0x00U, 0x5eU}) {
    (void)i.mac.try_push_back(static_cast<std::byte>(b));
  }
  return i;
}

const std::string sample_text = R"({"name":"eth0","mtu":9000,"up":true,"log":"debug","m":7,)"
                                R"("addrs":[{"ip":"10.0.0.1","prefix":24}],"vlan":[10,20],"mac":"AgBe"})";

void expect_sample(const cfg::iface &i) {
  EXPECT_EQ(str(i.name.view()), "eth0");
  EXPECT_EQ(i.mtu, 9000U);
  ASSERT_TRUE(i.up.has_value());
  EXPECT_TRUE(*i.up);
  EXPECT_EQ(i.log, cfg::level::debug);
  EXPECT_EQ(i.m, cfg::mode::b);
  ASSERT_EQ(i.addrs.size(), 1U);
  EXPECT_EQ(str(i.addrs[0].ip.view()), "10.0.0.1");
  EXPECT_EQ(i.addrs[0].prefix, 24);
  EXPECT_EQ(i.vlan[1], 20);
  ASSERT_EQ(i.mac.size(), 3U);
  EXPECT_EQ(i.mac[2], std::byte{0x5e});
}

class JsonSerializeTest : public ::testing::Test {
protected:
  void TearDown() override {
    RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
      budget = -1;
      EXPECT_EQ(outstanding, 0);
    }
  }
};

TEST_F(JsonSerializeTest, EmptyByteSequenceRoundTrips) {
  // An empty vector<std::byte> has no data(): writing it and reading "" or CBOR 0x40 into it must not touch it.
  cfg::iface i;
  std::string text;
  {
    reloco::string out;
    ASSERT_TRUE(reloco::write_json(i, out));
    text = str(out.view());
  }
  EXPECT_NE(text.find(R"("mac":"")"), std::string::npos);

  reloco::array<std::byte, 256> buf{};
  cfg::iface back;
  (void)back.mac.try_push_back(std::byte{1});
  ASSERT_TRUE(reloco::read_json(text, back));
  EXPECT_TRUE(back.mac.empty());

  auto n = reloco::write_cbor(i, buf.as_span());
  ASSERT_TRUE(n);
  (void)back.mac.try_push_back(std::byte{1});
  ASSERT_TRUE(reloco::read_cbor(buf.as_span().first(*n), back));
  EXPECT_TRUE(back.mac.empty());

  auto j = json::try_from(i);
  ASSERT_TRUE(j);
  auto again = j.value().get<cfg::iface>();
  ASSERT_TRUE(again);
  EXPECT_TRUE(again.value().mac.empty());
}

TEST_F(JsonSerializeTest, StructToAndFromJsonValue) {
  auto j = json::try_from(sample());
  ASSERT_TRUE(j);
  EXPECT_EQ(dump(j.value()), R"({"name":"eth0","mtu":9000,"up":true,"log":"debug","m":7,)"
                             R"("addrs":[{"ip":"10.0.0.1","prefix":24}],"vlan":[10,20],"mac":"AgBe"})");
  auto back = j.value().get<cfg::iface>();
  ASSERT_TRUE(back);
  expect_sample(back.value());

  // try_set / try_push_back take described types directly.
  json doc = json::object();
  ASSERT_TRUE(doc.try_set("eth0", sample()));
  ASSERT_TRUE(doc.try_set("ext", vendor::ext{21}));
  json list = json::array();
  ASSERT_TRUE(list.try_push_back(cfg::level::warn));
  EXPECT_EQ(dump(list), R"(["warn"])");
  EXPECT_EQ(doc["ext"].get<int>().value(), 42);
}

TEST_F(JsonSerializeTest, StreamsWithoutAJsonValue) {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    EXPECT_EQ(to_text(sample()), sample_text);
    cfg::iface i;
    ASSERT_TRUE(reloco::read_json(reloco::string_view(sample_text.data(), sample_text.size()), i));
    expect_sample(i);

    const auto cbor = to_cbor(sample());
    cfg::iface c;
    ASSERT_TRUE(reloco::read_cbor(view(cbor), c));
    expect_sample(c);
    // The CBOR is what the json value writes too, and the mac is a byte string there.
    auto viaValue = json::try_from(sample());
    ASSERT_TRUE(viaValue);
    auto valueCbor = viaValue.value().to_cbor();
    ASSERT_TRUE(valueCbor);
    ASSERT_EQ(valueCbor.value().size(), cbor.size());
    for (std::size_t k = 0; k < cbor.size(); ++k) {
      EXPECT_EQ(valueCbor.value()[k], cbor[k]) << k;
    }
  }
}

TEST_F(JsonSerializeTest, DefaultsUnknownKeysAndOrder) {
  cfg::iface i;
  ASSERT_TRUE(reloco::read_json(R"({"zzz":[1,{"q":2}],"mtu":1400,"other":"x"})", i));
  EXPECT_EQ(i.mtu, 1400U);            // read
  EXPECT_EQ(i.log, cfg::level::info); // missing: default kept
  EXPECT_FALSE(i.up.has_value());

  cfg::strict s;
  EXPECT_EQ(reloco::read_json(R"({"b":1})", s).error(), error::not_found);
  s.b = 5;
  ASSERT_TRUE(reloco::read_json(R"({"a":3})", s));
  EXPECT_EQ(s.a, 3);
  EXPECT_FALSE(s.b.has_value()); // a missing optional becomes empty
  ASSERT_TRUE(reloco::read_json(R"({"b":null,"a":4})", s));
  EXPECT_FALSE(s.b.has_value());
  const json j = json::parse(R"({"b":2})").value();
  EXPECT_EQ(j.get<cfg::strict>().error(), error::not_found);
}

TEST_F(JsonSerializeTest, ErrorPaths) {
  cfg::iface i;
  reloco::data_path where;
  EXPECT_EQ(reloco::read_json(R"({"addrs":[{"ip":"a","prefix":1},{"ip":"b","prefix":300}]})", i, where).error(),
            error::out_of_range);
  EXPECT_EQ(str(where.view()), "/addrs/1/prefix");
  EXPECT_EQ(reloco::read_json(R"({"log":"loud"})", i, where).error(), error::invalid_argument);
  EXPECT_EQ(str(where.view()), "/log");
  EXPECT_EQ(reloco::read_json(R"({"vlan":[1,2,3]})", i, where).error(), error::invalid_argument);
  EXPECT_EQ(str(where.view()), "/vlan");

  const json j = json::parse(R"({"addrs":[{"ip":"a","prefix":-1}]})").value();
  EXPECT_EQ(j.get<cfg::iface>(where).error(), error::out_of_range);
  EXPECT_EQ(str(where.view()), "/addrs/0/prefix");

  cfg::strict s;
  EXPECT_EQ(reloco::read_json(R"({})", s, where).error(), error::not_found);
  EXPECT_EQ(str(where.view()), "/a");

  // Keys are escaped as JSON Pointer requires.
  reloco::flat_map<reloco::string, int> m;
  EXPECT_EQ(reloco::read_json(R"({"a/b~c":"x"})", m, where).error(), error::invalid_argument);
  EXPECT_EQ(str(where.view()), "/a~1b~0c");
  // An escaped key is recorded decoded, for a failing value and for a failing insert (a duplicate).
  EXPECT_EQ(reloco::read_json(R"({"a\/b\tc":"x"})", m, where).error(), error::invalid_argument);
  EXPECT_EQ(str(where.view()), "/a~1b\tc");
  EXPECT_EQ(reloco::read_json(R"({"k\"":1,"k\"":2})", m, where).error(), error::already_exists);
  EXPECT_EQ(str(where.view()), "/k\"");
  EXPECT_EQ(reloco::read_json(R"({"k":1,"k":2})", m, where).error(), error::already_exists);
  EXPECT_EQ(str(where.view()), "/k");
  // A decoded key recorded ahead of a successful insert leaves no trace.
  ASSERT_TRUE(reloco::read_json(R"({"x\"":1,"y":2})", m, where));
  EXPECT_TRUE(where.empty());

  reloco::data_path p;
  for (int k = 0; k < 40; ++k) {
    p.prepend_key("segment");
  }
  EXPECT_TRUE(p.truncated());
  EXPECT_LE(p.view().size(), reloco::data_path::capacity);
}

TEST_F(JsonSerializeTest, IntrusiveHooksAdapterMapsAndJsonMembers) {
  cfg::everything e;
  e.point = {3, 4};
  (void)e.counts.try_insert(reloco::string::try_create("rx").value(), 10);
  (void)e.counts.try_insert(reloco::string::try_create("tx").value(), 20);
  e.extra = json::parse(R"({"free":["form",1]})").value();
  (void)e.small.try_push_back(-1);
  e.who.emplace(7, "root");
  const std::string want = R"({"point":"3,4","counts":{"rx":10,"tx":20},"extra":{"free":["form",1]},"small":[-1],)"
                           R"("who":{"key_":7,"label_":"root"}})";
  EXPECT_EQ(to_text(e), want);
  auto j = json::try_from(e);
  ASSERT_TRUE(j);
  EXPECT_EQ(dump(j.value()), want);

  const auto cbor = to_cbor(e);
  for (int path = 0; path < 3; ++path) {
    cfg::everything back;
    if (path == 0) {
      // `point` has only hooks, so streaming it goes through a temporary json from the read's allocator.
      ASSERT_TRUE(reloco::read_json(reloco::string_view(want.data(), want.size()), back));
    } else if (path == 1) {
      ASSERT_TRUE(reloco::read_cbor(view(cbor), back));
    } else {
      ASSERT_TRUE(j.value().get_to(back));
    }
    EXPECT_EQ(back.point.x, 3);
    EXPECT_EQ(back.point.y, 4);
    EXPECT_EQ(back.counts.size(), 2U);
    EXPECT_EQ(back.extra, e.extra);
    ASSERT_EQ(back.small.size(), 1U);
    EXPECT_EQ(back.small[0], -1);
    ASSERT_TRUE(back.who.has_value());
    EXPECT_EQ(back.who->key(), 7);
    EXPECT_EQ(str(back.who->label()), "root");
  }
}

TEST_F(JsonSerializeTest, FixedCapacityConfigForKernels) {
  const std::string text = R"({"root":"/dev/vda1","consoles":["ttyS0","hvc0"],"cookie":"3q2-7w","mem":4294967296,)"
                           R"("log":"debug"})";
  cfg::boot_config b;
  ASSERT_TRUE(reloco::read_json(reloco::string_view(text.data(), text.size()), b));
  EXPECT_EQ(str(b.root.view()), "/dev/vda1");
  ASSERT_EQ(b.consoles.size(), 2U);
  EXPECT_EQ(str(b.consoles[1].view()), "hvc0");
  EXPECT_EQ(b.cookie[0], std::byte{0xde});
  EXPECT_EQ(b.cookie[3], std::byte{0xef});
  EXPECT_EQ(b.mem, 4294967296ULL);
  EXPECT_EQ(b.log, cfg::level::debug);

  // Round trip through CBOR into a stack buffer.
  reloco::array<std::byte, 128> buf{};
  auto n = reloco::write_cbor(b, buf.as_span());
  ASSERT_TRUE(n);
  cfg::boot_config c;
  ASSERT_TRUE(reloco::read_cbor(buf.as_span().first(n.value()), c));
  EXPECT_EQ(str(c.consoles[0].view()), "ttyS0");
  EXPECT_EQ(c.cookie, b.cookie);

  // Capacity is enforced, with the location.
  reloco::data_path where;
  EXPECT_EQ(reloco::read_json(R"({"root":"x","consoles":["a","b","c","d","e"],"cookie":"AAAAAA","mem":1,)"
                              R"("log":"info"})",
                              c, where)
                .error(),
            error::capacity_exceeded);
  EXPECT_EQ(str(where.view()), "/consoles/4");
  EXPECT_EQ(reloco::read_json(R"({"root":"0123456789012345678901234567890123456789","consoles":[],)"
                              R"("cookie":"AAAAAA","mem":1,"log":"info"})",
                              c, where)
                .error(),
            error::out_of_bounds); // inline_string's own error
  EXPECT_EQ(str(where.view()), "/root");
}

TEST_F(JsonSerializeTest, EscapedStringsAndViews) {
  cfg::addr a;
  const char bs = '\\'; // built at run time so no tool turns the escapes into characters
  const std::string escaped = std::string(R"({"ip":"fe80::1)") + bs + "u0025eth0" + bs + R"(/64","prefix":64})";
  ASSERT_TRUE(reloco::read_json(reloco::string_view(escaped.data(), escaped.size()), a));
  EXPECT_EQ(str(a.ip.view()), "fe80::1%eth0/64");
  struct holder {
    reloco::string_view name;
  };
  reloco::string_view v;
  ASSERT_TRUE(reloco::read_json(R"("plain")", v));
  EXPECT_EQ(str(v), "plain");
  EXPECT_EQ(reloco::read_json(R"("esc\n")", v).error(), error::unsupported_operation);
  // Escaped keys still match fields.
  const std::string key = std::string("{\"") + bs + R"(u0069p":"x","prefix":1})";
  ASSERT_TRUE(reloco::read_json(reloco::string_view(key.data(), key.size()), a));
  EXPECT_EQ(str(a.ip.view()), "x");
}

TEST_F(JsonSerializeTest, NestedTypesAndTheDepthLimit) {
  RELOCO_UNSAFE("test code: pointers point at live objects the test made") {
    std::string text = R"({"v":1,"kids":[{"v":2,"kids":[]},{"v":3,"kids":[{"v":4}]}]})";
    cfg::tree t;
    ASSERT_TRUE(reloco::read_json(reloco::string_view(text.data(), text.size()), t));
    ASSERT_EQ(t.kids.size(), 2U);
    EXPECT_EQ(t.kids[1].kids[0].v, 4);
    EXPECT_EQ(to_text(t), text);
    auto j = json::try_from(t);
    ASSERT_TRUE(j);
    auto back = j.value().get<cfg::tree>();
    ASSERT_TRUE(back);
    EXPECT_EQ(back.value().kids[1].kids[0].v, 4);

    // A type nested deeper than data_max_depth converts only while the data stays shallow.
    using deep_t = cfg::nest<70>::type;
    deep_t shallow;
    ASSERT_TRUE(json::try_from(shallow)); // []
    deep_t *p = &shallow;
    auto fill = [](auto &self, auto &level, int depth) -> void {
      using elem = typename std::remove_reference_t<decltype(level)>::value_type;
      if constexpr (!std::is_same_v<elem, int>) {
        ASSERT_TRUE(level.try_push_back(elem()));
        if (depth > 0) {
          self(self, level[0], depth - 1);
        }
      }
    };
    fill(fill, *p, 68);
    EXPECT_EQ(json::try_from(shallow).error(), error::capacity_exceeded);
    reloco::string out;
    EXPECT_FALSE(reloco::write_json(shallow, out)); // the writer's own depth limit
  }
}

TEST_F(JsonSerializeTest, TypeErrors) {
  std::vector<std::byte> extra = to_cbor(sample());
  cfg::iface i;
  EXPECT_EQ(reloco::read_json("[]", i).error(), error::invalid_argument);
  EXPECT_EQ(reloco::read_json(R"({"mtu":"big"})", i).error(), error::invalid_argument);
  EXPECT_EQ(reloco::read_json(R"({"mtu":1.5})", i).error(), error::out_of_range);
  EXPECT_EQ(reloco::read_json(R"({"name":"x"} trailing)", i).error(), error::bad_message);
  extra.push_back(std::byte{0});
  EXPECT_EQ(reloco::read_cbor(view(extra), i).error(), error::bad_message);
  // A value with no enum name cannot be written.
  cfg::iface bad = sample();
  bad.log = static_cast<cfg::level>(9);
  reloco::string out;
  EXPECT_EQ(reloco::write_json(bad, out).error(), error::invalid_argument);
}

// NOLINTNEXTLINE(misc-no-recursion): as deep as the values of this test
void expect_json_uses(const json &j, reloco::allocator_ref a) {
  EXPECT_TRUE(j.get_allocator() == a);
  if (j.is_object()) {
    for (auto e : j.items()) {
      expect_json_uses(e.value(), a);
    }
  } else if (j.is_array()) {
    for (const json &e : j) {
      expect_json_uses(e, a);
    }
  }
}

void expect_owner_uses(const cfg::owner &o, reloco::allocator_ref a) {
  EXPECT_TRUE(o.name.get_allocator() == a);
  EXPECT_TRUE(o.tags.get_allocator() == a);
  for (const auto &t : o.tags) {
    EXPECT_TRUE(t.get_allocator() == a);
  }
  ASSERT_TRUE(o.note.has_value());
  EXPECT_TRUE(o.note->get_allocator() == a);
  EXPECT_TRUE(o.groups.get_allocator() == a);
  for (const auto &g : o.groups) {
    EXPECT_TRUE(g.first.get_allocator() == a);
    EXPECT_TRUE(g.second.get_allocator() == a);
  }
  for (const auto &p : o.pair) {
    EXPECT_TRUE(p.get_allocator() == a);
  }
  expect_json_uses(o.extra, a);
  EXPECT_TRUE(o.mark.text.get_allocator() == a);
}

TEST_F(JsonSerializeTest, AllocatorsPropagate) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::allocator<counted_tag<1>> doc_alloc;   // e.g. a fast work buffer for the document
    reloco::allocator<counted_tag<2>> field_alloc; // where the caller's values go
    const reloco::allocator_ref A = doc_alloc.ref();
    const reloco::allocator_ref B = field_alloc.ref();
    ASSERT_FALSE(A == B);
    const char *text = R"({"name":"n","tags":["x","y"],"note":"hi","groups":{"g":[1,2]},"pair":["p","q"],)"
                       R"("extra":{"k":[null,"v"]},"mark":"m"})";
    {
      auto doc = json::parse(text, A);
      ASSERT_TRUE(doc);
      expect_json_uses(doc.value(), A);

      // Into the caller's allocator, from the json value...
      auto o = doc.value().get<cfg::owner>(B);
      ASSERT_TRUE(o);
      expect_owner_uses(o.value(), B);
      EXPECT_EQ(str(o.value().pair[1].view()), "q");

      // Without an allocator argument, the result shares the document's.
      auto same = doc.value().get<cfg::owner>();
      ASSERT_TRUE(same);
      expect_owner_uses(same.value(), A);

      // ...and straight from the text, replacing what the members held.
      cfg::owner p;
      ASSERT_TRUE(reloco::read_json(text, p, B));
      expect_owner_uses(p, B);
      ASSERT_TRUE(doc.value().get_to(p, B));
      expect_owner_uses(p, B);

      // Writing to a json value uses the value's allocator throughout.
      auto back = json::try_from(p, A);
      ASSERT_TRUE(back);
      expect_json_uses(back.value(), A);
      EXPECT_EQ(back.value(), doc.value());
    }
    EXPECT_EQ(counted_live<1>, 0);
    EXPECT_EQ(counted_live<2>, 0);

    // Without an allocator argument, a read uses default_allocator(); with one, that allocator.
    reloco::inline_vector<reloco::string, 2> v;
    ASSERT_TRUE(reloco::read_json(R"(["a"])", v));
    EXPECT_TRUE(v[0].get_allocator() == reloco::default_allocator());
    ASSERT_TRUE(reloco::read_json(R"(["a"])", v, B));
    EXPECT_TRUE(v[0].get_allocator() == B);
    v.clear();
    EXPECT_EQ(counted_live<2>, 0);
  }
}

TEST_F(JsonSerializeTest, JsonValuesShareTheirDocumentsAllocator) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::allocator<counted_tag<3>> mine;
    reloco::allocator<counted_tag<4>> other;
    const reloco::allocator_ref A = mine.ref();
    {
      // Null, booleans and numbers carry no allocator, so they never need the default one.
      EXPECT_FALSE(static_cast<bool>(json(5).get_allocator()));
      EXPECT_FALSE(static_cast<bool>(json(nullptr).get_allocator()));
      EXPECT_TRUE(json::try_from(5, A).value().get_allocator() == A);

      json doc = json::object(A);
      auto list = doc.try_set("list", nullptr);
      ASSERT_TRUE(list);
      EXPECT_TRUE(list.value().get_allocator() == A); // took the document's allocator
      ASSERT_TRUE(list.value().try_push_back(1));
      ASSERT_TRUE(list.value().try_push_back(json::try_string("s", other.ref()).value())); // copied into A
      list.value() = json(2); // assignment keeps the entry's allocator
      EXPECT_TRUE(list.value().get_allocator() == A);
      list.value() = nullptr;
      ASSERT_TRUE(list.value().try_push_back("t"));
      ASSERT_TRUE(doc.try_set("text", json::try_string("u", other.ref()).value()));
      expect_json_uses(doc, A);
      EXPECT_EQ(counted_live<4>, 0);

      // dump() and to_cbor() can put their output elsewhere.
      auto s = doc.dump(other.ref());
      ASSERT_TRUE(s);
      EXPECT_TRUE(s.value().get_allocator() == other.ref());
      EXPECT_EQ(str(s.value().view()), R"({"list":["t"],"text":"u"})");
    }
    EXPECT_EQ(counted_live<3>, 0);
    EXPECT_EQ(counted_live<4>, 0);
  }
}

TEST_F(JsonSerializeTest, FixedPointWithoutFloatingPoint) {
  cfg::sensor s;
  ASSERT_TRUE(reloco::read_json(R"({"gain":0.1,"load":1.5,"offset":-2.25e1,"curve":[0,1,-0.5,32767.99]})", s));
  EXPECT_EQ(s.gain.raw(), 6554);  // round(0.1 * 65536)
  EXPECT_EQ(s.load.raw(), 3072U); // 1.5 * 2048
  ASSERT_TRUE(s.offset.has_value());
  EXPECT_EQ(s.offset->raw(), -(std::int64_t{45} << 31)); // -22.5 * 2^32
  ASSERT_EQ(s.curve.size(), 4U);
  EXPECT_EQ(s.curve[1].raw(), 65536);
  EXPECT_EQ(s.curve[2].raw(), -32768);
  EXPECT_EQ(s.curve[3].raw(), 2147482993); // round(32767.99 * 65536) = round(2147482992.64)

  // The shortest decimal that reads back to the same value, always with a fraction.
  EXPECT_EQ(to_text(s), R"({"gain":0.1,"load":1.5,"offset":-22.5,"curve":[0.0,1.0,-0.5,32767.99]})");

  // CBOR carries them as floats (here exactly, at the shortest width), still without an FPU.
  const auto cbor = to_cbor(s);
  cfg::sensor c;
  ASSERT_TRUE(reloco::read_cbor(view(cbor), c));
  EXPECT_EQ(c.gain, s.gain);
  EXPECT_EQ(c.offset->raw(), s.offset->raw());
  EXPECT_EQ(c.curve[3], s.curve[3]);

  // And through a json value, as float bits.
  auto j = json::try_from(s);
  ASSERT_TRUE(j);
  EXPECT_TRUE(j.value()["gain"].is_number_float());
  cfg::sensor d;
  ASSERT_TRUE(j.value().get_to(d));
  EXPECT_EQ(d.curve[3], s.curve[3]);
  EXPECT_EQ(d.load, s.load);

  // A json value dumps them as doubles, in integer arithmetic: the shortest decimal for the double, which reads
  // back to the same fixed-point value (the streamed form above is the shortest for the fixed-point step).
  auto dumped = j.value().dump();
  ASSERT_TRUE(dumped);
  EXPECT_EQ(str(dumped.value().view()),
            R"({"gain":0.100006103515625,"load":1.5,"offset":-22.5,"curve":[0.0,1.0,-0.5,32767.990005493164]})");
  cfg::sensor e;
  ASSERT_TRUE(reloco::read_json(dumped.value().view(), e));
  EXPECT_EQ(e.gain, s.gain);
  EXPECT_EQ(e.curve[3], s.curve[3]);

  // Integers are exact; out of range is an error, with the location.
  reloco::data_path where;
  ASSERT_TRUE(reloco::read_json(R"({"gain":-32768,"load":2097151,"curve":[]})", d));
  EXPECT_EQ(d.gain.raw(), INT32_MIN);
  EXPECT_EQ(reloco::read_json(R"({"gain":32768,"load":0,"curve":[]})", d, where).error(), error::out_of_range);
  EXPECT_EQ(str(where.view()), "/gain");
  EXPECT_EQ(reloco::read_json(R"({"gain":0,"load":-0.001,"curve":[]})", d, where).error(), error::out_of_range);
  EXPECT_EQ(str(where.view()), "/load");
  EXPECT_EQ(reloco::read_json(R"({"gain":"1","load":0,"curve":[]})", d, where).error(), error::invalid_argument);
  ASSERT_TRUE(reloco::read_json(R"({"gain":1e-30,"load":-0,"curve":[]})", d)); // rounds to zero
  EXPECT_EQ(d.gain.raw(), 0);
  // Half a last bit rounds away from zero.
  ASSERT_TRUE(reloco::read_json(R"({"gain":0.00000762939453125,"load":0,"curve":[]})", d)); // 2^-17
  EXPECT_EQ(d.gain.raw(), 1);
  ASSERT_TRUE(reloco::read_json(R"({"gain":-0.00000762939453125,"load":0,"curve":[]})", d));
  EXPECT_EQ(d.gain.raw(), -1);
}

TEST_F(JsonSerializeTest, FloatsWithoutFloatingPointAreWrittenInIntegerArithmetic) {
  const auto text = [](std::uint64_t bits) -> std::string {
    auto d = json::from_float_bits(bits).dump();
    return d ? str(d.value().view()) : std::string("error");
  };
  EXPECT_EQ(text(0x3FF8000000000000ULL), "1.5");
  EXPECT_EQ(text(0x3FB999999999999AULL), "0.1");
  EXPECT_EQ(text(0x3FD5555555555555ULL), "0.3333333333333333");
  EXPECT_EQ(text(0x3FEFFFFFFFFFFFFFULL), "0.9999999999999999");
  EXPECT_EQ(text(0xC00921FB54442D18ULL), "-3.141592653589793");
  EXPECT_EQ(text(0x3F50000000000000ULL), "0.0009765625"); // a power of two: the gap below is half as wide
  EXPECT_EQ(text(0x0000000000000000ULL), "0.0");
  EXPECT_EQ(text(0x8000000000000000ULL), "-0.0");
  EXPECT_EQ(text(0x4340000000000000ULL), "9007199254740992.0");                      // 2^53
  EXPECT_EQ(text(0x43EFFFFFFFFFFFFFULL), "18446744073709549568.0");                  // the largest under 2^64, exactly
  EXPECT_EQ(text(0x3B90000000000000ULL), "0.0000000000000000000008470329472543003"); // 2^-70
  EXPECT_EQ(text(0x7FF8000000000000ULL), "null");                                    // NaN, as with floating point
  EXPECT_EQ(text(0xFFF0000000000000ULL), "null");
  EXPECT_EQ(text(0xC3F0000000000000ULL), "-18446744073709551616.0"); // -2^64
  // Outside 2^-70 <= |x| <= 2^64 there is no integer form: the write fails.
  for (const std::uint64_t bits : {0x43F0000000000001ULL, 0x3B8FFFFFFFFFFFFFULL, 0x0000000000000001ULL}) {
    EXPECT_EQ(json::from_float_bits(bits).dump().error(), error::unsupported_operation);
  }
  // Every fixed_point fits: the smallest step of a 63-bit fraction, and the largest 64-bit integer part.
  using q63 = reloco::fixed_point<std::int64_t, 63>;
  using u0 = reloco::fixed_point<std::uint64_t, 0>;
  auto tiny = json::try_from(q63::from_raw(1));
  ASSERT_TRUE(tiny);
  EXPECT_EQ(str(tiny.value().dump().value().view()), "0.00000000000000000010842021724855044");
  auto huge = json::try_from(u0::from_raw(~std::uint64_t{0}));
  ASSERT_TRUE(huge);
  EXPECT_EQ(str(huge.value().dump().value().view()), "18446744073709549568.0"); // the largest double below 2^64
}

template <typename T> void limits_survive_a_double() {
  using rep = typename T::rep_type;
  for (const rep raw : {std::numeric_limits<rep>::max(), std::numeric_limits<rep>::min()}) {
    const T v = T::from_raw(raw);
    reloco::array<std::byte, 16> buf{};
    const auto n = reloco::write_cbor(v, buf.as_span());
    ASSERT_TRUE(n);
    T back = T::from_raw(1);
    ASSERT_TRUE(reloco::read_cbor(reloco::span<const std::byte>(buf).first(*n), back)); // not rounded out of range
    const auto j = json::try_from(back);
    ASSERT_TRUE(j);
    const auto again = j->template get<T>();
    ASSERT_TRUE(again);
    EXPECT_EQ(again->raw(), back.raw());
    if (raw == std::numeric_limits<rep>::min() || std::numeric_limits<rep>::digits <= 53) {
      EXPECT_EQ(back.raw(), raw); // exact in a double
    }
  }
}

TEST_F(JsonSerializeTest, FixedPointLimitsReadBack) {
  limits_survive_a_double<reloco::fixed_point<std::int64_t, 32>>();
  limits_survive_a_double<reloco::fixed_point<std::int64_t, 62>>();
  limits_survive_a_double<reloco::fixed_point<std::uint64_t, 0>>();
  limits_survive_a_double<reloco::fixed_point<std::uint64_t, 11>>();
  limits_survive_a_double<reloco::fixed_point<std::int32_t, 16>>();
}

TEST_F(JsonSerializeTest, AllocationFailuresLeakNothing) {
  RELOCO_UNSAFE("test code: the test runs on one thread, and its file-level state is touched only by it") {
    reloco::allocator<budget_allocator_tag> alloc;
    const cfg::iface v = sample();
    bool done = false;
    for (long allowed = 0; allowed < 40 && !done; ++allowed) {
      budget = allowed;
      auto j = json::try_from(v, alloc.ref());
      budget = -1;
      if (j) {
        done = true;
        auto d = j.value().dump();
        ASSERT_TRUE(d) << reloco::error_name(d.error()) << " after " << allowed;
        EXPECT_EQ(str(d.value().view()), sample_text);
      } else {
        EXPECT_EQ(j.error(), error::allocation_failed);
      }
    }
    EXPECT_TRUE(done);
  }
}

} // namespace
