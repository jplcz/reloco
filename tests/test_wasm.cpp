// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// wasm.hpp: small modules made here, one made by clang, and what is wrong with others. The official tests of
// WebAssembly 2.0 are not in this repository; they pass, but for what the header says is not here.

#include <reloco/fixed_point.hpp>
#include <reloco/random.hpp>
#include <reloco/wasm.hpp>

#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace wasm = reloco::wasm;
using reloco::array;
using reloco::error;
using reloco::span;
using wasm::stop;
using wasm::trap;
using bytes = std::vector<std::byte>;
using words = std::vector<std::uint64_t>;

span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) noexcept { return span<const std::byte>(b); }
span<std::byte> room(bytes &b RELOCO_LIFETIMEBOUND) noexcept { return span<std::byte>(b); }
span<std::uint64_t> room(words &w RELOCO_LIFETIMEBOUND) noexcept { return span<std::uint64_t>(w); }

bytes unhex(std::string_view s) {
  bytes out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(std::stoi(std::string(s.substr(i, 2)), nullptr, 16)));
  }
  return out;
}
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
bytes number(std::size_t n) {
  bytes out;
  do {
    out.push_back(static_cast<std::byte>((n & 127U) | (n > 127U ? 128U : 0U)));
    n >>= 7U;
  } while (n != 0);
  return out;
}
bytes text(std::string_view s) {
  bytes out = number(s.size());
  for (const char c : s) {
    out.push_back(static_cast<std::byte>(c));
  }
  return out;
}
bytes section(unsigned id, const bytes &body) { return of({id}) + number(body.size()) + body; }
bytes list(unsigned id, const std::vector<bytes> &things) {
  bytes body = number(things.size());
  for (const bytes &t : things) {
    body = body + t;
  }
  return section(id, body);
}
bytes code(const bytes &instructions, const bytes &locals = of({0})) {
  const bytes body = locals + instructions + of({0x0B});
  return number(body.size()) + body;
}
const bytes head = of({0, 'a', 's', 'm', 1, 0, 0, 0});
constexpr unsigned i32 = 0x7F;
constexpr unsigned i64 = 0x7E;

/** @brief A module with one function, "f", of the type @p type, and a memory of one page. */
bytes one(const bytes &type, const bytes &instructions, const bytes &locals = of({0})) {
  return head + list(1, {type}) + list(3, {of({0})}) + list(5, {of({0, 1})}) + list(7, {text("f") + of({0, 0})}) +
         list(10, {code(instructions, locals)});
}
const bytes nothing = of({0x60, 0, 0});
const bytes gives_i32 = of({0x60, 0, 1, i32});
const bytes i32_to_i32 = of({0x60, 1, i32, 1, i32});
const bytes two_to_i32 = of({0x60, 2, i32, i32, 1, i32});

struct RELOCO_OWNER runner {
  bytes module_bytes;
  words notes = words(40000);
  words more;
  bytes memory;
  reloco::optional<wasm::program> m{};
  reloco::optional<wasm::instance> i{};
  reloco::optional<wasm::problem> wrong{};

  explicit runner(bytes b, const wasm::host &given = {}, std::size_t size = 1U << 17U, std::uint32_t stack = 2000,
                  std::uint32_t table_room = 0)
      : module_bytes(std::move(b)), memory(size, std::byte{0xEE}) {
    const auto found = wasm::program::load(view(module_bytes), room(notes));
    if (!found) {
      wrong = found.error();
      return;
    }
    m = *found;
    more.resize(static_cast<std::size_t>(m->words_for(stack, table_room)));
    const auto made = wasm::instance::make(*m, given, room(more), room(memory), table_room);
    if (!made) {
      wrong = made.error();
      return;
    }
    i = *made;
  }
  wasm::function_id id(reloco::string_view name) const {
    return m->find_function(name).value_or(wasm::function_id{0xFFFFFFFFU});
  }
  wasm::global_id global_id(reloco::string_view name) const {
    return m->find_global(name).value_or(wasm::global_id{0xFFFFFFFFU});
  }
  template <typename... T> stop call(reloco::string_view name, T... arguments) {
    const auto f = m->find_function(name);
    EXPECT_TRUE(f) << name.to_std();
    EXPECT_TRUE(i->begin(*f, arguments...)) << name.to_std();
    return i->run(1'000'000);
  }
  template <typename... T> std::int32_t get(T... arguments) {
    EXPECT_EQ(call("f", arguments...), stop::done);
    return i->returned<std::int32_t>().value_or(-12345);
  }
  template <typename... T> trap fails(T... arguments) {
    EXPECT_EQ(call("f", arguments...), stop::trap);
    EXPECT_FALSE(i->is_running());
    return i->why();
  }
};
/** @brief What is wrong with a module. */
std::string problem_of(const bytes &b) {
  const runner r(b);
  return r.wrong ? std::string(r.wrong->what.to_std()) : "nothing";
}

/* clang --target=wasm32 -Os -nostdlib plug.c -Wl,--no-entry,-s,--page-size=1,-z,stack-size=64
#define SHOW(n) __attribute__((export_name(n)))
__attribute__((import_module("env"), import_name("log"))) void log_text(const char *, int);
static int lt(int a, int b) { return a < b; }
static int gt(int a, int b) { return a > b; }
static int (*const orders[])(int, int) = {lt, gt};
static int all[50];
SHOW("sort") int sort(int which) {
  unsigned seed = 1;
  for (int i = 0; i < 50; ++i) all[i] = (seed = seed * 1103515245 + 12345) >> 16;
  for (int i = 1; i < 50; ++i) for (int k = i; k > 0 && orders[which](all[k], all[k - 1]); --k) { int t = all[k]; all[k]
= all[k - 1]; all[k - 1] = t; } log_text("sorted", 6); return all[0];
}
SHOW("hash") unsigned long long hash(const unsigned char *p, int n) { unsigned long long h = 14695981039346656037ull;
while (n--) h = (h ^ *p++) * 1099511628211ull; return h; } SHOW("place") int *place(void) { return all; } SHOW("day")
int day(int d) { switch (d) { case 0: return 7; case 1: return 31; case 2: return -5; case 3: return 12; case 4: return
99; case 5: return 1000; default: return d / (d - 6); } }
*/
const bytes &plugin() {
  static const bytes all = unhex(
      "0061736d0100000001150460027f7f0060017f017f60027f7f017e6000017f020b0103656e76036c6f67000003050401020301040501"
      "7001010105050108a80200072605066d656d6f7279020004736f727400010468617368000205706c61636500030364617900040aba02"
      "04cc0101087f4101210141b87e21020340200241a8828080006a200141ed9c998e046c41b9e0006a2201411076360200200241046a22"
      "020d000b4102210341e0808080002104410121050340200421022003210602400340200241046a22072802002201200228020022084c"
      "200120084e20001b4101460d0120022001360200200720083602002002417c6a21022006417f6a220641014a0d000b0b200441046a21"
      "04200341016a2103200541016a22054132470d000b41c080808000410610808080800041002802e0808080000b3f01017e42a5c688a1"
      "c89ca7f94b210202402001450d000340200220003100008542b383808080207e2102200041016a21002001417f6a22010d000b0b2002"
      "0b080041e0808080000b2100024020004106490d0020002000417a6a6d0f0b20004102742802c8808080000b0b27010041c0000b2073"
      "6f727465640000070000001f000000fbffffff0c00000063000000e8030000");
  return all;
}
constexpr array<wasm::host_function, 1> logs{{{"env", "log", "ii>", 7}}};

TEST(Wasm, APluginOfClang) {
  runner r(plugin(), {logs.as_span(), {}});
  ASSERT_TRUE(r.i) << r.wrong->what.data();
  EXPECT_LT(r.m->memory_size(), 1000U); // with pages of one byte
  std::string said;
  auto answer = [&said](std::uint32_t id, wasm::instance &i) {
    EXPECT_EQ(id, 7U);
    const auto t = i.bytes(i.argument<std::uint32_t>(0), i.argument<std::uint32_t>(1));
    for (const std::byte b : t.value_or(span<std::byte>())) {
      said += static_cast<char>(b);
    }
    return t && i.give();
  };
  for (const int which : {0, 1}) {
    ASSERT_TRUE(r.i->begin(r.id("sort"), which));
    ASSERT_EQ(r.i->finish(1'000'000, answer), stop::done);
    EXPECT_EQ(r.i->returned<std::int32_t>().value_or(-77), which == 0 ? 2749 : 63819) << which;
  }
  EXPECT_EQ(said, "sortedsorted");

  ASSERT_EQ(r.call("place"), stop::done);
  const auto at = r.i->returned<std::uint32_t>().value_or(77U);
  const auto five = r.i->bytes(at, 5);
  ASSERT_TRUE(five);
  for (std::size_t k = 0; k < 5; ++k) {
    (*five)[k] = static_cast<std::byte>(std::string("hello").at(k));
  }
  ASSERT_EQ(r.call("hash", at, 5), stop::done);
  EXPECT_EQ(r.i->returned<std::uint64_t>().value_or(0), 0xA430D84680AABD0BU);
  EXPECT_FALSE(r.i->returned<std::int32_t>());
  const std::vector<std::int32_t> days{7, 31, -5, 12, 99, 1000};
  for (std::size_t d = 0; d < days.size(); ++d) {
    ASSERT_EQ(r.call("day", static_cast<std::int32_t>(d)), stop::done);
    EXPECT_EQ(r.i->returned<std::int32_t>().value_or(-77), days.at(d));
  }
  ASSERT_EQ(r.call("day", 8), stop::done);
  EXPECT_EQ(r.i->returned<std::int32_t>().value_or(-77), 4);
  EXPECT_EQ(r.call("day", 6), stop::trap);
  EXPECT_EQ(r.i->why(), trap::division_by_zero);
}

TEST(Wasm, InPiecesOfAnySize) {
  for (const std::uint64_t piece : {1U, 2U, 7U, 1000U}) {
    runner r(plugin(), {logs.as_span(), {}});
    ASSERT_TRUE(r.i);
    ASSERT_TRUE(r.i->begin(r.id("sort"), 1));
    EXPECT_EQ(r.i->begin(r.id("place")).error(), error::busy);
    std::size_t pieces = 0;
    for (;;) {
      const stop s = r.i->run(piece);
      if (s == stop::host_call) {
        EXPECT_EQ(r.i->run(piece), stop::host_call); // it waits
        EXPECT_FALSE(r.i->give(1));                  // it wants nothing
        EXPECT_TRUE(r.i->give());
      } else if (s == stop::done) {
        break;
      } else {
        ASSERT_EQ(s, stop::out_of_steps);
        ++pieces;
      }
    }
    EXPECT_GT(pieces, 5U);
    EXPECT_EQ(r.i->returned<std::int32_t>().value_or(-77), 63819);
  }
}

TEST(Wasm, WhatItHasTaken) {
  runner whole(plugin(), {logs.as_span(), {}});
  runner pieces(plugin(), {logs.as_span(), {}});
  ASSERT_TRUE(whole.i && pieces.i);
  EXPECT_EQ(whole.i->steps_taken(), 0U);
  ASSERT_EQ(whole.call("day", 6), stop::trap); // a division by zero: what came before it counts, too
  const std::uint64_t before = whole.i->steps_taken();
  EXPECT_GT(before, 5U);
  EXPECT_LT(before, 30U);
  ASSERT_EQ(whole.call("day", 7), stop::done);
  const std::uint64_t took = whole.i->steps_taken() - before;
  // The same call, one step at a time: there are just as many.
  ASSERT_TRUE(pieces.i->begin(pieces.id("day"), 7));
  std::uint64_t n = 1;
  while (n < 1000 && pieces.i->run(1) == stop::out_of_steps) {
    ++n;
    EXPECT_EQ(pieces.i->steps_taken(), n - 1U);
  }
  EXPECT_EQ(n, took);
  EXPECT_EQ(pieces.i->steps_taken(), took);
}
TEST(Wasm, OneThatNeverEnds) {
  runner r(one(nothing, of({0x03, 0x40, 0x0C, 0, 0x0B})));
  ASSERT_TRUE(r.i);
  EXPECT_EQ(r.call("f"), stop::out_of_steps);
  EXPECT_TRUE(r.i->is_running());
  EXPECT_EQ(r.i->run(0), stop::out_of_steps);
  r.i->abandon();
  EXPECT_FALSE(r.i->is_running());
  EXPECT_EQ(r.i->run(10), stop::done);
  EXPECT_EQ(r.call("f"), stop::out_of_steps);
}

TEST(Wasm, WhatDoesALotCostsALot) {
  // memory.fill of 64 KiB, again and again: about 1000 steps each.
  const bytes fill = of({0x41, 0, 0x41, 1, 0x41, 0x80, 0x80, 0x04, 0xFC, 11, 0});
  const bytes count = of({0x23, 0, 0x41, 1, 0x6A, 0x24, 0});
  const bytes loop = of({0x03, 0x40}) + fill + count + of({0x0C, 0, 0x0B});
  runner r(head + list(1, {nothing}) + list(3, {of({0})}) + list(5, {of({0, 1})}) +
           list(6, {of({i32, 1, 0x41, 0, 0x0B})}) + list(7, {text("f") + of({0, 0}), text("n") + of({3, 0})}) +
           list(10, {code(loop)}));
  ASSERT_TRUE(r.i);
  EXPECT_EQ(r.call("f"), stop::out_of_steps);
  const auto n = r.i->global(r.global_id("n")).as<std::int32_t>();
  EXPECT_GT(*n, 900);
  EXPECT_LT(*n, 1000);
}

TEST(Wasm, Traps) {
  EXPECT_EQ(runner(one(nothing, of({0x00}))).fails(), trap::unreachable);
  EXPECT_EQ(runner(one(two_to_i32, of({0x20, 0, 0x20, 1, 0x6D}))).fails(5, 0), trap::division_by_zero);
  EXPECT_EQ(runner(one(two_to_i32, of({0x20, 0, 0x20, 1, 0x6D}))).fails(INT32_MIN, -1), trap::integer_overflow);
  EXPECT_EQ(runner(one(two_to_i32, of({0x20, 0, 0x20, 1, 0x6F}))).get(INT32_MIN, -1), 0);
  EXPECT_EQ(runner(one(i32_to_i32, of({0x20, 0, 0x10, 0}))).fails(1), trap::stack_exhausted);
  runner load(one(i32_to_i32, of({0x20, 0, 0x28, 2, 4})));
  EXPECT_EQ(load.get(65528), 0);
  for (const std::uint32_t at : {65529U, 65532U, 65536U, 0xFFFFFFFCU, 0xFFFFFFFFU}) {
    EXPECT_EQ(load.fails(at), trap::memory_bounds) << at;
  }
  const bytes store = of({0x20, 0, 0x42, 1, 0x37, 0, 0, 0x41, 0});
  runner s(one(i32_to_i32, store));
  EXPECT_EQ(s.get(65528), 0);
  EXPECT_EQ(s.fails(65529), trap::memory_bounds);
  EXPECT_EQ(s.i->where(), s.module_bytes.size() - 3U); // right after the place of the store
}

TEST(Wasm, Jumps) {
  // Out of three blocks by number, each time with one value for the last.
  const bytes table = of({0x02, i32, 0x02, i32,  0x02, i32, 0x41, 10,   0x20, 0, 0x0E, 2,
                          0,    1,   2,    0x0B, 0x41, 1,   0x6A, 0x0B, 0x41, 2, 0x6A, 0x0B});
  runner r(one(i32_to_i32, table));
  ASSERT_TRUE(r.i);
  EXPECT_EQ(r.get(0), 13);
  EXPECT_EQ(r.get(1), 12);
  EXPECT_EQ(r.get(2), 10);
  EXPECT_EQ(r.get(-1), 10);
  // The sum of 1 to n, with what is left over thrown away by the jump.
  const bytes sum = of({0x03, 0x40, 0x20, 0,    0x04, 0x40, 0x20, 1,    0x20, 0,    0x6A, 0x21, 1,    0x20, 0,
                        0x41, 1,    0x6B, 0x21, 0,    0x41, 5,    0x41, 6,    0x0C, 1,    0x0B, 0x0B, 0x20, 1});
  EXPECT_EQ(runner(one(i32_to_i32, sum, of({1, 1, i32}))).get(1000), 500500);
  // Code that is never run has jumps, too, and they are not counted.
  const bytes dead = of({0x02, 0x40, 0x0C, 0, 0x0D, 0,   0x04, 0x40, 0x0C, 1,    0x05, 0x0C, 0,
                         0x0B, 0x0B, 0x20, 0, 0x04, i32, 0x41, 3,    0x05, 0x41, 4,    0x0B});
  runner d(one(i32_to_i32, dead));
  ASSERT_TRUE(d.i);
  EXPECT_EQ(d.get(1), 3);
  EXPECT_EQ(d.get(0), 4);
}

TEST(Wasm, LocalsOfManyTypes) {
  // 3 i32, 2 i64, 1 i32, and the parameter before them.
  const bytes locals = of({3, 3, i32, 2, i64, 1, i32});
  const bytes uses = of({0x42, 5, 0x21, 4,    0x42, 6, 0x21, 5,    0x41, 7,    0x21, 6, 0x41, 8,    0x21, 3,   0x20, 4,
                         0x20, 5, 0x7C, 0xA7, 0x20, 6, 0x6A, 0x20, 3,    0x6A, 0x20, 1, 0x6A, 0x20, 0,    0x6A});
  EXPECT_EQ(runner(one(i32_to_i32, uses, locals)).get(100), 126);
  EXPECT_EQ(problem_of(one(i32_to_i32, of({0x20, 4}), locals)), "a value of another type");
  EXPECT_EQ(problem_of(one(i32_to_i32, of({0x20, 7}), locals)), "no such local");
  EXPECT_EQ(problem_of(one(i32_to_i32, of({0x20, 0}), of({1, 0xFF, 0x7F, i32}))), "so many locals");
}

TEST(Wasm, MemoryGrows) {
  const bytes grow = of({0x20, 0, 0x40, 0});
  runner r(one(i32_to_i32, grow), {}, 3U << 16U);
  ASSERT_TRUE(r.i);
  EXPECT_EQ(r.i->memory().size(), 65536U);
  EXPECT_EQ(r.get(1), 1);
  EXPECT_EQ(r.i->memory().size(), 131072U);
  EXPECT_EQ(r.i->memory()[131071], std::byte{0});
  EXPECT_EQ(r.memory.at(131072), std::byte{0xEE});
  EXPECT_EQ(r.get(2), -1); // the host gave no more
  EXPECT_EQ(r.get(-1), -1);
  EXPECT_EQ(r.get(1), 2);
  EXPECT_EQ(r.get(0), 3);
  EXPECT_EQ(runner(one(nothing, {}), {}, 65535).wrong->code, error::no_space);
}

TEST(Wasm, Data) {
  const auto with = [](unsigned at) {
    return head + list(1, {i32_to_i32}) + list(3, {of({0})}) + list(5, {of({0x08, 10, 0})}) +
           list(7, {text("f") + of({0, 0})}) + section(12, number(2)) +
           list(10, {code(of({0x41, 0, 0x41, 1, 0x20, 0, 0xFC, 8, 1, 0, 0xFC, 9, 1, 0x41, 0, 0x28, 0, 0}))}) +
           list(11, {of({0, 0x41, at, 0x0B}) + text("abc"), of({1}) + text("xyzw")});
  };
  runner r(with(7), {}, 10);
  ASSERT_TRUE(r.i);
  EXPECT_EQ(r.i->memory()[9], std::byte{'c'});
  EXPECT_EQ(r.get(3), 'y' | 'z' << 8 | 'w' << 16);
  EXPECT_EQ(r.fails(1), trap::memory_bounds); // it was dropped
  EXPECT_EQ(r.fails(0), trap::memory_bounds); // 1 is behind the end of nothing
  EXPECT_EQ(r.i->results(), 0U);
  EXPECT_FALSE(r.i->returned<std::int32_t>());
  EXPECT_EQ(r.i->memory()[2], std::byte{'w'});
  EXPECT_EQ(runner(with(8), {}, 10).wrong->code, error::out_of_bounds);
}

bytes with_table(const bytes &instructions, const bytes &limits) {
  return head + list(1, {i32_to_i32, nothing}) + list(3, {of({0}), of({0}), of({1})}) + list(4, {of({0x70}) + limits}) +
         list(7, {text("f") + of({0, 0})}) + list(9, {of({0, 0x41, 1, 0x0B, 2, 1, 2})}) +
         list(10, {code(instructions), code(of({0x20, 0, 0x41, 1, 0x6A})), code({})});
}
TEST(Wasm, CallsThroughATable) {
  runner r(with_table(of({0x41, 41, 0x20, 0, 0x11, 0, 0}), of({0, 4})));
  ASSERT_TRUE(r.i);
  EXPECT_EQ(r.get(1), 42);
  EXPECT_EQ(r.fails(0), trap::no_function);
  EXPECT_EQ(r.fails(2), trap::other_signature);
  EXPECT_EQ(r.fails(4), trap::table_bounds);
  EXPECT_EQ(r.fails(-1), trap::table_bounds);
  // table.grow: only as far as the host gave room, and as the table says.
  const bytes grow = of({0xD0, 0x70, 0x20, 0, 0xFC, 15, 0});
  EXPECT_EQ(runner(with_table(grow, of({0, 4}))).get(1), -1);
  runner g(with_table(grow, of({1, 4, 9})), {}, 0, 100, 1000);
  ASSERT_TRUE(g.i);
  EXPECT_EQ(g.get(3), 4);
  EXPECT_EQ(g.get(3), -1);
  EXPECT_EQ(g.get(2), 7);
  EXPECT_EQ(g.get(1), -1);
}

TEST(Wasm, WhatTheHostGives) {
  const bytes asks =
      head + list(1, {i32_to_i32}) +
      list(2, {text("env") + text("twice") + of({0, 0}), text("env") + text("start") + of({3, i32, 0})}) +
      list(3, {of({0})}) + list(6, {of({i32, 1, 0x23, 0, 0x0B})}) +
      list(7, {text("f") + of({0, 1}), text("g") + of({3, 1}), text("host") + of({0, 0})}) +
      list(10, {code(of({0x20, 0, 0x10, 0, 0x23, 1, 0x6A}))});
  const array<wasm::host_function, 1> twice{{{"env", "twice", "i>i", 3}}};
  const array<wasm::host_global, 1> start{{{"env", "start", 1000}}};
  const wasm::host all{twice.as_span(), start.as_span()};
  runner r(asks, all);
  ASSERT_TRUE(r.i);
  std::vector<std::string> names;
  r.m->for_each_import([&names](const wasm::wanted &i) { names.emplace_back(i.name.to_std()); });
  EXPECT_EQ(names, (std::vector<std::string>{"twice", "start"}));
  const auto answer = [](std::uint32_t, wasm::instance &i) {
    return i.give(i.argument<std::int32_t>(0) * 2).has_value();
  };
  for (const reloco::string_view name : {reloco::string_view("f"), reloco::string_view("host")}) {
    ASSERT_TRUE(r.i->begin(r.id(name), 21));
    ASSERT_EQ(r.i->finish(100, answer), stop::done);
    EXPECT_EQ(r.i->returned<std::int32_t>().value_or(-77), name == "f" ? 1042 : 42);
  }
  const auto g = r.global_id("g");
  EXPECT_TRUE(r.i->set_global(g, 5));
  EXPECT_FALSE(r.i->set_global(g, std::int64_t{5}));
  EXPECT_EQ(r.i->global(g).as<std::int32_t>().value_or(-77), 5);
  // It does not answer, or refuses.
  ASSERT_TRUE(r.i->begin(r.id("f"), 21));
  EXPECT_EQ(r.i->finish(100, [](std::uint32_t, wasm::instance &) { return true; }), stop::trap);
  EXPECT_EQ(r.i->why(), trap::refused);
  ASSERT_TRUE(r.i->begin(r.id("f"), 21));
  EXPECT_EQ(r.i->finish(100, [](std::uint32_t, wasm::instance &i) { return i.give(1) && false; }), stop::trap);
  // Wrong parameters, and names.
  EXPECT_EQ(r.i->begin(r.id("f")).error(), error::invalid_argument);
  EXPECT_EQ(r.i->begin(r.id("f"), std::int64_t{1}).error(), error::invalid_argument);
  EXPECT_EQ(r.m->find_function("g").error(), error::not_found);
  EXPECT_EQ(r.m->find_function("h").error(), error::not_found);
  EXPECT_EQ(r.m->parameters(r.id("f")).size(), 1U);
  EXPECT_EQ(r.m->results(r.id("f"))[0], wasm::type::i32);

  EXPECT_EQ(runner(asks, {twice.as_span(), {}}).wrong->code, error::not_found);
  EXPECT_EQ(runner(asks, {{}, start.as_span()}).wrong->code, error::not_found);
  for (const char *const types : {"", ">", "i>", ">i", "I>i", "i>I", "ii>i", "i>ii", "i", "?>i"}) {
    const array<wasm::host_function, 1> other{{{"env", "twice", types, 3}}};
    EXPECT_EQ(runner(asks, {other.as_span(), start.as_span()}).wrong->code, error::invalid_argument) << types;
  }
  const array<wasm::host_global, 1> wide{{{"env", "start", std::int64_t{1}}}};
  EXPECT_EQ(runner(asks, {twice.as_span(), wide.as_span()}).wrong->code, error::invalid_argument);
}

TEST(Wasm, References) {
  const bytes type = of({0x60, 1, 0x6F, 2, 0x6F, i32});
  runner r(one(type, of({0x20, 0, 0x20, 0, 0xD1})));
  ASSERT_TRUE(r.i);
  ASSERT_EQ(r.call("f", wasm::value::external(0xFFFFFFFFU)), stop::done);
  EXPECT_EQ(r.i->results(), 2U);
  EXPECT_EQ(r.i->returned_value().external_number().value_or(0), 0xFFFFFFFFU);
  EXPECT_EQ(r.i->returned<std::int32_t>(1).value_or(-77), 0);
  ASSERT_EQ(r.call("f", wasm::value(wasm::type::external, 0)), stop::done);
  EXPECT_FALSE(r.i->returned_value().external_number());
  EXPECT_EQ(r.i->returned<std::int32_t>(1).value_or(-77), 1);
  // A function that there is not never gets in.
  runner f(one(of({0x60, 1, 0x70, 0}), {}));
  ASSERT_TRUE(f.i);
  const auto id = f.id("f");
  EXPECT_TRUE(f.i->begin(id, wasm::value::reference(id)));
  f.i->abandon();
  EXPECT_FALSE(f.i->begin(id, wasm::value::reference(wasm::function_id{1})));
}

TEST(Wasm, TheFirstFunction) {
  const bytes b = head + list(1, {nothing}) + list(3, {of({0})}) + list(6, {of({i32, 1, 0x41, 1, 0x0B})}) +
                  list(7, {text("g") + of({3, 0})}) + section(8, number(0)) + list(10, {code(of({0x41, 9, 0x24, 0}))});
  runner r(b);
  ASSERT_TRUE(r.i);
  EXPECT_TRUE(r.i->is_running());
  EXPECT_EQ(r.i->run(100), stop::done);
  EXPECT_EQ(r.i->global(r.global_id("g")).as<std::int32_t>().value_or(-77), 9);
  EXPECT_EQ(runner(b, {}, 0, 0).wrong->code, error::no_space);
}

TEST(Wasm, TwoOfOneModule) {
  const bytes b = one(i32_to_i32, of({0x41, 0, 0x41, 0, 0x28, 0, 0, 0x20, 0, 0x6A, 0x36, 0, 0, 0x41, 0, 0x28, 0, 0}));
  runner r(b);
  ASSERT_TRUE(r.i);
  words w(static_cast<std::size_t>(r.m->words_for(100)));
  bytes memory(65536);
  auto second = wasm::instance::make(*r.m, {}, room(w), room(memory));
  ASSERT_TRUE(second);
  EXPECT_EQ(r.get(5), 5);
  EXPECT_EQ(r.get(5), 10);
  ASSERT_TRUE(second->begin(r.id("f"), 1));
  EXPECT_EQ(second->run(100), stop::done);
  EXPECT_EQ(second->returned<std::int32_t>().value_or(-77), 1);
}

TEST(Wasm, DeepBlocks) {
  constexpr std::size_t deep = 100000;
  bytes b;
  for (std::size_t i = 0; i < deep; ++i) {
    b = std::move(b) + of({0x02, 0x40});
  }
  b = std::move(b) + of({0x0C}) + number(deep - 1U);
  for (std::size_t i = 0; i < deep; ++i) {
    b = std::move(b) + of({0x0B});
  }
  const bytes whole = one(gives_i32, b + of({0x41, 3}));
  words few(whole.size() * 2U + 17000U);
  EXPECT_TRUE(wasm::program::load(view(whole), room(few)));
  words fewer(deep);
  const auto none = wasm::program::load(view(whole), room(fewer));
  ASSERT_FALSE(none);
  EXPECT_EQ(none.error().code, error::no_space);
}

TEST(Wasm, WhatIsRefused) {
  EXPECT_EQ(problem_of({}), "it is not WebAssembly");
  EXPECT_EQ(problem_of(of({0, 'a', 's', 'm', 2, 0, 0, 0})), "another version of WebAssembly");
  EXPECT_EQ(problem_of(head), "nothing");
  EXPECT_EQ(problem_of(head + section(3, bytes{}) + section(1, bytes{})), "the sections are not in order");
  EXPECT_EQ(problem_of(head + section(0, of({1, 0xFF}))), "a name is not UTF-8");
  EXPECT_EQ(problem_of(head + section(13, bytes{})), "no such section");
  EXPECT_EQ(problem_of(head + list(1, {nothing}) + list(3, {of({0})})),
            "functions and their code are not the same number");
  EXPECT_EQ(problem_of(head + list(5, {of({0, 2, 1})})), "a section has another size");
  EXPECT_EQ(problem_of(head + list(5, {of({1, 2, 1})})), "the least is more than the most");
  EXPECT_EQ(problem_of(head + list(5, {of({3, 1, 1})})), "shared memory, or addresses of 64 bits");
  EXPECT_EQ(problem_of(head + list(5, {of({0, 1}), of({0, 1})})), "more than one memory");
  EXPECT_EQ(problem_of(head + list(1, {nothing}) + list(3, {of({0})}) +
                       list(7, {text("b") + of({0, 0}), text("a") + of({0, 0}), text("b") + of({0, 0})}) +
                       list(10, {code({})})),
            "two exports have the same name");
  const auto body = [](const bytes &b) { return problem_of(one(gives_i32, b)); };
  EXPECT_EQ(body({}), "a value is missing");
  EXPECT_EQ(body(of({0x42, 0})), "a value of another type");
  EXPECT_EQ(body(of({0x41, 0, 0x41, 0})), "values are left over");
  EXPECT_EQ(body(of({0x41, 0, 0x02, 0x40, 0x1A, 0x0B, 0x41, 0})), "a value is missing"); // not out of a block
  EXPECT_EQ(body(of({0x0C, 1})), "a jump out of more blocks than there are");
  EXPECT_EQ(body(of({0x05})), "an `else` without its `if`");
  EXPECT_EQ(body(of({0x41, 0, 0x04, i32, 0x41, 0, 0x0B})), "an `if` that gives something has no `else`");
  EXPECT_EQ(body(of({0x10, 1})), "no such function");
  EXPECT_EQ(body(of({0x23, 0})), "no such global");
  EXPECT_EQ(body(of({0x41, 0, 0x28, 3, 0})), "it is not aligned like that");
  EXPECT_EQ(body(of({0xD2, 1})), "no such function");
  EXPECT_EQ(body(of({0xFF})), "no such instruction");
  EXPECT_EQ(body(of({0xFD, 0})), "vectors (SIMD)");
  EXPECT_EQ(body(of({0x12, 0})), "calls that never come back");
  EXPECT_EQ(body(of({0x0B})), "a value is missing");
  EXPECT_EQ(body(of({0x41, 0, 0x0B, 0x01})), "something follows the end of a function");
  // Numbers that are longer than they may be, or have more bits.
  EXPECT_EQ(body(of({0x41, 0x80, 0x80, 0x80, 0x80, 0x70})), "a number is not one, or the end comes too early");
  EXPECT_EQ(body(of({0x41, 0x80, 0x80, 0x80, 0x80, 0x78})), "nothing");
  EXPECT_EQ(body(of({0x41, 0x80, 0x80, 0x80, 0x80, 0x80, 0})), "a number is not one, or the end comes too early");
}

TEST(Wasm, AnyOtherByte) {
  // Each byte of a module is changed in some ways: it is refused, or does something, but only to itself.
  const bytes good = plugin();
  std::size_t runs = 0;
  std::size_t whole = 0;
  bytes start;
  for (std::size_t at = 0; at < good.size(); ++at) {
    whole += runner(start).wrong ? 0U : 1U;
    start.push_back(good.at(at));
    for (const unsigned change : {1U, 0x7FU, 0x80U, 0x10U}) {
      bytes b = good;
      b.at(at) ^= static_cast<std::byte>(change);
      runner r(b, {logs.as_span(), {}}, 2000, 100);
      if (!r.i) {
        continue;
      }
      const auto f = r.m->find_function("sort");
      if (f && r.i->begin(*f, 0)) {
        (void)r.i->finish(5000, [](std::uint32_t, wasm::instance &i) { return i.give().has_value(); });
        ++runs;
      }
    }
  }
  EXPECT_GT(runs, 500U);
  EXPECT_EQ(whole, 2U); // nothing but the head, and types that nobody uses
}

TEST(Wasm, TooFewWords) {
  const bytes b = plugin();
  std::size_t enough = 0;
  for (std::size_t n = 0; enough == 0; ++n) {
    words w(n);
    const auto m = wasm::program::load(view(b), room(w));
    if (m) {
      enough = n;
    } else {
      ASSERT_EQ(m.error().code, error::no_space) << n;
    }
  }
  EXPECT_LT(enough, 120U);
  words w(enough);
  const auto m = wasm::program::load(view(b), room(w));
  ASSERT_TRUE(m);
  bytes memory(static_cast<std::size_t>(m->memory_size()));
  for (std::size_t n = 0; n < 60; ++n) {
    words more(n);
    auto i = wasm::instance::make(*m, {logs.as_span(), {}}, room(more), room(memory));
    if (i && i->begin(m->find_function("sort").value_or(wasm::function_id{}), 0)) {
      (void)i->finish(100000, [](std::uint32_t, wasm::instance &x) { return x.give().has_value(); });
    }
  }
}

TEST(Wasm, FloatsWithoutFloats) {
  // pi, by 4 - 4/3 + 4/5 ..., and its root: bits that a processor gives, too.
  const bytes type = of({0x60, 1, i32, 2, 0x7C, 0x7D});
  const bytes pi = of({0x03, 0x40, 0x20, 1,    0x44, 0,    0,    0,    0,    0,    0,    0x10, 0x40, 0x44, 0,    0,
                       0,    0,    0,    0,    0x10, 0xC0, 0x20, 2,    0x41, 1,    0x71, 0x45, 0x1B, 0x20, 2,    0x41,
                       2,    0x6C, 0x41, 1,    0x6A, 0xB7, 0xA3, 0xA0, 0x21, 1,    0x20, 2,    0x41, 1,    0x6A, 0x22,
                       2,    0x20, 0,    0x48, 0x0D, 0,    0x0B, 0x20, 1,    0x20, 1,    0x9F, 0xB6});
  runner r(one(type, pi, of({2, 1, 0x7C, 1, i32})));
  ASSERT_TRUE(r.i);
  ASSERT_EQ(r.call("f", 1000), stop::done);
  EXPECT_EQ(r.i->returned_value().bits(), 0x4009'1FEF'0A92'65EBU);
  EXPECT_EQ(r.i->returned_value(1).bits(), 0x3FE2'D686U);
  using q16 = reloco::fixed_point<std::int32_t, 16>;
  EXPECT_EQ(r.i->returned<q16>().value_or(q16()).raw(), 205821); // 3.14059...
  EXPECT_EQ(r.i->returned<q16>(1).value_or(q16()).raw(), 116141);
  EXPECT_FALSE(r.i->returned<std::int32_t>());

  using wasm::value;
  EXPECT_EQ(value::f32(q16::from_ratio(-5, 2)).bits(), 0xC0200000U);
  EXPECT_EQ(value::f64(q16::from_ratio(-5, 2)).bits(), 0xC004000000000000U);
  EXPECT_EQ(value::f64(q16::from_ratio(-5, 2)).as<q16>().value_or(q16()).raw(), -163840);
  EXPECT_EQ(value(wasm::type::f32, 0x47000000).as<q16>().error(), error::out_of_range); // 32768
  EXPECT_EQ(value(wasm::type::f32, 0x7FC00000).as<q16>().error(), error::out_of_range);
  EXPECT_EQ(value(5).as<q16>().error(), error::invalid_argument);
}

TEST(Wasm, NumbersOfIeee754) {
  using f = wasm::detail::soft_float<wasm::detail::binary32>;
  using d = wasm::detail::soft_float<wasm::detail::binary64>;
  constexpr std::uint32_t infinity = 0x7F800000;
  constexpr std::uint32_t none = 0x7FC00000;
  static_assert(f::add(0x3F800000, 0x3F800000) == 0x40000000);
  EXPECT_EQ(f::add(0x3F800000, 0x33800000), 0x3F800000U); // half of the last bit: to the even one
  EXPECT_EQ(f::add(0x3F800001, 0x33800000), 0x3F800002U); // and here up
  EXPECT_EQ(f::add(0x3F800000, 0x33800001), 0x3F800001U); // a little more than half
  EXPECT_EQ(f::subtract(0x3F800000, 0x3F800000), 0U);     // 0, not -0
  EXPECT_EQ(f::add(0x80000000, 0x80000000), 0x80000000U); // -0
  EXPECT_EQ(f::subtract(infinity, infinity), none);
  EXPECT_EQ(f::multiply(0x7F7FFFFF, 0x40000000), infinity);
  EXPECT_EQ(f::multiply(0x00000001, 0x3F000000), 0U);          // half of the smallest one: to the even 0
  EXPECT_EQ(f::multiply(0x00000003, 0x3F000000), 2U);          // 1.5 of them
  EXPECT_EQ(f::multiply(0x00800000, 0x3F7FFFFF), 0x00800000U); // rounds up to the first that is not so small
  EXPECT_EQ(f::multiply(0, infinity), none);
  EXPECT_EQ(f::divide(0x3F800000, 0x40400000), 0x3EAAAAABU);
  EXPECT_EQ(f::divide(0x3F800000, 0x80000000), infinity | 0x80000000U);
  EXPECT_EQ(f::divide(0, 0), none);
  EXPECT_EQ(f::square_root(0x40000000), 0x3FB504F3U);
  EXPECT_EQ(f::square_root(0x80000000), 0x80000000U);
  EXPECT_EQ(f::square_root(0xBF800000), none);
  EXPECT_EQ(d::square_root(0x4000000000000000), 0x3FF6A09E667F3BCDU);
  EXPECT_EQ(d::divide(0x3FF0000000000000, 0x4024000000000000), 0x3FB999999999999AU); // 0.1
  EXPECT_EQ(d::convert<wasm::detail::binary32>(0x3FB999999999999A), 0x3DCCCCCDU);
  using direction = f::direction;
  EXPECT_EQ(f::whole(0x40200000, direction::nearest), 0x40000000U); // 2.5
  EXPECT_EQ(f::whole(0x40600000, direction::nearest), 0x40800000U); // 3.5
  EXPECT_EQ(f::whole(0xBF000000, direction::nearest), 0x80000000U); // -0.5
  EXPECT_EQ(f::whole(0xBF000000, direction::down), 0xBF800000U);
  EXPECT_EQ(f::whole(0x00000001, direction::up), 0x3F800000U);
  EXPECT_TRUE(f::equal(0, 0x80000000));
  EXPECT_FALSE(f::equal(none, none));
  EXPECT_FALSE(f::less(none, 0));
  EXPECT_EQ(f::smaller(0, 0x80000000), 0x80000000U);
  EXPECT_EQ(f::larger(0x80000000, 0), 0U);
}

#if defined(RELOCO_ENABLE_FLOAT)
TEST(Wasm, TheProcessorGivesTheSame) {
  using d = wasm::detail::soft_float<wasm::detail::binary64>;
  reloco::splitmix64 random(3);
  const auto same = [](std::uint64_t soft, double hard) {
    return soft == wasm::value(hard).bits() || (d::is_nan(soft) && std::isnan(hard));
  };
  for (int i = 0; i < 100000; ++i) {
    const std::uint64_t x = random.next();
    // The second one is often of about the same size.
    const std::uint64_t y = i % 2 == 0 ? random.next() : x ^ (random.next() >> (i % 13 + 9));
    const double a = wasm::value(wasm::type::f64, x).as<double>().value_or(0);
    const double b = wasm::value(wasm::type::f64, y).as<double>().value_or(0);
    ASSERT_TRUE(same(d::add(x, y), a + b)) << x << " " << y;
    ASSERT_TRUE(same(d::subtract(x, y), a - b)) << x << " " << y;
    ASSERT_TRUE(same(d::multiply(x, y), a * b)) << x << " " << y;
    ASSERT_TRUE(same(d::divide(x, y), a / b)) << x << " " << y;
    ASSERT_TRUE(same(d::square_root(x), std::sqrt(a))) << x;
    ASSERT_EQ(d::less(x, y), a < b) << x << " " << y;
  }
}
TEST(Wasm, Floats) {
  const bytes type = of({0x60, 2, 0x7C, 0x7C, 1, 0x7C});
  runner r(one(type, of({0x20, 0, 0x20, 1, 0xA3})));
  ASSERT_TRUE(r.i);
  ASSERT_EQ(r.call("f", 1.0, 4.0), stop::done);
  EXPECT_DOUBLE_EQ(r.i->returned<double>().value_or(-77), 0.25);
  EXPECT_FALSE(r.i->returned<float>());
  const bytes to_i32 = of({0x60, 1, 0x7D, 1, i32});
  runner t(one(to_i32, of({0x20, 0, 0xA8})));
  ASSERT_TRUE(t.i);
  EXPECT_EQ(t.get(-2147483648.0F), INT32_MIN);
  EXPECT_EQ(t.get(-1.9F), -1);
  EXPECT_EQ(t.fails(2147483648.0F), trap::integer_overflow);
  EXPECT_EQ(t.fails(std::numeric_limits<float>::quiet_NaN()), trap::not_a_number);
  runner n(one(to_i32, of({0x20, 0, 0xFC, 0})));
  ASSERT_TRUE(n.i);
  EXPECT_EQ(n.get(1e20F), INT32_MAX);
  EXPECT_EQ(n.get(std::numeric_limits<float>::quiet_NaN()), 0);
}
#endif

} // namespace
