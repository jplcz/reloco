// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_wasm_state.cpp
 * @brief Tests for saving an instance of `wasm.hpp` and going on with another one: after each step, in all that it can
 * be doing, and with states that somebody has changed.
 */

#include <reloco/wasm.hpp>

#include <reloco/xxhash.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>
#include <utility>
#include <vector>

namespace {
namespace wasm = reloco::wasm;
using reloco::array;
using reloco::error;
using reloco::span;
using wasm::stop;
using bytes = std::vector<std::byte>;
using words = std::vector<std::uint64_t>;

bytes of(std::initializer_list<unsigned> all) {
  bytes out;
  for (const unsigned b : all) {
    out.push_back(static_cast<std::byte>(b));
  }
  return out;
}
bytes operator+(bytes a, const bytes &b) {
  for (const std::byte x : b) {
    a.push_back(x);
  }
  return a;
}
bytes number(std::uint64_t n) {
  bytes out;
  for (; n > 127U; n >>= 7U) {
    out.push_back(static_cast<std::byte>((n & 127U) | 128U));
  }
  out.push_back(static_cast<std::byte>(n));
  return out;
}
bytes text(std::string_view s) {
  bytes out = number(s.size());
  for (const char c : s) {
    out.push_back(static_cast<std::byte>(c));
  }
  return out;
}
/** @brief The first @p n of them. */
bytes first_of(const bytes &all, std::size_t n) {
  bytes out = all;
  out.resize(n);
  return out;
}
/** @brief A section: how many things there are, and those. */
bytes list(unsigned id, std::initializer_list<bytes> things) {
  bytes body = number(things.size());
  for (const bytes &t : things) {
    body = body + t;
  }
  return of({id}) + number(body.size()) + body;
}
bytes code(const bytes &locals, const bytes &instructions) {
  const bytes body = locals + instructions + of({0x0B});
  return number(body.size()) + body;
}
constexpr unsigned i32 = 0x7F;
constexpr unsigned i64 = 0x7E;
constexpr unsigned ref = 0x70;

/**
 * @brief A module that has some of everything.
 *
 * Functions: 0 `ask` of the host (i32 -> i32); 1 `fib` (i32 -> i64) calls itself with a value of its own on the stack
 * and in blocks; 2 `all` (i32 -> i64) asks the host, calls `fib` through the table with two values waiting, writes,
 * grows the memory and the table, and uses up the data and the elements; 3 `hold` (funcref i32 -> i32) has a reference
 * in a local while it asks the host. The host's own function is exported, too.
 */
const bytes &module_bytes() {
  static const bytes all =
      of({0, 'a', 's', 'm', 1, 0, 0, 0}) +
      list(1, {of({0x60, 1, i32, 1, i32}), of({0x60, 1, i32, 1, i64}), of({0x60, 2, ref, i32, 1, i32})}) +
      list(2, {text("h") + text("ask") + of({0, 0})}) + list(3, {of({1}), of({1}), of({2})}) +
      list(4, {of({ref, 1, 2, 6}), of({0x6F, 0, 2})}) + list(5, {of({1, 1, 3})}) +
      list(6, {of({i32, 1, 0x41, 5, 0x0B}), of({i64, 1, 0x42, 7, 0x0B}), of({i32, 0, 0x41, 9, 0x0B}),
               of({ref, 1, 0xD2, 1, 0x0B})}) +
      list(7, {text("fib") + of({0, 1}), text("all") + of({0, 2}), text("hold") + of({0, 3}), text("ask") + of({0, 0}),
               text("count") + of({3, 0})}) +
      list(9, {of({0, 0x41, 0, 0x0B, 1, 1}), of({1, 0, 2, 1, 2})}) + of({12, 1, 1}) +
      list(
          10,
          {code(of({0}),
                of({0x20, 0,   0x41, 2, 0x48, // n < 2
                    0x04, i64, 0x20, 0, 0xAD, // then n
                    0x05,                     // else fib(n - 1) + fib(n - 2)
                    0x02, i64, 0x20, 0, 0x41, 1, 0x6B, 0x10, 1, 0x0B, 0x20, 0, 0x41, 2, 0x6B, 0x10, 1, 0x7C, 0x0B})),
           code(
               of({1, 1, i64}),
               of({0x42, 0xE4, 0,                                  // 100, which stays at the bottom
                   0x20, 0,    0x10, 0,    0x22, 0,                // n = ask(n)
                   0xAD, 0x7C,                                     // + n
                   0x20, 0,    0x41, 0,    0x11, 1,    0,    0x7C, // + table[0](n), which is fib
                   0x21, 1,                                        // to the local
                   0x41, 8,    0x20, 1,    0x37, 3,    0,          // and into the memory
                   0x41, 1,    0x40, 0,    0x1A,                   // one page more
                   0x41, 0x80, 0x80, 4,    0x41, 0,    0x41, 3,    0xFC, 8,    0,    0, // the data to its beginning
                   0xFC, 9,    0,                                                       // are gone
                   0xD2, 2,    0x41, 2,    0xFC, 15,   0,    0x1A,                      // two references more
                   0x41, 1,    0x41, 0,    0x41, 2,    0xFC, 12,   1,    0,             // the elements into the table
                   0xFC, 13,   1,                                                       // are gone
                   0x23, 0,    0x41, 1,    0x6A, 0x24, 0,                               // count + 1
                   0x23, 1,    0x20, 1,    0x7C, 0x24, 1,                               // sum += local
                   0x23, 1,    0x41, 0x80, 0x80, 4,    0x2D, 0,    0,    0xAD, 0x7C, // sum + the first byte of the data
                   0xFC, 16,   0,    0xAD, 0x7C})),                                  // + the size of the table
           code(of({0}), of({0x20, 1, 0x10, 0, 0x20, 0, 0xD1, 0x6A}))}) +            // ask(x) + (f is null)
      list(11, {of({1}) + text("xyz")});
  return all;
}
constexpr array<wasm::host_function, 1> asks{{{"h", "ask", "i>i", 3}}};

/** @brief An instance with its own words and memory, of exactly this size. */
struct RELOCO_OWNER runner {
  bytes module;
  words notes;
  words more;
  bytes memory;
  reloco::optional<wasm::program> m{};
  reloco::optional<wasm::instance> i{};

  explicit runner(const bytes &b = module_bytes(), std::uint32_t stack = 400, std::size_t size = 3U << 16U,
                  std::uint32_t table_room = 4, std::size_t room = 600)
      : module(b), notes(room), memory(size, std::byte{0xEE}) {
    const auto found = wasm::program::load(module, notes);
    m = *found;
    more.resize(static_cast<std::size_t>(m->words_for(stack, table_room)));
    const auto made = wasm::instance::make(*m, {asks.as_span(), {}}, more, memory, table_room);
    i = *made;
  }
  wasm::function_id id(reloco::string_view name) const {
    return m->find_function(name).value_or(wasm::function_id{99});
  }
  bytes saved() const {
    bytes out(1U << 18U);
    const auto n = i->save(out);
    EXPECT_TRUE(n);
    out.resize(n.value_or(0));
    return out;
  }
  reloco::result<void> restore(const bytes &b, std::size_t room = 700) {
    words work(room);
    return i->restore(b, work);
  }
};

/** @brief The same bytes with a sum that is right again. */
bytes with_sum(bytes b) {
  const std::size_t n = b.size() - 8U;
  const std::uint64_t sum = reloco::xxh64(span<const std::byte>(b).first(n));
  for (std::size_t k = 0; k < 8; ++k) {
    b.at(n + k) = static_cast<std::byte>(sum >> (8U * k) & 0xFFU);
  }
  return b;
}
/** @brief Goes on to the end; the host answers with 1 more. */
stop finish(wasm::instance &i, std::uint64_t steps = 100000) {
  return i.finish(steps, [](std::uint32_t id, wasm::instance &w) {
    EXPECT_EQ(id, 3U);
    return w.give(w.argument<std::uint32_t>(0) + 1U).has_value();
  });
}
constexpr std::uint64_t all_of_5 = 7 + (100 + 6 + 8) + 'x' + 4; // ask(5) = 6, and fib(6) = 8

/** @brief One step, as it is done without moving. */
stop step(wasm::instance &i) {
  const stop s = i.run(1);
  if (s != stop::host_call) {
    return s;
  }
  EXPECT_EQ(i.argument<std::uint32_t>(0), 5U);
  EXPECT_TRUE(i.give(6));
  return stop::out_of_steps;
}
/** @brief Goes from @p now to @p next, and does a step there; if that calls the host, it also comes back. */
stop move_and_step(runner &now, runner &next) {
  const bytes state = now.saved();
  EXPECT_TRUE(next.restore(state));
  EXPECT_EQ(next.saved(), state);
  EXPECT_EQ(next.i->steps_taken(), now.i->steps_taken());
  const stop s = next.i->run(1);
  if (s != stop::host_call) {
    return s;
  }
  EXPECT_TRUE(now.restore(next.saved()));
  EXPECT_EQ(now.i->run(1), stop::host_call); // it still waits
  EXPECT_EQ(now.i->host_id(), 3U);
  EXPECT_EQ(now.i->argument<std::uint32_t>(0), 5U);
  EXPECT_TRUE(now.i->give(6));
  EXPECT_TRUE(next.restore(now.saved())); // and after the answer
  return stop::out_of_steps;
}
TEST(WasmState, GoesOnElsewhereAfterEachStep) {
  runner whole;
  ASSERT_TRUE(whole.i->begin(whole.id("all"), 5));
  std::size_t steps = 1;
  while (step(*whole.i) == stop::out_of_steps) {
    ++steps;
  }
  ASSERT_EQ(whole.i->returned<std::uint64_t>().value_or(0), all_of_5);

  runner a;
  runner b(module_bytes(), 300, (3U << 16U) + 77U, 5); // other sizes
  ASSERT_TRUE(a.i->begin(a.id("all"), 5));
  std::size_t moves = 0;
  for (stop s = stop::out_of_steps; s == stop::out_of_steps; ++moves) {
    s = moves % 2U == 0 ? move_and_step(a, b) : move_and_step(b, a);
    ASSERT_NE(s, stop::trap) << moves;
  }
  EXPECT_EQ(moves, steps);
  EXPECT_GT(moves, 200U);
  const runner &last = moves % 2U == 0 ? a : b;
  EXPECT_EQ(last.i->returned<std::uint64_t>().value_or(0), all_of_5);
  EXPECT_EQ(last.saved(), whole.saved());
}

TEST(WasmState, WhatTheHostIsAskedFirst) {
  // Its own function is called through the module: before it is asked, while it is, and after it has answered.
  runner a;
  runner b;
  runner c;
  runner d;
  ASSERT_TRUE(a.i->begin(a.id("ask"), 70));
  ASSERT_TRUE(b.restore(a.saved(), 0)); // no function of the module runs
  ASSERT_EQ(b.i->run(9), stop::host_call);
  ASSERT_TRUE(c.restore(b.saved(), 0));
  ASSERT_EQ(c.i->run(9), stop::host_call);
  EXPECT_EQ(c.i->argument<std::uint32_t>(0), 70U);
  ASSERT_TRUE(c.i->give(71));
  ASSERT_TRUE(d.restore(c.saved(), 0));
  ASSERT_EQ(d.i->run(9), stop::done);
  EXPECT_EQ(d.i->returned<std::uint32_t>().value_or(0), 71U);
}

TEST(WasmState, WhenNothingRuns) {
  runner a;
  ASSERT_TRUE(a.i->begin(a.id("all"), 5));
  ASSERT_EQ(finish(*a.i), stop::done);
  const bytes state = a.saved();
  EXPECT_LT(state.size(), 700U); // 128 KiB of memory, of which most is 0
  runner b;
  ASSERT_TRUE(b.i->begin(b.id("fib"), 9)); // is forgotten
  ASSERT_EQ(b.i->run(20), stop::out_of_steps);
  ASSERT_TRUE(b.restore(state, 0));
  EXPECT_FALSE(b.i->is_running());
  EXPECT_EQ(b.i->results(), 0U);
  EXPECT_EQ(b.i->memory().size(), 2U << 16U);
  EXPECT_EQ(b.i->global(b.m->find_global("count").value_or(wasm::global_id{99})).as<std::int32_t>().value_or(0), 6);
  // Its data are gone, so it cannot do that again.
  ASSERT_TRUE(b.i->begin(b.id("all"), 5));
  EXPECT_EQ(finish(*b.i), stop::trap);
  EXPECT_EQ(b.i->why(), wasm::trap::memory_bounds);
  // But with an older state it can.
  runner fresh;
  ASSERT_TRUE(b.restore(fresh.saved(), 0));
  EXPECT_EQ(b.i->memory().size(), 1U << 16U);
  ASSERT_TRUE(b.i->begin(b.id("all"), 5));
  ASSERT_EQ(finish(*b.i), stop::done);
  EXPECT_EQ(b.i->returned<std::uint64_t>().value_or(0), all_of_5);
}

TEST(WasmState, TooLittleRoom) {
  runner a;
  ASSERT_TRUE(a.i->begin(a.id("fib"), 12));
  ASSERT_EQ(a.i->run(60), stop::out_of_steps);
  const bytes running = a.saved();
  bytes small(running.size() - 1U);
  EXPECT_EQ(a.i->save(small).error(), error::no_space);

  runner b;
  std::size_t least = 0;
  while (!b.restore(running, least)) {
    EXPECT_EQ(b.restore(running, least).error(), error::no_space);
    EXPECT_FALSE(b.i->is_running());
    ++least;
  }
  EXPECT_GT(least, 20U);
  ASSERT_EQ(finish(*b.i), stop::done);
  EXPECT_EQ(b.i->returned<std::uint64_t>().value_or(0), 144U);
  runner low(module_bytes(), 20);
  EXPECT_EQ(low.restore(running).error(), error::no_space);
  // Just enough for what is there is not enough for what the function may still do.
  runner begun;
  ASSERT_TRUE(begun.i->begin(begun.id("all"), 5));
  const bytes at_start = begun.saved();
  std::size_t fit = 0;
  for (std::uint32_t stack = 1; stack < 60; ++stack) {
    runner s(module_bytes(), stack);
    if (s.restore(at_start)) {
      ++fit;
      const stop how = finish(*s.i);
      EXPECT_TRUE(how == stop::done || s.i->why() == wasm::trap::stack_exhausted) << stack;
    } else {
      EXPECT_EQ(fit, 0U);
    }
  }
  EXPECT_GT(fit, 10U);

  ASSERT_TRUE(a.restore(runner().saved()));
  ASSERT_TRUE(a.i->begin(a.id("all"), 5));
  ASSERT_EQ(finish(*a.i), stop::done);
  runner memory(module_bytes(), 400, 1U << 16U);
  EXPECT_EQ(memory.restore(a.saved()).error(), error::no_space);
  runner table(module_bytes(), 400, 3U << 16U, 1);
  EXPECT_EQ(table.restore(a.saved()).error(), error::no_space);
}

TEST(WasmState, OfAnotherModule) {
  bytes other = module_bytes();
  other.at(other.size() - 1U) = std::byte{'!'};
  runner a(other);
  runner b;
  EXPECT_EQ(b.restore(a.saved()).error(), error::invalid_argument);
}

/** @brief A state that is not as it was written is refused, wherever that is. */
TEST(WasmState, Damaged) {
  runner a;
  ASSERT_TRUE(a.i->begin(a.id("all"), 5));
  ASSERT_EQ(a.i->run(1000), stop::host_call);
  const bytes good = a.saved();
  runner b;
  for (std::size_t n = 0; n < good.size(); ++n) {
    EXPECT_FALSE(b.restore(first_of(good, n))) << n;
    bytes bad = good;
    bad.at(n) ^= std::byte{4};
    EXPECT_FALSE(b.restore(bad)) << n;
    EXPECT_FALSE(b.i->is_running());
  }
  EXPECT_EQ(b.restore(good + of({0})).error(), error::bad_message);
  EXPECT_FALSE(b.i->is_running());
  EXPECT_TRUE(b.restore(good));
}

/** @brief Whoever changes a state can make its sum right. What is accepted then has to be a state as any other: it
 * runs, and wherever it gets to can be saved and restored. */
TEST(WasmState, Forged) {
  std::size_t accepted = 0;
  std::size_t refused = 0;
  for (const std::uint64_t steps : {1U, 3U, 9U, 20U, 47U, 90U, 150U}) {
    for (const reloco::string_view name : {"all", "fib"}) {
      runner a;
      ASSERT_TRUE(a.i->begin(a.id(name), 6));
      if (a.i->run(steps) == stop::host_call && steps > 20U) {
        ASSERT_TRUE(a.i->give(7));
        ASSERT_EQ(a.i->run(steps), stop::out_of_steps);
      }
      const bytes good = a.saved();
      runner b;
      for (std::size_t n = 4; n + 8U < good.size(); ++n) {
        for (const unsigned change : {1U, 2U, 3U, 0x7FU, 0x40U, 0x80U}) {
          bytes bad = good;
          bad.at(n) ^= static_cast<std::byte>(change);
          if (!b.restore(with_sum(bad))) {
            ++refused;
            continue;
          }
          ++accepted;
          for (int k = 0; k < 4 && b.i->is_running(); ++k) {
            (void)finish(*b.i, 7);
            const bytes later = b.saved();
            ASSERT_TRUE(b.restore(later)) << steps << ' ' << n << ' ' << change;
          }
        }
      }
    }
  }
  EXPECT_GT(accepted, 1000U); // other numbers
  EXPECT_GT(refused, 1000U);
}

/** @brief The end of a state, from what it was doing on. */
struct tail {
  unsigned doing{1}; // running; 2: waits; 3: the host is to be asked; 4: has answered
  reloco::optional<std::uint64_t> host{};
  std::uint64_t function{0};
  std::uint64_t pc{0};
  std::uint64_t locals{0};
  std::vector<std::uint64_t> stack{};
};
/** @brief A new instance that is doing that. */
bytes state_with(const tail &t) {
  bytes b = runner().saved(); // ends with 0, for nothing, and the sum
  b.resize(b.size() - 9U);
  b = b + number(t.doing);
  if (t.host) {
    b = b + number(*t.host);
  }
  b = b + number(t.function) + number(t.pc) + number(t.locals) + number(t.stack.size());
  for (const std::uint64_t v : t.stack) {
    b = b + number(v);
  }
  return with_sum(b + bytes(8));
}

TEST(WasmState, ValuesOfTheWrongType) {
  // `hold` waits for the host: a reference and a number as locals, two words of the call, and the argument.
  runner a;
  ASSERT_TRUE(a.i->begin(a.id("hold"), wasm::value(wasm::type::function, 0), 8));
  ASSERT_EQ(a.i->run(1000), stop::host_call);
  const std::uint64_t pc = a.i->where();
  const tail good{2, std::uint64_t{0}, 4, pc, 0, {0, 8, 0, 0, 8}};
  ASSERT_EQ(a.i->run(1), stop::host_call);

  runner b;
  ASSERT_TRUE(b.restore(state_with(good)));
  ASSERT_EQ(b.i->run(1), stop::host_call);
  ASSERT_TRUE(b.i->give(20));
  ASSERT_EQ(b.i->run(100), stop::done);
  EXPECT_EQ(b.i->returned<std::int32_t>().value_or(0), 21);

  auto refused = [&b, &good](auto change) -> bool {
    tail t = good;
    change(t);
    const auto r = b.restore(state_with(t));
    return !r && r.error() == error::bad_message && !b.i->is_running();
  };
  static constexpr std::uint64_t much = std::uint64_t{1} << 32U;
  EXPECT_FALSE(refused([](tail &t) { t.stack.at(0) = 4; })); // the last function
  EXPECT_TRUE(refused([](tail &t) { t.stack.at(0) = 5; }));  // there is none
  EXPECT_TRUE(refused([](tail &t) { t.stack.at(1) = much; }));
  EXPECT_TRUE(refused([](tail &t) { t.stack.at(4) = much; }));
  EXPECT_TRUE(refused([](tail &t) { t.stack.at(2) = 1; })); // where to go on when nobody has called
  EXPECT_TRUE(refused([](tail &t) { t.stack.at(3) = much; }));
  EXPECT_TRUE(refused([](tail &t) { t.stack.resize(4); }));
  EXPECT_TRUE(refused([](tail &t) { t.stack.push_back(0); }));
  EXPECT_TRUE(refused([](tail &t) { ++t.pc; }));
  EXPECT_TRUE(refused([](tail &t) { --t.pc; })); // within the call
  EXPECT_TRUE(refused([](tail &t) { t.pc = 0; }));
  EXPECT_TRUE(refused([](tail &t) { t.pc = 0xFFFFFFFFU; }));
  EXPECT_TRUE(refused([](tail &t) { t.locals = 1; }));
  EXPECT_TRUE(refused([](tail &t) { t.function = 3; }));
  EXPECT_TRUE(refused([](tail &t) { t.function = 1; })); // that of the host
  EXPECT_TRUE(refused([](tail &t) { t.function = 0; }));
  EXPECT_TRUE(refused([](tail &t) { t.host = 1U; }));
  EXPECT_TRUE(refused([](tail &t) { t.doing = 3; }));
  EXPECT_TRUE(refused([](tail &t) { t.doing = 4; }));
  EXPECT_TRUE(refused([](tail &t) { // it does not wait, so there is a value too few or too many
    t.doing = 1;
    t.host = reloco::nullopt;
    t.stack.resize(4);
  }));
  EXPECT_TRUE(refused([](tail &t) { // its locals begin where the stack ends
    t.locals = 400;
    t.stack.resize(400);
  }));
  // Two bytes on, the reference is on the stack, above the answer of the host.
  const auto further = [](tail &t, std::uint64_t answer, std::uint64_t reference) {
    t.doing = 1;
    t.host = reloco::nullopt;
    t.pc += 2;
    t.stack = {0, 8, 0, 0, answer, reference};
  };
  EXPECT_FALSE(refused([&further](tail &t) { further(t, 8, 4); }));
  EXPECT_TRUE(refused([&further](tail &t) { further(t, 8, 5); }));
  EXPECT_TRUE(refused([&further](tail &t) { further(t, much, 0); }));
  EXPECT_TRUE(refused([&further](tail &t) { // nothing was called there
    further(t, 8, 8);
    t.doing = 2;
    t.host = 0U;
  }));
  // Only the host's own function is called.
  const auto direct = [](tail &t, unsigned doing, std::uint64_t host, std::uint64_t value) {
    t = {doing, host, 0, 0, 0, {value}};
  };
  for (const unsigned doing : {2U, 3U, 4U}) {
    EXPECT_FALSE(refused([&](tail &t) { direct(t, doing, 0, 8); }));
    EXPECT_TRUE(refused([&](tail &t) { direct(t, doing, 0, much); }));
    EXPECT_TRUE(refused([&](tail &t) { direct(t, doing, 1, 8); }));
    EXPECT_TRUE(refused([&](tail &t) { direct(t, doing, 4, 8); })); // there is none
  }
  EXPECT_FALSE(refused([](tail &t) { // but this is what it is like after the answer
    t.doing = 1;
    t.host = reloco::nullopt;
  }));
}

/** @brief Many calls, each within very many blocks: to look at all of both for each of them would take long. */
TEST(WasmState, DeepBlocksAndManyCalls) {
  constexpr std::size_t depth = 20000;
  bytes inside = of({0x42, 1, 0x02, 0x40, 0x42, 2, 0x1A}); // one value below all blocks
  for (std::size_t k = 1; k < depth; ++k) {
    inside = std::move(inside) + of({0x02, 0x40});
  }
  inside =
      std::move(inside) + of({0x20, 0, 0x04, 0x40, 0x20, 0, 0x41, 1, 0x6B, 0x10, 0, 0x1A, 0x0B}); // if (n) f(n - 1)
  inside.resize(inside.size() + depth, std::byte{0x0B});
  const bytes m = of({0, 'a', 's', 'm', 1, 0, 0, 0}) + list(1, {of({0x60, 1, i32, 1, i64})}) + list(3, {of({0})}) +
                  list(7, {text("f") + of({0, 0})}) + list(10, {code(of({0}), inside)});
  runner a(m, 90000, 0, 0, 300000);
  ASSERT_TRUE(a.i->begin(a.id("f"), 8000));
  ASSERT_EQ(a.i->run(depth * 8000U), stop::out_of_steps);
  runner b(m, 90000, 0, 0, 300000);
  ASSERT_TRUE(b.restore(a.saved(), 400000));
  EXPECT_EQ(b.saved(), a.saved());
}

TEST(WasmState, PlacesThatNothingReaches) {
  // A call after `unreachable`, where anything could be on the stack; then the end of the function.
  const bytes m = of({0, 'a', 's', 'm', 1, 0, 0, 0}) + list(1, {of({0x60, 1, i32, 1, i32})}) +
                  list(2, {text("h") + text("ask") + of({0, 0})}) + list(3, {of({0})}) +
                  list(7, {text("f") + of({0, 1})}) + list(10, {code(of({0}), of({0x00, 0x10, 0}))});
  runner a(m, 50, 0);
  ASSERT_TRUE(a.i->begin(a.id("f"), 1));
  const bytes good = a.saved();
  ASSERT_TRUE(a.restore(good));
  // Its end: what it was doing, function, place, locals, top, 3 words.
  const std::size_t at = good.size() - 8U - 8U;
  ASSERT_EQ(good.at(at), std::byte{1});
  const unsigned start = std::to_integer<unsigned>(good.at(at + 2U));
  const bytes before = first_of(good, at);
  const auto with = [&before](const bytes &end) { return with_sum(before + end + bytes(8)); };
  ASSERT_TRUE(a.restore(with(of({1, 2, start, 0, 3, 1, 0, 0}))));
  EXPECT_EQ(a.restore(with(of({1, 2, start + 1U, 0, 3, 1, 0, 0}))).error(), error::bad_message);
  EXPECT_EQ(a.restore(with(of({2, 0, 2, start + 3U, 0, 3, 1, 0, 0}))).error(), error::bad_message);
  EXPECT_EQ(a.restore(with(of({2, 0, 2, start + 3U, 0, 4, 1, 0, 0, 1}))).error(), error::bad_message);
}
} // namespace
