// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// raft.hpp: whole clusters on a simulated network that loses, doubles, delays and reorders messages, with machines that
// crash and forget what was not synced. What Raft promises is checked at each step.

#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/byte_cursor.hpp>
#include <reloco/duration.hpp>
#include <reloco/error.hpp>
#include <reloco/instant.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/raft.hpp>
#include <reloco/random.hpp>
#include <reloco/span.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace {

namespace raft = reloco::raft;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::result;
using reloco::span;
using bytes = std::vector<std::byte>;

void append(bytes &to, span<const std::byte> what) {
  for (const std::byte b : what) {
    to.push_back(b);
  }
}
bytes number(std::uint64_t v) {
  bytes b;
  for (unsigned i = 0; i < 8; ++i) {
    b.push_back(static_cast<std::byte>(v >> (56U - 8U * i) & 0xFFU));
  }
  return b;
}
std::uint64_t to_number(span<const std::byte> b) {
  std::uint64_t v = 0;
  for (const std::byte x : b) {
    v = v << 8U | std::to_integer<std::uint64_t>(x);
  }
  return v;
}

struct stored {
  std::uint64_t term{0};
  raft::entry_kind kind{};
  bytes data{};
};
/** @brief What is on a disk. */
struct disk {
  raft::ballot ballot{};
  raft::snapshot snapshot{};
  bytes state{};
  std::vector<stored> entries{};
};

/** @brief A log in memory. What was not synced is gone after a `crash`. */
class test_log {
public:
  explicit test_log(const raft::members &all) {
    now_->snapshot.members = all;
    *safe_ = *now_;
  }
  void crash() const { *now_ = *safe_; }
  void fail(error e) const { *failure_ = e; }
  /** @brief Saves the state after `s.index`, and forgets the entries up to there. */
  void compact(raft::snapshot s, const bytes &state) const {
    s.size = state.size();
    std::vector<stored> rest;
    for (std::uint64_t i = s.index + 1; i <= last(); ++i) {
      rest.push_back(now_->entries.at(static_cast<std::size_t>(i - now_->snapshot.index - 1)));
    }
    now_->snapshot = s;
    now_->state = state;
    now_->entries = rest;
    *safe_ = *now_;
  }
  [[nodiscard]] bytes state() const { return now_->state; }

  [[nodiscard]] result<raft::ballot> ballot() const { return now_->ballot; }
  result<void> save(const raft::ballot &b) const {
    now_->ballot = b;
    return done();
  }
  [[nodiscard]] const raft::snapshot &snapshot() const RELOCO_LIFETIMEBOUND { return now_->snapshot; }
  [[nodiscard]] std::uint64_t last() const { return now_->snapshot.index + now_->entries.size(); }
  [[nodiscard]] result<std::uint64_t> term_at(std::uint64_t index) const {
    if (index == now_->snapshot.index) {
      return now_->snapshot.term;
    }
    if (index < now_->snapshot.index || index > last()) {
      ADD_FAILURE() << "no entry " << index;
      return reloco::unexpected(error::out_of_range);
    }
    return now_->entries.at(static_cast<std::size_t>(index - now_->snapshot.index - 1)).term;
  }
  [[nodiscard]] result<raft::entry> at(std::uint64_t index) const RELOCO_LIFETIMEBOUND {
    if (index <= now_->snapshot.index || index > last()) {
      ADD_FAILURE() << "no entry " << index;
      return reloco::unexpected(error::out_of_range);
    }
    const stored &s = now_->entries.at(static_cast<std::size_t>(index - now_->snapshot.index - 1));
    raft::entry e;
    e.term = s.term;
    e.kind = s.kind;
    e.data = s.data;
    return e;
  }
  result<void> append(const raft::entry &e) const {
    stored s;
    s.term = e.term;
    s.kind = e.kind;
    ::append(s.data, e.data);
    now_->entries.push_back(s);
    return done();
  }
  result<void> cut(std::uint64_t index) const {
    now_->entries.resize(static_cast<std::size_t>(index - now_->snapshot.index - 1));
    return done();
  }
  result<void> sync() const {
    *safe_ = *now_;
    return done();
  }
  result<std::size_t> read_snapshot(std::uint64_t offset, span<std::byte> to) const {
    const bytes state = now_->state;
    const auto from = span<const std::byte>(state).subspan(static_cast<std::size_t>(offset));
    const std::size_t n = std::min<std::size_t>({from.size(), to.size(), 7}); // it takes several
    to.first(n).copy_from(from.first(n));
    return n;
  }
  result<void> write_snapshot(const raft::snapshot &s, std::uint64_t offset, span<const std::byte> part,
                              bool last_one) const {
    if (offset == 0) {
      coming_->clear();
    }
    EXPECT_EQ(coming_->size(), offset);
    ::append(*coming_, part);
    if (last_one) {
      EXPECT_EQ(coming_->size(), s.size);
      now_->snapshot = s;
      now_->state = *coming_;
      now_->entries.clear();
      *safe_ = *now_;
    }
    return done();
  }

private:
  [[nodiscard]] result<void> done() const {
    return failure_->has_value() ? result<void>(reloco::unexpected(**failure_)) : result<void>();
  }
  const test_cell<disk> now_{};
  const test_cell<disk> safe_{};
  const test_cell<bytes> coming_{};
  const test_cell<reloco::optional<error>> failure_{};
};
using node = raft::node<const test_log>;

raft::members first(std::uint32_t count) {
  raft::members all;
  for (std::uint32_t i = 1; i <= count; ++i) {
    EXPECT_TRUE(all.set({i, true}));
  }
  return all;
}

/** @brief The state on one machine: how many commands were applied, and all of them in one number. */
struct state {
  std::uint64_t count{0};
  std::uint64_t sum{0};
  void apply(std::uint64_t command) {
    ++count;
    sum = sum * 1099511628211U + command;
  }
  [[nodiscard]] bytes save() const {
    bytes b = number(count);
    const bytes more = number(sum);
    append(b, more);
    return b;
  }
  void load(const bytes &b) {
    count = to_number(span<const std::byte>(b).first(8));
    sum = to_number(span<const std::byte>(b).subspan(8));
  }
};
struct in_flight {
  std::uint64_t at{0};
  raft::node_id from{0};
  raft::node_id to{0};
  bytes data{};
};
struct waiting_read {
  raft::read_ticket ticket{};
  std::uint64_t known{0}; // what was agreed on when it was asked
};
struct machine {
  std::unique_ptr<node> running{};
  state now{};
  std::vector<waiting_read> reads{};
};

struct weather {
  std::uint64_t lost{0}; // in 100
  std::uint64_t doubled{0};
  std::uint64_t slowest{1}; // ms
};

struct agreed_on {
  std::uint64_t term{0};
  std::uint64_t command{0};
  std::uint64_t sum{0}; // of the state after it
};

class RELOCO_OWNER cluster {
public:
  static constexpr std::uint64_t step_ms = 5;

  cluster(const std::deque<test_log> &logs RELOCO_LIFETIMEBOUND, std::uint64_t seed) : logs_(logs), random_(seed) {
    for (std::size_t i = 0; i < logs.size(); ++i) {
      machines_.emplace_back();
      apart_.push_back(false);
      restart(static_cast<raft::node_id>(i + 1));
    }
  }
  cluster(const cluster &) = delete;
  cluster &operator=(const cluster &) = delete;
  ~cluster() = default;

  weather sky{};
  std::size_t room{256};
  std::uint64_t compact_after{UINT64_MAX};

  [[nodiscard]] node &at(raft::node_id id) RELOCO_LIFETIMEBOUND {
    EXPECT_TRUE(runs(id));
    RELOCO_UNSAFE("the tests only ask for machines that run") { return *machines_.at(id - 1).running; }
  }
  [[nodiscard]] const node &at(raft::node_id id) const RELOCO_LIFETIMEBOUND {
    EXPECT_TRUE(runs(id));
    RELOCO_UNSAFE("the tests only ask for machines that run") { return *machines_.at(id - 1).running; }
  }
  [[nodiscard]] bool runs(raft::node_id id) const { return machines_.at(id - 1).running != nullptr; }
  [[nodiscard]] state what(raft::node_id id) const { return machines_.at(id - 1).now; }
  [[nodiscard]] const test_log &log(raft::node_id id) const RELOCO_LIFETIMEBOUND { return logs_.at(id - 1); }
  [[nodiscard]] std::uint64_t agreed() const { return last_agreed_; }
  [[nodiscard]] std::size_t reads_done() const { return reads_done_; }
  [[nodiscard]] std::uint64_t highest_term() const { return last_term_; }

  void stop(raft::node_id id) {
    machines_.at(id - 1).running.reset();
    log(id).crash();
  }
  void restart(raft::node_id id) {
    state from;
    if (log(id).snapshot().index != 0) {
      const bytes saved = log(id).state();
      from.load(saved);
    }
    const std::uint64_t seed = random_.next();
    const instant t = now();
    machines_.at(id - 1).running = std::make_unique<node>(id, logs_.at(id - 1), seed);
    machines_.at(id - 1).now = from;
    machines_.at(id - 1).reads.clear();
    EXPECT_TRUE(at(id).start(t));
  }
  /** @brief Those that are apart only hear each other. */
  void set_apart(raft::node_id id, bool yes) { apart_.at(id - 1) = yes; }

  [[nodiscard]] instant now() const { return instant() + duration::from_millis(1000000 + ms_); }

  /** @brief The leader with the highest term, or 0. */
  [[nodiscard]] raft::node_id leader() const {
    raft::node_id best = 0;
    std::uint64_t term = 0;
    for (raft::node_id id = 1; id <= machines_.size(); ++id) {
      if (runs(id) && at(id).role() == raft::role::leader && at(id).term() > term) {
        best = id;
        term = at(id).term();
      }
    }
    return best;
  }
  [[nodiscard]] result<raft::place> propose(raft::node_id id, std::uint64_t command) {
    const bytes data = number(command);
    return at(id).propose(data, room);
  }
  void read(raft::node_id id) {
    const auto t = at(id).read();
    if (t) {
      machines_.at(id - 1).reads.push_back({*t, agreed()});
    }
  }

  void run_for(std::uint64_t ms) {
    for (std::uint64_t end = ms_ + ms; ms_ < end && !::testing::Test::HasFailure();) {
      step();
    }
  }
  /** @brief Goes on until there is a leader that all who run and are not apart follow, and all is applied. */
  [[nodiscard]] bool settle(std::uint64_t ms = 20000) {
    for (std::uint64_t end = ms_ + ms; ms_ < end && !::testing::Test::HasFailure();) {
      step();
      if (is_settled()) {
        return true;
      }
    }
    return false;
  }

private:
  [[nodiscard]] bool is_settled() const {
    const raft::node_id l = leader();
    if (l == 0) {
      return false;
    }
    for (raft::node_id id = 1; id <= machines_.size(); ++id) {
      if (at(l).members().contains(id) && runs(id) && apart_.at(id - 1) == apart_.at(l - 1) &&
          (at(id).leader() != l || at(id).applied() != at(l).log().last())) {
        return false;
      }
    }
    return true;
  }
  void step() {
    ms_ += step_ms;
    std::vector<in_flight> later;
    std::vector<in_flight> here;
    for (const in_flight &f : wire_) {
      if (f.at > ms_) {
        later.push_back(f);
      } else {
        here.push_back(f);
      }
    }
    wire_ = later;
    for (std::size_t i = here.size(); i > 1; --i) {
      const auto other = static_cast<std::size_t>(reloco::uniform_below(random_, i));
      const in_flight a = here.at(i - 1);
      here.at(i - 1) = here.at(other);
      here.at(other) = a;
    }
    for (const in_flight &f : here) {
      if (runs(f.to) && apart_.at(f.to - 1) == apart_.at(f.from - 1)) {
        const instant t = now();
        EXPECT_TRUE(at(f.to).receive(f.data, t));
      }
    }
    for (raft::node_id id = 1; id <= machines_.size(); ++id) {
      if (runs(id)) {
        turn(id);
      }
    }
  }
  void turn(raft::node_id id) {
    const instant t = now();
    const auto due = at(id).due();
    if (!due.has_value() || t >= *due) {
      EXPECT_TRUE(at(id).tick(t));
    }
    if (at(id).role() == raft::role::leader) {
      const std::uint64_t term = at(id).term();
      last_term_ = std::max(last_term_, term);
      raft::node_id &who = leaders_[term];
      EXPECT_TRUE(who == 0 || who == id) << "two leaders in term " << term;
      who = id;
    }
    bytes out(room);
    for (int i = 0; i < 1000; ++i) {
      raft::node_id to = 0;
      std::size_t size = 0;
      if (const auto o = at(id).output(out); o && o->has_value()) {
        to = (*o)->to;
        size = (*o)->bytes.size();
      } else {
        ASSERT_TRUE(o);
        break;
      }
      ASSERT_LT(i, 999) << "it has no end";
      send(id, to, span<const std::byte>(out).first(size));
    }
    while (take(id)) {
    }
    std::vector<waiting_read> still;
    for (const waiting_read &r : machines_.at(id - 1).reads) {
      const auto can = at(id).can_read(r.ticket);
      if (can && *can) {
        ++reads_done_;
        EXPECT_GE(at(id).applied(), r.known) << "an old state was read";
      } else if (can) {
        still.push_back(r);
      }
    }
    machines_.at(id - 1).reads = still;
    if (at(id).applied() - log(id).snapshot().index > compact_after) {
      const auto s = at(id).applied_snapshot();
      ASSERT_TRUE(s);
      const bytes saved = what(id).save();
      log(id).compact(*s, saved);
    }
  }
  /** @brief The next event; false if there is none. */
  bool take(raft::node_id id) {
    raft::event_kind kind{};
    std::uint64_t index = 0;
    agreed_on it;
    if (const auto e = at(id).next(); e && e->has_value()) {
      kind = (*e)->kind;
      index = (*e)->index;
      it.term = (*e)->term;
      it.command = kind == raft::event_kind::apply ? to_number((*e)->data) : 0;
    } else {
      EXPECT_TRUE(e);
      return false;
    }
    state now = what(id);
    if (kind == raft::event_kind::restore) {
      const bytes saved = log(id).state();
      now.load(saved);
      EXPECT_EQ(index, log(id).snapshot().index);
    } else {
      if (kind == raft::event_kind::apply) {
        now.apply(it.command);
      }
      it.sum = now.sum;
      agreed_on &was = agreed_[index];
      if (was.term == 0) {
        was = it;
      }
      EXPECT_TRUE(was.term == it.term && was.command == it.command) << "two things at " << index;
      last_agreed_ = std::max(last_agreed_, index);
    }
    // After a snapshot the last thing may have been none for the state, which has no sum of its own.
    if (const auto known = agreed_.count(index); known != 0) {
      EXPECT_EQ(agreed_[index].sum, now.sum) << "another state on " << id << " after " << index;
    }
    machines_.at(id - 1).now = now;
    return true;
  }
  void send(raft::node_id from, raft::node_id to, span<const std::byte> data) {
    if (to > machines_.size() || reloco::bernoulli(random_, sky.lost, 100)) {
      return;
    }
    in_flight f;
    f.from = from;
    f.to = to;
    append(f.data, data);
    const int times = reloco::bernoulli(random_, sky.doubled, 100) ? 2 : 1;
    for (int i = 0; i < times; ++i) {
      f.at = ms_ + 1 + reloco::uniform_below(random_, sky.slowest);
      wire_.push_back(f);
    }
  }

  const std::deque<test_log> &logs_;
  reloco::xoshiro256ss random_;
  std::vector<machine> machines_{};
  std::vector<bool> apart_{};
  std::vector<in_flight> wire_{};
  std::uint64_t ms_{0};
  std::map<std::uint64_t, raft::node_id> leaders_{};
  std::map<std::uint64_t, agreed_on> agreed_{};
  std::uint64_t last_agreed_{0};
  std::uint64_t last_term_{0};
  std::size_t reads_done_{0};
};

std::deque<test_log> make_logs(std::uint32_t count, std::uint32_t members) {
  std::deque<test_log> logs;
  for (std::uint32_t i = 0; i < count; ++i) {
    logs.emplace_back(first(members));
  }
  return logs;
}

TEST(Raft, OneLeaderAndOneOrder) {
  const auto logs = make_logs(3, 3);
  cluster c(logs, 1);
  ASSERT_TRUE(c.settle());
  const raft::node_id l = c.leader();
  for (std::uint64_t i = 1; i <= 50; ++i) {
    ASSERT_TRUE(c.propose(l, i));
  }
  const raft::node_id other = l % 3 + 1;
  EXPECT_EQ(c.propose(other, 1).error(), error::invalid_state);
  EXPECT_EQ(c.at(other).leader(), l);
  ASSERT_TRUE(c.settle());
  for (raft::node_id id = 1; id <= 3; ++id) {
    EXPECT_EQ(c.what(id).count, 50U);
    EXPECT_EQ(c.what(id).sum, c.what(1).sum);
  }
  const std::uint64_t term = c.highest_term();
  c.run_for(10000);
  EXPECT_EQ(c.highest_term(), term); // nobody wants another
}
TEST(Raft, Alone) {
  const auto logs = make_logs(1, 1);
  cluster c(logs, 1);
  ASSERT_TRUE(c.settle());
  ASSERT_TRUE(c.propose(1, 7));
  c.read(1);
  ASSERT_TRUE(c.settle());
  EXPECT_EQ(c.what(1).count, 1U);
  EXPECT_EQ(c.reads_done(), 1U);
  c.stop(1);
  c.restart(1);
  ASSERT_TRUE(c.settle());
  EXPECT_EQ(c.what(1).count, 1U);
}
TEST(Raft, AnotherLeadsIfOneIsGone) {
  const auto logs = make_logs(3, 3);
  cluster c(logs, 2);
  ASSERT_TRUE(c.settle());
  const raft::node_id old = c.leader();
  ASSERT_TRUE(c.propose(old, 1));
  ASSERT_TRUE(c.settle());
  c.set_apart(old, true);
  ASSERT_TRUE(c.propose(old, 666)); // nobody hears that
  c.read(old);
  c.run_for(5000);
  EXPECT_NE(c.at(old).role(), raft::role::leader); // it has noticed
  EXPECT_EQ(c.reads_done(), 0U);
  const raft::node_id l = c.leader();
  ASSERT_NE(l, 0U);
  ASSERT_NE(l, old);
  ASSERT_TRUE(c.propose(l, 2));
  c.run_for(1000);
  const std::uint64_t term = c.highest_term();
  c.set_apart(old, false);
  ASSERT_TRUE(c.settle());
  EXPECT_EQ(c.leader(), l); // who comes back does not disturb
  EXPECT_EQ(c.highest_term(), term);
  EXPECT_EQ(c.what(old).count, 2U);
  EXPECT_EQ(c.what(old).sum, c.what(l).sum);
}
TEST(Raft, NothingWithoutMost) {
  const auto logs = make_logs(3, 3);
  cluster c(logs, 3);
  ASSERT_TRUE(c.settle());
  const raft::node_id l = c.leader();
  for (raft::node_id id = 1; id <= 3; ++id) {
    if (id != l) {
      c.stop(id);
    }
  }
  const std::uint64_t before = c.agreed();
  ASSERT_TRUE(c.propose(l, 1));
  c.run_for(5000);
  EXPECT_EQ(c.agreed(), before);
  EXPECT_EQ(c.leader(), 0U);
}
TEST(Raft, WhoIsFarBehindGetsTheState) {
  const auto logs = make_logs(3, 3);
  cluster c(logs, 4);
  c.compact_after = 10;
  ASSERT_TRUE(c.settle());
  const raft::node_id l = c.leader();
  const raft::node_id behind = l % 3 + 1;
  c.stop(behind);
  for (std::uint64_t i = 1; i <= 100; ++i) {
    ASSERT_TRUE(c.propose(l, i));
    c.run_for(20);
  }
  EXPECT_GT(c.log(l).snapshot().index, 50U);
  c.restart(behind);
  ASSERT_TRUE(c.settle());
  EXPECT_EQ(c.what(behind).count, 100U);
  EXPECT_EQ(c.what(behind).sum, c.what(l).sum);
  EXPECT_GT(c.log(behind).snapshot().index, 50U);
}
TEST(Raft, MembersComeAndGo) {
  const auto logs = make_logs(5, 3);
  cluster c(logs, 5);
  c.compact_after = 5;
  ASSERT_TRUE(c.settle());
  raft::node_id l = c.leader();
  for (std::uint64_t i = 1; i <= 20; ++i) {
    ASSERT_TRUE(c.propose(l, i));
  }
  ASSERT_TRUE(c.settle());
  ASSERT_TRUE(c.at(l).add_member({4, false}));
  EXPECT_EQ(c.at(l).add_member({5, true}).error(), error::busy); // one after the other
  ASSERT_TRUE(c.settle());
  c.run_for(200);
  EXPECT_EQ(c.at(l).progress(4), c.log(l).last());
  EXPECT_EQ(c.what(4).count, 20U);
  ASSERT_TRUE(c.at(l).add_member({4, true}));
  ASSERT_TRUE(c.settle());
  ASSERT_TRUE(c.at(l).add_member({5, true}));
  ASSERT_TRUE(c.settle());
  ASSERT_TRUE(c.at(l).remove_member(l)); // it takes itself out
  c.run_for(5000);
  const raft::node_id next = c.leader();
  ASSERT_NE(next, l);
  ASSERT_NE(next, 0U);
  EXPECT_EQ(c.at(next).members().size(), 4U);
  const std::uint64_t term = c.highest_term();
  c.run_for(10000);
  EXPECT_EQ(c.highest_term(), term); // who is out does not disturb
  l = next;
  ASSERT_TRUE(c.propose(l, 21));
  ASSERT_TRUE(c.settle());
  EXPECT_EQ(c.what(5).count, 21U);
}
TEST(Raft, HandsOver) {
  const auto logs = make_logs(3, 3);
  cluster c(logs, 6);
  ASSERT_TRUE(c.settle());
  const raft::node_id l = c.leader();
  const raft::node_id to = l % 3 + 1;
  EXPECT_FALSE(c.at(l).hand_over(l, c.now()));
  ASSERT_TRUE(c.at(l).hand_over(to, c.now()));
  EXPECT_EQ(c.propose(l, 1).error(), error::busy);
  c.run_for(100); // much faster than an election by timeout
  EXPECT_EQ(c.leader(), to);
  ASSERT_TRUE(c.settle());

  const raft::node_id gone = to % 3 + 1;
  c.stop(gone);
  ASSERT_TRUE(c.at(to).hand_over(gone, c.now()));
  c.run_for(1500);
  ASSERT_EQ(c.leader(), to); // it could not
  EXPECT_TRUE(c.propose(to, 2));
}
TEST(Raft, ReadsWhatIsNew) {
  const auto logs = make_logs(3, 3);
  cluster c(logs, 7);
  ASSERT_TRUE(c.settle());
  const raft::node_id l = c.leader();
  ASSERT_TRUE(c.propose(l, 1));
  c.read(l);
  EXPECT_EQ(c.reads_done(), 0U); // others have to say that it still leads
  c.run_for(100);
  EXPECT_EQ(c.reads_done(), 1U);
  EXPECT_FALSE(c.at(l % 3 + 1).read());
}
TEST(Raft, AFailingLogEndsIt) {
  const test_log log(first(1));
  node n(1, log, 1);
  bytes room(200);
  const instant now = instant() + duration::from_secs(100);
  EXPECT_EQ(n.tick(now).error(), error::invalid_state);
  ASSERT_TRUE(n.start(now));
  ASSERT_TRUE(n.tick(now + duration::from_secs(3)));
  EXPECT_EQ(n.role(), raft::role::leader);
  log.fail(error::no_space);
  const bytes data = number(1);
  EXPECT_EQ(n.propose(data).error(), error::no_space);
  EXPECT_EQ(n.output(room).error(), error::no_space);
  EXPECT_EQ(n.next().error(), error::no_space);
}
TEST(Raft, WhatIsNoMessage) {
  const test_log log(first(3));
  node n(1, log, 1);
  const instant now = instant() + duration::from_secs(100);
  ASSERT_TRUE(n.start(now));
  ASSERT_TRUE(n.tick(now + duration::from_secs(3)));
  bytes room(200);
  const auto o = n.output(room);
  ASSERT_TRUE(o && o->has_value());
  bytes one;
  append(one, (*o)->bytes);
  EXPECT_EQ(n.receive(one, now).error(), error::bad_message); // from itself
  one.at(5) = std::byte{2};
  one.at(9) = std::byte{1};
  EXPECT_TRUE(n.receive(one, now));
  for (std::size_t size = 0; size < one.size(); ++size) {
    EXPECT_FALSE(n.receive(span<const std::byte>(one).first(size), now));
  }
  one.at(0) = std::byte{77};
  EXPECT_FALSE(n.receive(one, now));
}
TEST(Raft, MembersAsBytes) {
  raft::members all = first(raft::max_members);
  EXPECT_EQ(all.set({99, true}).error(), error::capacity_exceeded);
  EXPECT_TRUE(all.set({3, false}));
  array<std::byte, raft::members::max_bytes> room{};
  reloco::byte_writer w(room.as_span());
  ASSERT_TRUE(all.write(w));
  reloco::byte_reader r(room.as_span());
  const auto same = raft::members::read(r);
  ASSERT_TRUE(same);
  EXPECT_EQ(same->size(), all.size());
  EXPECT_FALSE(same->votes(3));
  EXPECT_TRUE(same->votes(4));
}

/** @brief A message as another member would write it. */
struct crafted {
  std::uint8_t kind{0};
  bool flag{false};
  raft::node_id from{0};
  std::uint64_t term{0};
  std::uint64_t index{0};
  std::uint64_t index_term{0};
  std::uint64_t extra{0};
  std::vector<std::uint64_t> terms{}; // of the entries that follow
};
constexpr std::uint8_t ask = 2;
constexpr std::uint8_t vote_first = 3;
constexpr std::uint8_t vote = 4;
constexpr std::uint8_t append_entries = 5;
constexpr std::uint8_t appended = 6;
constexpr std::uint8_t snapshot_part = 7;

bytes write(const crafted &m) {
  bytes b(300);
  reloco::byte_writer w(b);
  EXPECT_TRUE(w.try_write_u8(m.kind) && w.try_write_u8(m.flag ? 1 : 0) && w.try_write_be(m.from) &&
              w.try_write_be(std::uint32_t{1}) && w.try_write_be(m.term) && w.try_write_be(m.index) &&
              w.try_write_be(m.index_term) && w.try_write_be(m.extra) && w.try_write_be(std::uint64_t{1}));
  for (const std::uint64_t term : m.terms) {
    EXPECT_TRUE(w.try_write_be(term) && w.try_write_u8(0) && w.try_write_be(std::uint32_t{0}));
  }
  if (m.kind == snapshot_part) {
    const raft::members all = first(3);
    EXPECT_TRUE(w.try_write_be(std::uint64_t{0}) && all.write(w));
  }
  const std::size_t size = w.position();
  b.resize(size);
  return b;
}
/** @brief Number 1 of three; the test is the two others. */
class Alone1 : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(n.start(now)); }
  void receive(const crafted &m) {
    const bytes b = write(m);
    EXPECT_TRUE(n.receive(b, now));
  }
  void win(std::uint64_t term) {
    now = now + duration::from_secs(3);
    ASSERT_TRUE(n.tick(now));
    receive({vote_first, true, 2, term - 1, 0, 0, term - 1});
    receive({vote, true, 2, term});
    ASSERT_EQ(n.role(), raft::role::leader);
    ASSERT_EQ(n.term(), term);
  }
  /** @brief The kinds of the messages that it sends, and whether they say yes. */
  std::vector<std::pair<int, bool>> sent() {
    std::vector<std::pair<int, bool>> kinds;
    bytes room(300);
    for (int i = 0; i < 20; ++i) {
      const auto o = n.output(room);
      if (!o || !o->has_value()) {
        break;
      }
      reloco::byte_reader r((*o)->bytes);
      const auto kind = r.try_read_u8();
      const auto flag = r.try_read_u8();
      if (kind && flag) {
        kinds.emplace_back(*kind, *flag == 1);
      }
    }
    return kinds;
  }

  const test_log log{first(3)};
  instant now = instant() + duration::from_secs(100);
  node n{1, log, 1};
};
TEST_F(Alone1, OldEntriesOnlyCountWithANewOne) {
  receive({append_entries, false, 2, 2, 0, 0, 0, {1, 2}}); // two that are not agreed on
  (void)sent();
  win(3);
  EXPECT_EQ(log.last(), 3U);
  (void)sent();
  receive({appended, true, 2, 3, 2}); // most have the second one now, but another could still win without it
  (void)sent();
  EXPECT_EQ(n.committed(), 0U);
  receive({appended, true, 2, 3, 3});
  EXPECT_EQ(n.committed(), 3U);
}
TEST_F(Alone1, AVoteIsForOneTermOnly) {
  receive({ask, false, 2, 1});
  receive({append_entries, false, 3, 2});
  const auto what = sent();
  ASSERT_EQ(what.size(), 1U); // the vote would look like one in term 2
  EXPECT_EQ(what.at(0), std::pair(int{appended}, true));
}
TEST_F(Alone1, OnlyWhatIsTheSameIsAgreedOn) {
  receive({append_entries, false, 2, 1, 0, 0, 0, {1, 1, 1}});
  receive({append_entries, false, 3, 2, 1, 1, 3}); // the leader has others at 2 and 3
  EXPECT_EQ(n.committed(), 1U);
  receive({append_entries, false, 3, 2, 1, 1, 3, {2, 2}});
  EXPECT_EQ(n.committed(), 3U);
  EXPECT_EQ(log.term_at(3).value_or(0), 2U);
}
TEST_F(Alone1, ASnapshotTakesNothingAway) {
  receive({append_entries, false, 2, 1, 0, 0, 0, {1, 1, 1}});
  receive({snapshot_part, false, 2, 1, 2, 1}); // a late one: the leader counts on the third
  EXPECT_EQ(log.last(), 3U);
  EXPECT_EQ(n.committed(), 2U);
  receive({snapshot_part, false, 2, 1, 7, 1});
  EXPECT_EQ(log.last(), 7U);
  EXPECT_EQ(n.committed(), 7U);
}

/** @brief Everything goes wrong, by chance, for a minute; then nothing, and all have to agree. */
class RaftStorm : public ::testing::TestWithParam<std::uint64_t> {};
INSTANTIATE_TEST_SUITE_P(Seeds, RaftStorm, ::testing::Range(std::uint64_t{1}, std::uint64_t{41}));

TEST_P(RaftStorm, KeepsItsPromises) {
  const std::uint64_t seed = GetParam();
  reloco::xoshiro256ss random(seed);
  const auto logs = make_logs(6, seed % 2 == 0 ? 3 : 5);
  cluster c(logs, seed);
  c.sky.lost = seed % 3 * 10;
  c.sky.doubled = 10;
  c.sky.slowest = 1 + seed % 4 * 60;
  c.compact_after = seed % 5 == 0 ? UINT64_MAX : 5 + seed % 7 * 10;
  std::uint64_t command = 0;
  for (int i = 0; i < 600 && !HasFailure(); ++i) {
    c.run_for(reloco::uniform_below(random, 200));
    const auto who = static_cast<raft::node_id>(1 + reloco::uniform_below(random, 6));
    switch (reloco::uniform_below(random, 12)) {
    case 0:
      if (c.runs(who)) {
        c.stop(who);
      }
      break;
    case 1:
    case 2:
      if (!c.runs(who)) {
        c.restart(who);
      }
      break;
    case 3:
      c.set_apart(who, true);
      break;
    case 4:
      c.set_apart(who, false);
      break;
    case 5:
      if (const raft::node_id l = c.leader(); l != 0) {
        const bool out = c.at(l).members().size() > 3 && reloco::bernoulli(random, 1, 2);
        (void)(out ? c.at(l).remove_member(who) : c.at(l).add_member({who, reloco::bernoulli(random, 2, 3)}));
      }
      break;
    case 6:
      if (const raft::node_id l = c.leader(); l != 0) {
        (void)c.at(l).hand_over(who, c.now());
      }
      break;
    default:
      for (raft::node_id id = 1; id <= 6; ++id) { // whoever believes to lead
        if (c.runs(id) && c.at(id).role() == raft::role::leader) {
          (void)c.propose(id, ++command);
          c.read(id);
        }
      }
      break;
    }
  }
  c.sky = {};
  for (raft::node_id id = 1; id <= 6; ++id) {
    c.set_apart(id, false);
    if (!c.runs(id)) {
      c.restart(id);
    }
  }
  ASSERT_TRUE(c.settle(60000)) << "no agreement";
  c.run_for(3000); // a hand-over may still be tried
  ASSERT_TRUE(c.settle());
  const std::uint64_t before = c.agreed();
  ASSERT_TRUE(c.propose(c.leader(), 12345678));
  c.read(c.leader());
  const std::size_t reads = c.reads_done();
  ASSERT_TRUE(c.settle());
  c.run_for(200);
  EXPECT_GT(c.agreed(), before);
  EXPECT_GT(c.reads_done(), reads);
}

} // namespace
