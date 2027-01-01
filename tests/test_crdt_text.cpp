// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// crdt_text.hpp: several people edit a text, and hear of each other in any order. Against the tree of Fugue written
// down as in the paper, with one node for each letter and no thought of speed.

#include <gtest/gtest.h>

#include <reloco/crdt_text.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/measured_allocator.hpp>
#include <reloco/random.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::crdt_text;
using reloco::crdt_text_change;
using reloco::crdt_text_version;
using reloco::error;
using reloco::span;
using reloco::string_view;
using bytes = reloco::vector<std::byte>;

reloco::allocator_ref memory() { return reloco::default_allocator(); }
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
std::string str(string_view s) { return std::string(s.to_std()); }

std::string all_of(const crdt_text &t) {
  std::string s;
  t.for_each_part(0, t.size(), [&s](string_view part) { s += part.to_std(); });
  EXPECT_EQ(s.size(), t.size());
  return s;
}
crdt_text_version version(const crdt_text &t) { return t.try_version(memory()).value(); }
bytes since(const crdt_text &t, const crdt_text_version &known) {
  bytes b;
  EXPECT_TRUE(t.try_encode_since(known, b));
  return b;
}
bytes all_bytes(const crdt_text &t) { return since(t, crdt_text_version(memory())); }
/** @brief Each of two tells the other one what that does not know. */
void exchange(crdt_text &a, crdt_text &b) {
  const bytes for_a = since(b, version(a));
  const bytes for_b = since(a, version(b));
  ASSERT_TRUE(a.try_merge(view(for_a)) && b.try_merge(view(for_b)));
  ASSERT_EQ(all_of(a), all_of(b));
}

using id = std::pair<std::uint64_t, std::uint64_t>; // device and number
struct node {
  char letter{0};
  bool has_parent{false};
  id parent{};
  bool behind{true};
};
/** @brief The set of all letters, and of the erased ones; the text is a function of these. */
struct model {
  std::map<id, node> letters;
  std::set<id> erased;
  std::uint64_t next{0};

  struct kids {
    std::vector<id> before; // in the order of their numbers, as the map is
    std::vector<id> behind;
  };
  static void push(std::vector<std::pair<id, bool>> &open, const std::vector<id> &v) {
    for (std::size_t k = v.size(); k != 0; --k) {
      open.emplace_back(v.at(k - 1), false);
    }
  }
  [[nodiscard]] std::vector<id> order() const {
    std::map<id, kids> below;
    std::vector<id> tops;
    for (const auto &[i, n] : letters) {
      (!n.has_parent ? tops : n.behind ? below[n.parent].behind : below[n.parent].before).push_back(i);
    }
    std::vector<id> out;
    std::vector<std::pair<id, bool>> open; // true: its letter is next
    push(open, tops);
    while (!open.empty()) {
      const auto [i, is_letter] = open.at(open.size() - 1);
      open.resize(open.size() - 1);
      if (is_letter) {
        out.push_back(i);
        continue;
      }
      push(open, below[i].behind);
      open.emplace_back(i, true);
      push(open, below[i].before);
    }
    return out;
  }
  [[nodiscard]] std::string text() const {
    std::string s;
    for (const id &i : order()) {
      if (erased.count(i) == 0) {
        s.push_back(letters.at(i).letter);
      }
    }
    return s;
  }
  void insert(std::uint64_t me, std::size_t at, const std::string &what) {
    const std::vector<id> all = order();
    std::size_t behind = 0; // the place after the letter to the left
    for (std::size_t seen = 0; seen < at; ++behind) {
      seen += erased.count(all.at(behind)) == 0 ? 1U : 0U;
    }
    node n;
    n.has_parent = behind != 0;
    if (behind != 0) {
      n.parent = all.at(behind - 1);
    }
    for (const auto &[i, other] : letters) {
      if (other.behind && other.has_parent == n.has_parent && (!n.has_parent || other.parent == n.parent)) {
        n = node{0, true, all.at(behind), false};
        break;
      }
    }
    for (const char c : what) {
      n.letter = c;
      const id i{me, next++};
      letters[i] = n;
      n = node{0, true, i, true};
    }
  }
  void erase(std::size_t at, std::size_t count) {
    std::size_t seen = 0;
    for (const id &i : order()) {
      if (erased.count(i) == 0) {
        if (seen >= at && seen - at < count) {
          erased.insert(i);
        }
        ++seen;
      }
    }
  }
  void join(const model &o) {
    for (const auto &[i, n] : o.letters) {
      letters[i] = n;
    }
    for (const id &i : o.erased) {
      erased.insert(i);
    }
  }
};

struct person {
  explicit person(std::uint64_t n) : number(n), real(n, memory()) {}
  std::uint64_t number;
  crdt_text real;
  model expected;
  std::string shown; // what the callback made
};

TEST(CrdtText, ForOne) {
  crdt_text t(1, memory());
  EXPECT_TRUE(t.empty());
  EXPECT_EQ(t.part_at(0), "");
  ASSERT_TRUE(t.try_insert(0, "world") && t.try_insert(0, "Hello ") && t.try_insert(11, "!") && t.try_insert(5, ","));
  EXPECT_EQ(all_of(t), "Hello, world!");
  ASSERT_TRUE(t.try_replace(7, 12, "you") && t.try_erase(0, 1) && t.try_insert(0, "h") && t.try_erase(3, 3));
  EXPECT_EQ(all_of(t), "hello, you!");
  EXPECT_EQ(t.try_insert(12, "x").error(), error::out_of_range);
  EXPECT_EQ(t.try_erase(3, 2).error(), error::out_of_range);
  EXPECT_EQ(t.try_erase(3, 12).error(), error::out_of_range);
  std::string part;
  t.for_each_part(3, 9, [&part](string_view s) { part += s.to_std(); });
  EXPECT_EQ(part, "lo, yo");
  ASSERT_TRUE(t.try_erase(0, t.size()));
  EXPECT_TRUE(t.empty());
  ASSERT_TRUE(t.try_insert(0, "again"));
  EXPECT_EQ(all_of(t), "again");
}

// Two people type a word at the same place at once: the words are not mixed, in either direction of typing.
TEST(CrdtText, WordsStayTogether) {
  for (const bool backwards : {false, true}) {
    crdt_text a(1, memory());
    crdt_text b(2, memory());
    ASSERT_TRUE(a.try_insert(0, "[]"));
    exchange(a, b);
    const std::string first = "milk";
    const std::string second = "bread";
    for (std::size_t k = 0; k < first.size(); ++k) {
      ASSERT_TRUE(a.try_insert(backwards ? 1 : 1 + k, sv(first.substr(backwards ? first.size() - 1 - k : k, 1))));
    }
    for (std::size_t k = 0; k < second.size(); ++k) {
      ASSERT_TRUE(b.try_insert(backwards ? 1 : 1 + k, sv(second.substr(backwards ? second.size() - 1 - k : k, 1))));
    }
    exchange(a, b);
    const std::string all = all_of(a);
    EXPECT_TRUE(all == "[milkbread]" || all == "[breadmilk]") << all;
  }
}

void random_edit(person &p, reloco::xoshiro256ss &random) {
  const std::size_t size = p.real.size();
  if (random.next() % 3 == 0 && size != 0) {
    const std::size_t at = random.next() % size;
    const std::size_t count = std::min<std::size_t>(size - at, 1 + random.next() % 6);
    ASSERT_TRUE(p.real.try_erase(at, at + count));
    p.expected.erase(at, count);
    p.shown.erase(at, count);
    return;
  }
  const std::size_t at = random.next() % (size + 1);
  const std::string what(1 + random.next() % 4, static_cast<char>('a' + random.next() % 26));
  ASSERT_TRUE(p.real.try_insert(at, sv(what)));
  p.expected.insert(p.number, at, what);
  p.shown.insert(at, what);
}
reloco::result<bool> merge(person &p, const bytes &b) {
  return p.real.try_merge(
      view(b), [&p](const crdt_text_change &c) noexcept { p.shown.replace(c.at, c.erased, str(c.inserted)); });
}

TEST(CrdtText, AnyOrderGivesTheTreeOfThePaper) {
  for (std::uint64_t seed = 1; seed <= 40; ++seed) {
    reloco::xoshiro256ss random(seed);
    std::vector<person> all;
    for (std::uint64_t i = 0; i < 4; ++i) {
      all.emplace_back(random.next());
    }
    struct message {
      bytes data;
      model from;
    };
    std::vector<message> sent;
    for (int k = 0; k < 250; ++k) {
      const crdt_text_version other = version(all.at(random.next() % all.size()).real);
      person &p = all.at(random.next() % all.size());
      const std::uint64_t what = random.next() % 8;
      if (what < 5) {
        random_edit(p, random);
      } else if (what == 5) {
        sent.push_back({since(p.real, other), p.expected});
      } else if (!sent.empty()) { // old ones, too, and the same again
        const message &m = sent.at(random.next() % sent.size());
        if (const auto r = merge(p, m.data)) {
          p.expected.join(m.from);
        } else {
          ASSERT_EQ(r.error(), error::invalid_state); // it builds on one that did not come
        }
      }
      ASSERT_EQ(all_of(p.real), p.expected.text()) << seed << " " << k;
      ASSERT_EQ(p.shown, all_of(p.real));
    }
    for (std::size_t k = 0; k < 2 * all.size() * all.size(); ++k) {
      const std::size_t to = k / all.size() % all.size();
      const bytes b = since(all.at(k % all.size()).real, version(all.at(to).real));
      const model from = all.at(k % all.size()).expected;
      ASSERT_TRUE(merge(all.at(to), b));
      all.at(to).expected.join(from);
      ASSERT_EQ(all_of(all.at(to).real), all.at(to).expected.text());
      ASSERT_EQ(all.at(to).shown, all_of(all.at(to).real));
    }
    const std::string text = all_of(all.at(0).real);
    const bytes saved = all_bytes(all.at(0).real);
    for (const person &p : all) {
      ASSERT_EQ(all_of(p.real), text);
    }
    crdt_text loaded(random.next(), memory());
    ASSERT_TRUE(loaded.try_merge(view(saved)).value_or(false));
    ASSERT_EQ(all_of(loaded), text);
    ASSERT_FALSE(loaded.try_merge(view(saved)).value_or(true));
  }
}

TEST(CrdtText, AnchorsStayAtTheirLetters) {
  crdt_text a(1, memory());
  crdt_text b(2, memory());
  ASSERT_TRUE(a.try_insert(0, "one two three"));
  exchange(a, b);
  const auto begin = a.anchor(0);
  const auto two = a.anchor(7); // after "two"
  const auto end = a.anchor(1000);
  ASSERT_TRUE(b.try_insert(0, "zero ") && b.try_erase(13, 18) && b.try_insert(5, "half "));
  exchange(a, b);
  EXPECT_EQ(all_of(a), "zero half one two ");
  for (const crdt_text *t : {&a, &b}) {
    RELOCO_UNSAFE("the texts live on") {
      EXPECT_EQ(t->position(begin).value(), 0U);
      EXPECT_EQ(t->position(two).value(), 17U);
      EXPECT_EQ(t->position(end).value(), 18U); // where its letter was
    }
  }
  ASSERT_TRUE(a.try_insert(3, "xyz"));
  const auto unknown = a.anchor(5);
  EXPECT_EQ(b.position(unknown).error(), error::not_found);
  for (std::size_t at = 0; at <= a.size(); ++at) {
    EXPECT_EQ(a.position(a.anchor(at)).value(), at);
  }
}

TEST(CrdtText, AMissingMessage) {
  crdt_text a(1, memory());
  crdt_text b(2, memory());
  ASSERT_TRUE(a.try_insert(0, "one"));
  const crdt_text_version one = version(a);
  ASSERT_TRUE(a.try_erase(0, 1) && a.try_insert(2, " two"));
  const bytes second = since(a, one);
  EXPECT_EQ(b.try_merge(view(second)).error(), error::invalid_state);
  EXPECT_TRUE(b.empty());
  const bytes all = all_bytes(a);
  EXPECT_TRUE(b.try_merge(view(all)).value_or(false));
  EXPECT_FALSE(b.try_merge(view(second)).value_or(true));
  EXPECT_EQ(all_of(b), "ne two");
}

TEST(CrdtText, DamagedMessages) {
  crdt_text a(1, memory());
  crdt_text c(300, memory());
  ASSERT_TRUE(a.try_insert(0, "some text") && a.try_erase(2, 4));
  exchange(a, c);
  ASSERT_TRUE(c.try_insert(3, "other") && c.try_erase(1, 5) && c.try_insert(0, "x"));
  exchange(a, c);
  const bytes good = all_bytes(a);
  reloco::xoshiro256ss random(3);
  for (std::size_t n = 0; n < good.size(); ++n) {
    crdt_text b(2, memory());
    EXPECT_EQ(b.try_merge(view(good).first(n)).error(), error::bad_message);
    ASSERT_TRUE(b.try_insert(0, "mine"));
    for (int k = 0; k < 100; ++k) {
      bytes bad = good.try_clone().value();
      bad[n] = static_cast<std::byte>(random.next());
      std::string shown = all_of(b);
      const std::string before = shown;
      const auto r = b.try_merge(
          view(bad), [&shown](const crdt_text_change &e) noexcept { shown.replace(e.at, e.erased, str(e.inserted)); });
      EXPECT_TRUE(r || r.error() == error::bad_message || r.error() == error::invalid_state);
      EXPECT_EQ(all_of(b), r ? shown : before);
    }
  }
}

// Whenever the memory ends, nothing has changed, and the same works later.
TEST(CrdtText, WithoutMemory) {
  crdt_text from(1, memory());
  reloco::xoshiro256ss random(5);
  for (int i = 0; i < 300; ++i) {
    ASSERT_TRUE(from.try_insert(random.next() % (from.size() + 1), "ab"));
    if (i % 3 == 0) {
      const std::size_t at = random.next() % from.size();
      ASSERT_TRUE(from.try_erase(at, at + 1));
    }
  }
  const bytes message = all_bytes(from);
  bool done = false;
  for (std::size_t limit = 0; !done; limit += 500) {
    ASSERT_LT(limit, 500000U);
    reloco::measured_allocator few("few", memory(), limit);
    crdt_text to(2, few.ref());
    if (!to.try_insert(0, "mine")) {
      EXPECT_TRUE(to.empty());
      continue;
    }
    const auto r = to.try_merge(view(message));
    if (!r) {
      EXPECT_EQ(r.error(), error::allocation_failed);
      EXPECT_EQ(all_of(to), "mine");
      continue;
    }
    done = true;
    EXPECT_EQ(to.size(), from.size() + 4U);
  }
}

// A long text, typed with jumps: what each change costs, and how large it is.
TEST(CrdtText, LongText) {
  using clock = std::chrono::steady_clock;
  const auto ms = [](clock::time_point from) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - from).count();
  };
  constexpr int edits = 100000;
  crdt_text t(1, memory());
  std::string shown;
  reloco::xoshiro256ss random(9);
  std::size_t at = 0;
  auto start = clock::now();
  for (int i = 0; i < edits; ++i) {
    if (i % 12 == 0) {
      at = random.next() % (t.size() + 1);
    }
    if (i % 7 == 0 && at != 0) {
      --at;
      ASSERT_TRUE(t.try_erase(at, at + 1));
      shown.erase(at, 1);
    } else {
      const std::string c(1, static_cast<char>('a' + i % 26));
      ASSERT_TRUE(t.try_insert(at, sv(c)));
      shown.insert(at, c);
      ++at;
    }
  }
  RecordProperty("ms_for_all_edits", static_cast<int>(ms(start)));
  ASSERT_EQ(all_of(t), shown);
  const bytes saved = all_bytes(t);
  start = clock::now();
  crdt_text other(2, memory());
  ASSERT_TRUE(other.try_merge(view(saved)));
  RecordProperty("ms_to_load", static_cast<int>(ms(start)));
  RecordProperty("bytes_saved", static_cast<int>(saved.size()));
  ASSERT_EQ(all_of(other), shown);
}

} // namespace
