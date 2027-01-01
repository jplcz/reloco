// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// crdt.hpp: devices that change things on their own, and hear of each other in any order. Against a simple model, in
// which the last change of all that are known counts.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/crdt.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/measured_allocator.hpp>
#include <reloco/random.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::crdt_counter;
using reloco::crdt_map;
using reloco::crdt_version;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = reloco::vector<std::byte>;

reloco::allocator_ref memory() { return reloco::default_allocator(); }
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
span<const std::byte> of(const std::string &s RELOCO_LIFETIMEBOUND) {
  return span<const char>(s.data(), s.size()).as_bytes();
}
std::string text(span<const std::byte> b) {
  std::string s;
  for (const std::byte c : b) {
    s.push_back(static_cast<char>(c));
  }
  return s;
}
std::map<std::string, std::string> all_of(const crdt_map &m) {
  std::map<std::string, std::string> all;
  m.for_each([&all](string_view k, span<const std::byte> v) { all[std::string(k.to_std())] = text(v); });
  EXPECT_EQ(all.size(), m.size());
  return all;
}
bytes since(const crdt_map &m, const crdt_version &known) {
  bytes b;
  EXPECT_TRUE(m.try_encode_since(known, b));
  return b;
}
bytes all_bytes(const crdt_map &m) { return since(m, crdt_version(memory())); }
bytes of_counter(const crdt_counter &c) {
  bytes b;
  EXPECT_TRUE(c.try_encode(b));
  return b;
}

/** @brief Each tells each other one all that it knows, twice. */
void tell_all(std::vector<crdt_map> &all) {
  for (std::size_t k = 0; k < 2 * all.size() * all.size(); ++k) {
    const bytes b = all_bytes(all.at(k % all.size()));
    ASSERT_TRUE(all.at(k / all.size() % all.size()).try_merge(view(b)));
  }
}

TEST(Crdt, CounterIsTheSumOfAll) {
  std::vector<crdt_counter> all;
  for (std::uint64_t i = 0; i < 4; ++i) {
    all.emplace_back(i * 1000U, memory());
  }
  reloco::xoshiro256ss random(1);
  std::int64_t sum = 0;
  std::vector<bytes> sent;
  for (int k = 0; k < 2000; ++k) {
    crdt_counter &c = all.at(random.next() % all.size());
    if (random.next() % 3 == 0) {
      sent.push_back(of_counter(c));
    } else if (random.next() % 2 == 0 && !sent.empty()) {
      EXPECT_TRUE(c.try_merge(view(sent.at(random.next() % sent.size()))));
    } else {
      const auto n = static_cast<std::int64_t>(random.next() % 2001U) - 1000;
      EXPECT_TRUE(c.try_add(n));
      sum += n;
    }
  }
  for (std::size_t k = 0; k < 2 * all.size() * all.size(); ++k) {
    const bytes b = of_counter(all.at(k % all.size()));
    ASSERT_TRUE(all.at(k / all.size() % all.size()).try_merge(view(b)));
  }
  const bytes b = of_counter(all.at(0));
  for (crdt_counter &c : all) {
    EXPECT_EQ(c.value(), sum);
    EXPECT_FALSE(c.try_merge(view(b)).value_or(true)); // nothing new
  }
}

TEST(Crdt, CounterAtItsLimits) {
  crdt_counter c(7, memory());
  constexpr std::int64_t least = std::numeric_limits<std::int64_t>::min();
  ASSERT_TRUE(c.try_add(least));
  EXPECT_EQ(c.value(), least);
  EXPECT_EQ(c.try_add(least).error(), error::integer_overflow);
  EXPECT_EQ(c.value(), least);
  ASSERT_TRUE(c.try_add(std::numeric_limits<std::int64_t>::max()));
  EXPECT_EQ(c.value(), -1);
}

TEST(Crdt, Versions) {
  crdt_version a(memory());
  crdt_version b(memory());
  ASSERT_TRUE(a.try_raise(5, 10) && a.try_raise(~std::uint64_t{0}, 1) && a.try_raise(0, 3) && a.try_raise(5, 4));
  EXPECT_TRUE(a.try_raise(9, 0));
  EXPECT_EQ(a.entries().size(), 3U);
  EXPECT_EQ(a.count(5), 10U);
  EXPECT_TRUE(a.includes(b) && !b.includes(a));
  ASSERT_TRUE(b.try_raise(5, 12) && b.try_raise(6, 1));
  EXPECT_FALSE(a.includes(b) || b.includes(a));
  bytes sent;
  ASSERT_TRUE(a.try_encode(sent));
  auto c = crdt_version::try_decode(view(sent), memory());
  ASSERT_TRUE(c);
  EXPECT_EQ(*c, a);
  c->keep_common(b);
  EXPECT_EQ(c->entries().size(), 1U);
  EXPECT_EQ(c->count(5), 10U);
  ASSERT_TRUE(a.try_join(b));
  EXPECT_TRUE(a.includes(b));
  EXPECT_EQ(a.entries().size(), 4U);
  for (std::size_t n = 0; n < sent.size(); ++n) {
    EXPECT_EQ(crdt_version::try_decode(view(sent).first(n), memory()).error(), error::bad_message);
  }
  for (const auto &wrong : {std::string("\x01\x05\x00", 3), std::string("\x02\x05\x01\x00\x01", 5),
                            std::string("\x00\x00", 2), std::string("\xFF\xFF\xFF\xFF\x7F", 5)}) {
    EXPECT_EQ(crdt_version::try_decode(of(wrong), memory()).error(), error::bad_message);
  }
}

TEST(Crdt, MapForOne) {
  crdt_map m(1, memory());
  EXPECT_FALSE(m.find("a"));
  EXPECT_FALSE(m.try_erase("a").value_or(true));
  ASSERT_TRUE(m.try_set("b", of("1")) && m.try_set("a", of("")) && m.try_set("b", of("2")));
  EXPECT_EQ(all_of(m), (std::map<std::string, std::string>{{"a", ""}, {"b", "2"}}));
  EXPECT_TRUE(m.try_erase("b").value_or(false));
  EXPECT_FALSE(m.find("b") || m.try_erase("b").value_or(true));
  EXPECT_EQ(m.size(), 1U);
  EXPECT_EQ(m.removed(), 1U);
  ASSERT_TRUE(m.try_set("b", of("3")));
  EXPECT_EQ(m.removed(), 0U);
  EXPECT_EQ(m.version().count(1), 5U);
}

// What knew of the other wins, whatever the numbers of the devices are.
TEST(Crdt, TheLastChangeCounts) {
  for (const bool first : {false, true}) {
    crdt_map a(first ? 1 : 2, memory());
    crdt_map b(first ? 2 : 1, memory());
    ASSERT_TRUE(a.try_set("x", of("old")) && a.try_set("y", of("1")) && a.try_set("z", of("1")));
    ASSERT_TRUE(b.try_merge(view(all_bytes(a))).value_or(false));
    ASSERT_TRUE(b.try_set("x", of("new")) && b.try_erase("y"));
    ASSERT_TRUE(a.try_merge(view(since(b, a.version()))).value_or(false));
    EXPECT_EQ(all_of(a), (std::map<std::string, std::string>{{"x", "new"}, {"z", "1"}}));
    EXPECT_EQ(all_of(a), all_of(b));
    // Neither knows of the other: the same one on both.
    ASSERT_TRUE(a.try_set("x", of("from a")) && b.try_set("x", of("from b")));
    const bytes of_a = since(a, b.version());
    ASSERT_TRUE(a.try_merge(view(since(b, a.version()))) && b.try_merge(view(of_a)));
    EXPECT_EQ(all_of(a), all_of(b));
    EXPECT_EQ(all_of(a)["x"], first ? "from b" : "from a");
  }
}

struct change {
  std::uint64_t time{0};
  std::uint64_t replica{0};
  bool gone{false};
  std::string value;
};
/** @brief A device, and next to it what it should have: the greatest change for each key. */
struct device {
  explicit device(std::uint64_t n) : number(n), real(n, memory()) {}
  std::uint64_t number;
  crdt_map real;
  std::map<std::string, change> model;
  std::uint64_t clock{0};

  void put(const std::string &key, const change &c) {
    change &mine = model[key]; // with time 0 if it is new
    if (std::pair(c.time, c.replica) > std::pair(mine.time, mine.replica)) {
      mine = c;
    }
    clock = std::max(clock, c.time);
  }
  void check() const {
    std::map<std::string, std::string> expected;
    for (const auto &[k, c] : model) {
      if (!c.gone) {
        expected[k] = c.value;
      }
    }
    ASSERT_EQ(all_of(real), expected);
  }
};

TEST(Crdt, AnyOrderGivesTheSame) {
  for (std::uint64_t seed = 1; seed <= 20; ++seed) {
    reloco::xoshiro256ss random(seed);
    std::vector<device> all;
    for (std::uint64_t i = 0; i < 4; ++i) {
      all.emplace_back(random.next());
    }
    struct message {
      bytes data;
      std::map<std::string, change> model;
    };
    std::vector<message> sent;
    for (int k = 0; k < 600; ++k) {
      const crdt_version other = all.at(random.next() % all.size()).real.version().try_clone(memory()).value();
      device &d = all.at(random.next() % all.size());
      const std::uint64_t what = random.next() % 8;
      if (what < 4) {
        const std::string key(1 + random.next() % 2, static_cast<char>('a' + random.next() % 5));
        const change c{d.clock + 1, d.number, what == 0, std::to_string(k)};
        if (!c.gone) {
          ASSERT_TRUE(d.real.try_set(string_view(key.data(), key.size()), of(c.value)));
          d.put(key, c);
        } else if (d.real.try_erase(string_view(key.data(), key.size())).value_or(false)) {
          d.put(key, c);
        }
      } else if (what < 6) { // for one that knows as much as another one
        sent.push_back({since(d.real, other), d.model});
      } else if (!sent.empty()) { // old ones, too, and the same again
        const message &m = sent.at(random.next() % sent.size());
        const auto merged = d.real.try_merge(view(m.data));
        if (merged) {
          for (const auto &[key, c] : m.model) {
            d.put(key, c);
          }
        } else {
          ASSERT_EQ(merged.error(), error::invalid_state); // it builds on one that did not come
        }
      }
      d.check();
    }
    for (std::size_t k = 0; k < 2 * all.size() * all.size(); ++k) {
      const std::size_t to = k / all.size() % all.size();
      const bytes b = since(all.at(k % all.size()).real, all.at(to).real.version());
      ASSERT_TRUE(all.at(to).real.try_merge(view(b)));
    }
    for (const device &d : all) {
      ASSERT_EQ(all_of(d.real), all_of(all.at(0).real));
      ASSERT_EQ(d.real.version(), all.at(0).real.version());
      ASSERT_EQ(d.real.removed(), all.at(0).real.removed());
    }
  }
}

crdt_version everybody(const std::vector<crdt_map> &all) {
  crdt_version v = all.at(0).version().try_clone(memory()).value();
  for (const crdt_map &m : all) {
    v.keep_common(m.version());
  }
  return v;
}

TEST(Crdt, ForgettingRemovedKeys) {
  std::vector<crdt_map> all;
  for (std::uint64_t n = 1; n <= 3; ++n) {
    all.emplace_back(n, memory());
  }
  const reloco::array<std::uint64_t, 3> members{1, 2, 3};
  ASSERT_TRUE(all.at(0).try_set("k", of("v")));
  const bytes old = all_bytes(all.at(0)); // on its way for long
  ASSERT_TRUE(all.at(1).try_merge(view(old)) && all.at(1).try_erase("k"));
  const bytes erased = all_bytes(all.at(1));
  ASSERT_TRUE(all.at(0).try_merge(view(erased)));
  crdt_version known = everybody(all);
  EXPECT_EQ(all.at(0).forget_removed(known, members.as_span()), 0U); // the third one has not heard of it
  tell_all(all);
  known = everybody(all);
  EXPECT_EQ(all.at(0).forget_removed(known, {}), 0U);
  for (crdt_map &m : all) {
    EXPECT_EQ(m.forget_removed(known, members.as_span()), 1U);
    EXPECT_EQ(m.removed(), 0U);
    EXPECT_FALSE(m.try_merge(view(old)).value_or(true)); // it does not come back
    EXPECT_FALSE(m.find("k"));
  }
}

TEST(Crdt, DamagedMessages) {
  crdt_map a(1, memory());
  ASSERT_TRUE(a.try_set("key", of("value")) && a.try_set("other", of("")) && a.try_erase("key"));
  const bytes good = all_bytes(a);
  reloco::xoshiro256ss random(3);
  for (std::size_t n = 0; n < good.size(); ++n) {
    crdt_map b(2, memory());
    EXPECT_EQ(b.try_merge(view(good).first(n)).error(), error::bad_message);
    for (int k = 0; k < 50; ++k) {
      bytes bad = good.try_clone().value();
      bad[n] = static_cast<std::byte>(random.next());
      const auto r = b.try_merge(view(bad)); // it may be good, but never break anything
      EXPECT_TRUE(r || r.error() == error::bad_message || r.error() == error::invalid_state);
      std::ignore = all_of(b);
    }
  }
}

// Whenever the memory ends, nothing has changed, and the same message works later.
TEST(Crdt, WithoutMemory) {
  crdt_map from(1, memory());
  for (int i = 0; i < 40; ++i) {
    const std::string key = "a rather long key " + std::to_string(i);
    ASSERT_TRUE(from.try_set(string_view(key.data(), key.size()), of(std::string(30, 'x'))));
    if (i % 3 == 0) {
      ASSERT_TRUE(from.try_erase(string_view(key.data(), key.size())));
    }
  }
  const bytes message = all_bytes(from);
  bool done = false;
  for (std::size_t limit = 0; !done; limit += 200) {
    ASSERT_LT(limit, 200000U);
    reloco::measured_allocator few("few", memory(), limit);
    crdt_map to(2, few.ref());
    if (!to.try_set("mine", of("1"))) {
      EXPECT_EQ(to.size(), 0U);
      EXPECT_EQ(to.version().count(2), 0U);
      continue;
    }
    const auto r = to.try_merge(view(message));
    if (!r) {
      EXPECT_EQ(r.error(), error::allocation_failed);
      EXPECT_EQ(all_of(to), (std::map<std::string, std::string>{{"mine", "1"}}));
      EXPECT_EQ(to.removed(), 0U);
      continue;
    }
    done = true;
    EXPECT_EQ(to.size(), from.size() + 1U);
    EXPECT_EQ(to.removed(), from.removed());
  }
}

} // namespace
