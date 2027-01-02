// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_faults.cpp
 * @brief Tests with faults that hold, written with reloco/test_faults.hpp: what it promises about its rounds, and a
 * database on a disk whose every read, write and sync fails once. Those that fail are in samples_faults.cpp.
 */

#include "../disk_sim.hpp"

#include <reloco/array.hpp>
#include <reloco/cell.hpp>
#include <reloco/database.hpp>
#include <reloco/fault_injection.hpp>
#include <reloco/scope.hpp>
#include <reloco/string_view.hpp>
#include <reloco/test_faults.hpp>
#include <reloco/vector.hpp>

#include <cstdint>

namespace {

using reloco::error;
using reloco::result;
using reloco::string_view;

/** The fault points of this file. */
namespace point {
struct send {};
struct receive {};
} // namespace point

result<void> send() noexcept {
  RELOCO_FAULT_FAIL(point::send, error::connection_reset);
  return {};
}
result<int> receive() noexcept {
  RELOCO_FAULT_FAIL(point::receive, error::timed_out);
  return 5;
}

using database = reloco::database<disk_sim_driver>;
constexpr reloco::database_shape small{512, 32};

/** Puts one value under one key. */
result<void> save(database &db, string_view value) noexcept {
  RELOCO_ASSIGN_OR_RETURN(auto change, db.begin());
  RELOCO_RETURN_IF_ERROR(change.put(string_view("key").as_bytes(), value.as_bytes()));
  return std::move(change).commit();
}

/** What is there, read with a new driver that has no faults. */
void check_is_one_of(const reloco::test::context &t, const disk_memory &disk, string_view one, string_view other) {
  reloco::vector<std::byte> memory(t.allocator());
  RELOCO_REQUIRE_OK(memory.try_resize(small.memory_size(4)));
  RELOCO_REQUIRE_VALUE(auto db, database::open(disk_sim_driver(disk), memory));
  reloco::array<std::byte, 32> room{};
  RELOCO_REQUIRE_VALUE(const std::size_t size, db.get(string_view("key").as_bytes(), room.as_span()));
  const string_view found = string_view::from_bytes(room.as_span().first(size));
  RELOCO_CHECK(found == one || found == other, "there is", found);
}

} // namespace

RELOCO_TEST_EVERY_FAULT(database, a_commit_is_whole_or_not_there) {
  const disk_memory disk(std::size_t{1} << 18U, 1U);
  {
    const auto calm = t.faults().pause();
    reloco::vector<std::byte> memory(t.allocator());
    RELOCO_REQUIRE_OK(memory.try_resize(small.memory_size(4)));
    RELOCO_REQUIRE_VALUE(auto db, database::create(disk_sim_driver(disk), small, memory));
    RELOCO_REQUIRE_OK(save(db, "old"));
  }
  bool saved = false;
  {
    reloco::vector<std::byte> memory(t.allocator());
    if (memory.try_resize(small.memory_size(4))) {
      auto db = database::open(disk_sim_driver(disk, t.faults()), memory);
      saved = db.has_value() && save(*db, "new").has_value();
    }
  }
  RELOCO_CHECK(saved || t.faults().happened());
  const auto calm = t.faults().pause();
  disk->power_cycle();
  // After an error nobody knows, but it is one of the two.
  check_is_one_of(t, disk, saved ? string_view("new") : string_view("old"), "new");
}

RELOCO_TEST_EVERY_FAULT(vector, keeps_what_it_had) {
  reloco::vector<int> v(t.allocator());
  for (int i = 0; i < 40; ++i) {
    const std::size_t before = v.size();
    const bool grown = v.try_push_back(i).has_value();
    RELOCO_CHECK_EQ(v.size(), before + (grown ? 1U : 0U));
    RELOCO_REQUIRE(grown || t.faults().happened());
  }
}

RELOCO_TEST_EVERY_FAULT_RESULT(points, pass_errors_on) {
  RELOCO_RETURN_IF_ERROR(send());
  RELOCO_ASSIGN_OR_RETURN(const int five, receive());
  RELOCO_CHECK_EQ(five, 5);
  RELOCO_FAULT_MUST_SHOW();
  return {};
}

RELOCO_TEST_EVERY_FAULT(rounds, fail_as_they_say) {
  const auto failing = t.round().failing;
  for (std::uint64_t n = 1; n <= 5; ++n) {
    const auto r = t.faults().step("a step", error::busy);
    RELOCO_CHECK_EQ(r.has_value(), !failing.has(n), "step", n);
    RELOCO_CHECK_EQ(t.faults().happened(), failing.count != 0 && n >= failing.first, "step", n);
  }
  RELOCO_CHECK_EQ(t.faults().steps(), 5);
  RELOCO_CHECK_EQ(t.round().steps, failing.count == 0 ? 0 : 5);
  if (const auto first = t.faults().first_fault()) {
    RELOCO_CHECK_EQ(first->step, failing.first);
    RELOCO_CHECK_EQ(first->what, "a step");
    RELOCO_CHECK_EQ(first->why, error::busy);
  }
}

RELOCO_TEST_EVERY_FAULT(rounds, stand_still_in_a_pause) {
  {
    const auto calm = t.faults().pause();
    RELOCO_CHECK_OK(t.faults().step("nothing"));
    const auto more = t.faults().pause();
    RELOCO_CHECK_OK(send());
  }
  RELOCO_CHECK_EQ(t.faults().steps(), 0);
  RELOCO_CHECK_EQ(send().has_value(), t.round().failing.count == 0);
}

RELOCO_TEST_EVERY_FAULT(threads, need_to_be_armed) {
  const auto done = reloco::scope([&t](reloco::thread_scope &threads) noexcept {
    const auto started = threads.spawn([&t]() noexcept {
      RELOCO_CHECK_OK(send()); // this thread does not know the plan yet
      const auto armed = t.faults().on_this_thread();
      RELOCO_CHECK_EQ(send().has_value(), !t.round().failing.has(2));
    });
    RELOCO_CHECK_EQ(started.has_value(), !t.round().failing.has(1)); // to start it is a step as well
  });
  RELOCO_CHECK_OK(done);
}

RELOCO_TEST(memory, can_be_short_in_any_test) {
  RELOCO_CHECK_EQ(t.faults().steps(), 0);
  reloco::vector<int> v(t.allocator());
  RELOCO_REQUIRE_OK(v.try_push_back(1));
  RELOCO_CHECK_EQ(t.faults().steps(), 1);
  RELOCO_CHECK(!t.faults().happened());
  RELOCO_CHECK(!t.faults().first_fault().has_value());
}

RELOCO_TEST(inject, the_call_with_a_number) {
  RELOCO_INJECT(point::send, nth(2));
  RELOCO_CHECK_OK(send());
  RELOCO_CHECK_ERROR(send(), error::connection_reset);
  RELOCO_CHECK_OK(send());
  RELOCO_CHECK_OK(receive());
}

RELOCO_TEST(inject, not_in_a_pause) {
  RELOCO_INJECT(point::send, once());
  {
    const auto calm = t.faults().pause();
    RELOCO_CHECK_OK(send());
  }
  RELOCO_CHECK_ERROR(send(), error::connection_reset, "and the call in the pause did not count");
}

RELOCO_TEST(inject, until_the_end_of_the_block) {
  {
    RELOCO_INJECT(point::send, always(), error::no_space);
    RELOCO_INJECT(point::receive, once());
    RELOCO_CHECK_ERROR(send(), error::no_space);
    RELOCO_CHECK_ERROR(send(), error::no_space);
    RELOCO_CHECK_ERROR(receive(), error::timed_out);
    RELOCO_CHECK_OK(receive());
  }
  RELOCO_CHECK_OK(send());
}

RELOCO_TEST(inject, if_something_is_true) {
  const reloco::cell<int> sent(0);
  const auto third = [&sent]() noexcept { return sent.get() == 2; };
  RELOCO_INJECT(point::send, when(third));
  for (const int n : {0, 1, 2, 3}) {
    sent.set(n);
    RELOCO_CHECK_EQ(send().has_value(), n != 2, "message", n);
  }
}

RELOCO_TEST(inject, by_chance) {
  int failed = 0;
  {
    RELOCO_INJECT(point::send, chance(1, 4));
    for (int i = 0; i < 1000; ++i) {
      failed += send() ? 0 : 1;
    }
  }
  RELOCO_CHECK_GT(failed, 150);
  RELOCO_CHECK_LT(failed, 350);
}

RELOCO_TEST(inject, perhaps_never) {
  RELOCO_INJECT(point::send, optional_fault(nth(2)));
  RELOCO_CHECK_OK(send());
}

RELOCO_TEST_EVERY_FAULT(inject, in_a_round_with_another_fault) {
  RELOCO_INJECT(point::send, nth(2));
  RELOCO_FAULT_EXPECT(receive()); // if this ends the round, `send` was not reached, which is right
  RELOCO_CHECK_EQ(send().has_value(), !t.round().failing.has(2));
  RELOCO_CHECK_ERROR(send(), error::connection_reset);
}
