// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// database.hpp, on a disk that loses power at every step in turn.

#include "disk_sim.hpp"

#include <gtest/gtest.h>

#include <reloco/database.hpp>
#include <reloco/database_file.hpp>

#include <algorithm>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

using reloco::database_commit;
using reloco::database_cursor;
using reloco::database_shape;
using reloco::error;
using reloco::span;
using reloco::string_view;
using database = reloco::database<disk_sim_driver>;
using model = std::map<std::string, std::string>;

constexpr database_shape small{512, 32};

string_view sv(const std::string &s RELOCO_LIFETIMEBOUND) { return {s.data(), s.size()}; }
span<const std::byte> raw(const std::string &s RELOCO_LIFETIMEBOUND) { return sv(s).as_bytes(); }
std::string str(span<const std::byte> s) {
  const string_view v = string_view::from_bytes(s);
  RELOCO_UNSAFE("the range of a live view") { return {v.begin(), v.end()}; }
}
span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) {
  RELOCO_UNSAFE("the vector as a span") { return {v.data(), v.size()}; }
}
std::vector<std::byte> memory_for(const database_shape &shape, std::size_t pages) {
  return std::vector<std::byte>(shape.memory_size(pages));
}

/** All that is there, in order. */
template <typename Db> model all(Db &db) {
  model out;
  reloco::array<std::byte, 128> key{};
  std::vector<std::byte> value(20000);
  database_cursor at(key.as_span());
  std::string last;
  for (;;) {
    const auto e = db.next(at, room(value));
    EXPECT_TRUE(e);
    if (!e || !e->has_value()) {
      return out;
    }
    const std::string k = str((*e)->key);
    EXPECT_TRUE(out.empty() || last < k);
    EXPECT_EQ((*e)->size, (*e)->value.size());
    out[k] = str((*e)->value);
    last = k;
  }
}

/** Keys and values of many sizes. */
std::string key_of(std::size_t n) {
  return std::to_string(n * 7919 % 300) + std::string(n % 7 == 0 ? 90 : n % 11, 'k');
}
std::string value_of(std::size_t n) {
  const std::size_t size = n % 17 == 0 ? 3000 : n % 5 == 0 ? 300 : n % 60;
  return std::string(size, static_cast<char>('a' + n % 26));
}

template <typename Tx> bool change(Tx &tx, model &m, std::size_t n) {
  if (n % 3 == 2) {
    const std::string key = key_of(n / 2);
    const auto r = tx.remove(raw(key));
    if (!r) {
      return false;
    }
    EXPECT_EQ(*r, m.erase(key) == 1);
    return true;
  }
  const std::string key = key_of(n);
  const std::string value = value_of(n);
  m[key] = value;
  const auto r = tx.put(raw(key), raw(value));
  EXPECT_TRUE(r || r.error() == error::io_error);
  return r.has_value();
}

/** Adds one thing in a transaction of its own. */
template <typename Db> reloco::result<void> put_one(Db &db, const std::string &key, const std::string &value) {
  auto tx = db.begin();
  if (!tx) {
    return reloco::unexpected(tx.error());
  }
  if (auto r = tx->put(raw(key), raw(value)); !r) {
    return r;
  }
  return std::move(*tx).commit();
}

} // namespace

TEST(DatabaseTest, KeepsWhatWasCommitted) {
  for (const database_shape shape : {small, database_shape{1024, 40}, database_shape{4096, 64}}) {
    for (const std::size_t pages : {4U, 9U, 200U}) {
      const disk_memory disk(std::size_t{4} << 20U, 1U);
      auto memory = memory_for(shape, pages);
      model expected;
      {
        auto db = database::create(disk_sim_driver(disk), shape, room(memory));
        ASSERT_TRUE(db);
        EXPECT_TRUE(all(*db).empty());
        for (std::size_t n = 0; n < 2000; ++n) {
          auto tx = db->begin();
          ASSERT_TRUE(tx);
          ASSERT_TRUE(change(*tx, expected, n));
          ASSERT_TRUE(std::move(*tx).commit(n % 2 == 0 ? database_commit::durable : database_commit::quick));
          if (n % 100 == 0) {
            ASSERT_EQ(all(*db), expected);
          }
        }
        EXPECT_EQ(db->size(), expected.size());
      }
      const auto before = disk->writes;
      auto db = database::open(disk_sim_driver(disk), room(memory));
      ASSERT_TRUE(db);
      EXPECT_EQ(all(*db), expected);
      EXPECT_EQ(db->size(), expected.size());
      EXPECT_EQ(disk->writes, before);
      EXPECT_EQ(disk->mistakes, 0U);
    }
  }
}

TEST(DatabaseTest, FreesWhatWasRemoved) {
  const disk_memory disk(std::size_t{4} << 20U, 1U);
  auto memory = memory_for(small, 20);
  auto db = database::create(disk_sim_driver(disk), small, room(memory));
  ASSERT_TRUE(db);
  std::uint32_t pages = 0;
  for (int round = 0; round < 4; ++round) {
    model there;
    for (std::size_t n = 0; n < 600; ++n) {
      ASSERT_TRUE(put_one(*db, key_of(n), value_of(n)));
      there[key_of(n)] = value_of(n);
    }
    if (round == 0) {
      pages = db->pages();
    }
    EXPECT_EQ(db->pages(), pages);
    ASSERT_EQ(all(*db), there);
    for (const auto &[key, value] : there) {
      auto tx = db->begin();
      ASSERT_TRUE(tx);
      const auto r = tx->remove(raw(key));
      ASSERT_TRUE(r && *r);
      ASSERT_TRUE(std::move(*tx).commit());
    }
    EXPECT_EQ(db->size(), 0U);
    EXPECT_EQ(db->free_pages(), db->pages() - 2); // the state and an empty leaf
  }
}

TEST(DatabaseTest, GetsAndFinds) {
  const disk_memory disk(std::size_t{1} << 20U, 1U);
  auto memory = memory_for(small, 8);
  auto db = database::create(disk_sim_driver(disk), small, room(memory));
  ASSERT_TRUE(db);
  std::vector<std::byte> out(2000);
  EXPECT_EQ(db->get(raw("a"), room(out)).error(), error::not_found);
  ASSERT_TRUE(put_one(*db, "long", std::string(1500, 'x') + "end"));
  ASSERT_TRUE(put_one(*db, "empty", ""));
  ASSERT_TRUE(put_one(*db, "", "no key"));
  for (std::size_t n = 100; n < 300; ++n) {
    ASSERT_TRUE(put_one(*db, "n" + std::to_string(n), std::to_string(n)));
  }
  auto size = db->get(raw("long"), room(out));
  ASSERT_TRUE(size);
  EXPECT_EQ(*size, 1503U);
  EXPECT_EQ(str(room(out).first(1503)), std::string(1500, 'x') + "end");
  size = db->get(raw("long"), room(out).first(7));
  EXPECT_TRUE(size && *size == 1503);
  size = db->get(raw("empty"), {});
  EXPECT_TRUE(size && *size == 0);
  size = db->get(raw(""), room(out));
  EXPECT_TRUE(size && *size == 6);
  EXPECT_EQ(db->get(raw("n0"), room(out)).error(), error::not_found);

  reloco::array<std::byte, 4> key{};
  database_cursor at(key.as_span());
  ASSERT_TRUE(at.seek(raw("n150")));
  for (std::size_t n = 150; n < 300; ++n) {
    const auto e = db->next(at, room(out));
    ASSERT_TRUE(e && e->has_value());
    EXPECT_EQ(str((*e)->key), "n" + std::to_string(n));
    EXPECT_EQ(str((*e)->value), std::to_string(n));
  }
  EXPECT_FALSE(db->next(at, room(out)).value_or(reloco::database_entry{}).has_value());
  ASSERT_TRUE(at.seek(raw("n15x")));
  {
    const auto e = db->next(at, room(out));
    ASSERT_TRUE(e && e->has_value());
    EXPECT_EQ(str((*e)->key), "n160");
  }
  EXPECT_EQ(at.seek(raw("12345")).error(), error::capacity_exceeded);
  ASSERT_TRUE(put_one(*db, "n1600", "too long for the cursor"));
  EXPECT_EQ(db->next(at, room(out)).error(), error::capacity_exceeded);
}

TEST(DatabaseTest, UndoesWhatWasNotCommitted) {
  const disk_memory disk(std::size_t{1} << 20U, 1U);
  const database_shape shape{512, 60};
  auto memory = memory_for(shape, 5); // so most of a transaction is in the log before it ends
  auto db = database::create(disk_sim_driver(disk), shape, room(memory));
  ASSERT_TRUE(db);
  model expected;
  for (std::size_t round = 0; round < 60; ++round) {
    model changed = expected;
    {
      auto tx = db->begin();
      ASSERT_TRUE(tx);
      for (std::size_t n = 0; n < 5; ++n) {
        ASSERT_TRUE(change(*tx, changed, round * 5 + n));
      }
      EXPECT_EQ(all(*tx), changed);
      if (round % 2 == 0) {
        ASSERT_TRUE(std::move(*tx).commit());
        expected = changed;
      }
    }
    ASSERT_EQ(all(*db), expected);
    EXPECT_EQ(db->size(), expected.size());
  }
  EXPECT_EQ(db->transactions(), 30U);
}

TEST(DatabaseTest, Limits) {
  const disk_memory disk(std::size_t{116} * 512, 1U);
  auto memory = memory_for(small, 6);
  EXPECT_EQ(database::open(disk_sim_driver(disk), room(memory)).error(), error::not_found);
  EXPECT_EQ(database::create(disk_sim_driver(disk), small, room(memory).first(small.memory_size(4) - 1)).error(),
            error::capacity_exceeded);
  for (const database_shape bad : {database_shape{256, 16}, database_shape{1000, 16}, database_shape{65536, 16},
                                   database_shape{512, 7}, database_shape{0, 16}}) {
    EXPECT_EQ(database::create(disk_sim_driver(disk), bad, room(memory)).error(), error::invalid_argument);
  }
  EXPECT_EQ(database::create(disk_sim_driver(disk), database_shape{512, 200}, room(memory)).error(),
            error::capacity_exceeded);
  auto more = memory_for(database_shape{512, 200}, 4);
  EXPECT_EQ(database::create(disk_sim_driver(disk), database_shape{512, 200}, room(more)).error(), error::no_space);

  auto db = database::create(disk_sim_driver(disk), small, room(memory));
  ASSERT_TRUE(db);
  EXPECT_EQ(put_one(*db, std::string(db->max_key() + 1, 'k'), "").error(), error::message_too_large);
  model expected;
  const std::string longest(db->max_key(), 'k');
  ASSERT_TRUE(put_one(*db, longest, longest));
  expected[longest] = longest;
  // More than the log has room for.
  EXPECT_EQ(put_one(*db, "big", std::string(17000, 'b')).error(), error::capacity_exceeded);
  EXPECT_EQ(all(*db), expected);
  {
    auto tx = db->begin();
    ASSERT_TRUE(tx);
    EXPECT_EQ(tx->put(raw("big"), raw(std::string(17000, 'b'))).error(), error::capacity_exceeded);
    EXPECT_EQ(std::move(*tx).commit().error(), error::invalid_state);
  }
  // Until the disk is full.
  for (std::size_t n = 0;; ++n) {
    const auto r = put_one(*db, std::to_string(n), std::string(400, 'v'));
    if (!r) {
      EXPECT_EQ(r.error(), error::no_space);
      EXPECT_GT(n, 60U);
      break;
    }
    expected[std::to_string(n)] = std::string(400, 'v');
  }
  EXPECT_EQ(all(*db), expected);
  EXPECT_EQ(disk->mistakes, 0U);
}

TEST(DatabaseTest, Checkpoint) {
  const disk_memory disk(std::size_t{1} << 20U, 1U);
  auto memory = memory_for(small, 6);
  auto db = database::create(disk_sim_driver(disk), small, room(memory));
  ASSERT_TRUE(db && put_one(*db, "a", "1"));
  EXPECT_EQ(db->log_used(), 2U);
  ASSERT_TRUE(db->checkpoint());
  EXPECT_EQ(db->log_used(), 0U);
  const auto syncs = disk->syncs;
  ASSERT_TRUE(put_one(*db, "b", "2"));
  EXPECT_EQ(disk->syncs, syncs + 1);
  {
    auto tx = db->begin();
    ASSERT_TRUE(tx && tx->put(raw("c"), raw("3")) && std::move(*tx).commit(database_commit::quick));
  }
  EXPECT_EQ(disk->syncs, syncs + 1);
  for (int i = 0; i < 2; ++i) { // nothing but the one before
    auto tx = db->begin();
    ASSERT_TRUE(tx && std::move(*tx).commit());
    EXPECT_EQ(disk->syncs, syncs + 2);
  }
  auto again = database::open(disk_sim_driver(disk), room(memory));
  ASSERT_TRUE(again);
  EXPECT_EQ(all(*again), (model{{"a", "1"}, {"b", "2"}, {"c", "3"}}));
  EXPECT_EQ(again->shape().log_pages, 32U);
}

namespace {

/** Loses power over and over; what is there is always the state after some transaction, not older than the last durable
 * one. */
void lose_power(const database_shape &shape, std::size_t pages, unsigned seed) {
  const disk_memory disk(std::size_t{1} << 19U, seed);
  auto memory = memory_for(shape, pages);
  std::vector<model> states{model{}}; // those that may be there
  std::size_t n = 0;
  bool exists = false;
  for (std::size_t round = 0; round < 120; ++round) {
    const std::size_t steps = round * 7 % 241;
    if (!exists) {
      ASSERT_EQ(database::open(disk_sim_driver(disk), room(memory)).error(), error::not_found);
      disk->steps_left = steps;
      exists = database::create(disk_sim_driver(disk), shape, room(memory)).has_value();
      disk->power_cycle();
      if (!exists) {
        exists = database::open(disk_sim_driver(disk), room(memory)).has_value(); // cut short at its last step
      }
      continue;
    }
    auto db = database::open(disk_sim_driver(disk), room(memory));
    ASSERT_TRUE(db);
    const model found = all(*db);
    const auto same = std::find(states.begin(), states.end(), found);
    ASSERT_TRUE(same != states.end()) << round;
    ASSERT_EQ(db->size(), found.size());
    states = std::vector<model>{found};
    disk->steps_left = steps;
    for (;; ++n) {
      auto tx = db->begin();
      if (!tx) {
        break;
      }
      model changed = states.at(states.size() - 1);
      bool good = true;
      for (std::size_t i = 0; i < 1 + n % 3 && good; ++i) {
        good = change(*tx, changed, (n * 3 + i) % 300);
      }
      if (!good) {
        break;
      }
      const bool durable = n % 4 == 0;
      const auto done = std::move(*tx).commit(durable ? database_commit::durable : database_commit::quick);
      if (done && durable) {
        states.clear();
      }
      states.push_back(changed);
      if (!done) {
        EXPECT_EQ(done.error(), error::io_error);
        break;
      }
      if (n % 23 == 0 && !db->checkpoint()) {
        break;
      }
    }
    ASSERT_TRUE(disk->off);
    disk->power_cycle();
    ++n;
  }
  EXPECT_TRUE(exists);
  EXPECT_EQ(disk->mistakes, 0U);
}

} // namespace

TEST(DatabaseTest, SurvivesALossOfPowerWithLittleMemory) {
  for (unsigned seed = 0; seed < 5; ++seed) {
    lose_power(database_shape{512, 64}, 6, seed);
  }
}
TEST(DatabaseTest, SurvivesALossOfPowerWithMuchMemory) {
  for (unsigned seed = 0; seed < 5; ++seed) {
    lose_power(database_shape{512, 48}, 40, seed);
  }
}
TEST(DatabaseTest, SurvivesALossOfPowerInTheMiddleOfAPage) {
  for (unsigned seed = 0; seed < 5; ++seed) {
    lose_power(database_shape{1024, 48}, 4, seed);
  }
}

TEST(DatabaseTest, WhatWasLostDoesNotComeBack) {
  const disk_memory disk(std::size_t{1} << 20U, 1U);
  auto memory = memory_for(small, 6);
  {
    auto db = database::create(disk_sim_driver(disk), small, room(memory));
    ASSERT_TRUE(db);
    auto tx = db->begin();
    ASSERT_TRUE(tx && tx->put(raw("a"), raw("1")) && std::move(*tx).commit(database_commit::quick));
  }
  // Of the leaf and the state, only the second one was written before the power went.
  disk->bytes.at(3 * 512) ^= std::byte{1};
  auto db = database::open(disk_sim_driver(disk), room(memory));
  ASSERT_TRUE(db);
  EXPECT_TRUE(all(*db).empty());
  disk->steps_left = 5; // for the new generation, and the same leaf again
  EXPECT_FALSE(put_one(*db, "a", "1"));
  disk->off = false;
  disk->steps_left = 100;
  auto again = database::open(disk_sim_driver(disk), room(memory));
  ASSERT_TRUE(again);
  EXPECT_TRUE(all(*again).empty());
}

TEST(DatabaseTest, HasToBeOpenedAgainAfterACommitThatFailed) {
  const disk_memory disk(std::size_t{1} << 20U, 1U);
  auto memory = memory_for(small, 6);
  auto db = database::create(disk_sim_driver(disk), small, room(memory));
  ASSERT_TRUE(db && put_one(*db, "a", "1"));
  disk->steps_left = 2; // the leaf and the state, but not the sync
  EXPECT_EQ(put_one(*db, "b", "2").error(), error::io_error);
  disk->off = false;
  disk->steps_left = 100;
  EXPECT_EQ(db->begin().error(), error::state_not_recoverable);
  EXPECT_EQ(db->get(raw("a"), {}).error(), error::state_not_recoverable);
  EXPECT_EQ(db->checkpoint().error(), error::state_not_recoverable);
  db = database::open(disk_sim_driver(disk), room(memory));
  ASSERT_TRUE(db);
  EXPECT_EQ(all(*db), (model{{"a", "1"}, {"b", "2"}}));
}

TEST(DatabaseTest, NoticesDamage) {
  const disk_memory disk(std::size_t{1} << 20U, 1U);
  auto memory = memory_for(small, 6);
  {
    auto db = database::create(disk_sim_driver(disk), small, room(memory));
    ASSERT_TRUE(db && put_one(*db, "a", "1") && db->checkpoint());
  }
  const auto good = disk->bytes;
  for (const std::size_t at : {std::size_t{9}, std::size_t{35 * 512 + 20}, std::size_t{36 * 512 + 500}}) {
    disk->bytes = good;
    disk->bytes.at(at) ^= std::byte{4};
    auto db = database::open(disk_sim_driver(disk), room(memory));
    EXPECT_EQ(db ? db->get(raw("a"), {}).error() : db.error(), error::bad_message) << at;
  }
}

#if RELOCO_HAS_POSIX_FD
TEST(DatabaseTest, InAFile) {
  const std::string name = ::testing::TempDir() + "reloco_test_database" + std::to_string(std::random_device{}());
  auto path = reloco::string::try_create(sv(name));
  ASSERT_TRUE(path);
  using file_database = reloco::database<reloco::database_file>;
  reloco::fd_open_options options;
  options.read = options.write = options.create = options.truncate = true;
  auto memory = memory_for(database_shape{}, 10);
  model expected;
  {
    auto file = reloco::owned_c_fd::open(*path, options);
    ASSERT_TRUE(file);
    auto db = file_database::create(reloco::database_file(std::move(*file), 1U << 30U), {}, room(memory));
    ASSERT_TRUE(db);
    for (std::size_t n = 0; n < 100; ++n) {
      expected[key_of(n)] = value_of(n);
      ASSERT_TRUE(put_one(*db, key_of(n), value_of(n)));
    }
  }
  options.create = options.truncate = false;
  auto file = reloco::owned_c_fd::open(*path, options);
  ASSERT_TRUE(file);
  auto db = file_database::open(reloco::database_file(std::move(*file), 1U << 30U), room(memory));
  ASSERT_TRUE(db);
  EXPECT_EQ(all(*db), expected);
  RELOCO_UNSAFE("test code: the path is NUL-terminated and alive for the call") { ::unlink(path->unsafe_c_str()); }
}
#endif
