// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// wasm.hpp.
//
// Input: [flags] [steps in each piece] [arguments: 8 bytes] then a module, or with flags % 2 the bodies of three
// functions, each after its size, which get a module around them that has some of everything.
// Checked: whatever a module is, it is refused or runs within its memory, its words and its steps; results are there
// only at the end, and have their types; and in pieces it does the same as at once. With flags & 2 each piece is done
// by another instance, which gets the saved state of the one before. With flags & 4 the last state is changed, with a
// sum that is right again: it is refused, or runs, and all states that follow from it are good.

#include "fuzz_common.hpp"

#include <reloco/wasm.hpp>
#include <reloco/xxhash.hpp>

#include <string_view>
#include <vector>

namespace {
using reloco::span;
namespace wasm = reloco::wasm;
using bytes = std::vector<std::byte>;
using words = std::vector<std::uint64_t>;

void put(bytes &out, std::initializer_list<unsigned> all) {
  for (const unsigned b : all) {
    out.push_back(static_cast<std::byte>(b));
  }
}
void put(bytes &out, const bytes &all) { out.insert(out.end(), all.begin(), all.end()); }
/** @brief A size, as 2 bytes of LEB128. */
void put_size(bytes &out, std::size_t n) {
  put(out, {static_cast<unsigned>(n & 127U) | 128U, static_cast<unsigned>(n >> 7U & 127U)});
}
void section(bytes &out, unsigned id, std::initializer_list<unsigned> all) {
  put(out, {id});
  put_size(out, all.size());
  put(out, all);
}

/** @brief A module with memory, a table, globals, a function of the host, and @p bodies. */
bytes around(const std::vector<bytes> &bodies) {
  bytes m;
  put(m, {0, 'a', 's', 'm', 1, 0, 0, 0});
  // i32 -> i32; nothing; i64 f64 -> f32 i32; i32 i32 -> i32
  section(m, 1,
          {4, 0x60, 1, 0x7F, 1, 0x7F, 0x60, 0, 0, 0x60, 2, 0x7E, 0x7C, 2, 0x7D, 0x7F, 0x60, 2, 0x7F, 0x7F, 1, 0x7F});
  section(m, 2, {1, 1, 'h', 1, 'h', 0, 0});
  section(m, 3, {3, 0, 1, 2});
  section(m, 4, {2, 0x70, 1, 4, 8, 0x6F, 0, 3});
  section(m, 5, {1, 9, 64, 0xC8, 1, 0}); // 64 to 200 bytes, in pages of 1
  section(m, 6, {5, 0x7F, 1,    0x41, 5,    0x0B, 0x7E, 1, 0x42, 7,    0x0B, 0x7D, 1,  0x43, 0,
                 0, 0x80, 0x3F, 0x0B, 0x70, 1,    0xD2, 1, 0x0B, 0x7F, 0,    0x41, 40, 0x0B});
  section(m, 9, {2, 0, 0x41, 0, 0x0B, 4, 0, 1, 2, 3, 1, 0, 2, 1, 1});
  section(m, 12, {2});
  bytes all;
  put(all, {static_cast<unsigned>(bodies.size())});
  for (const bytes &b : bodies) {
    // Two locals of each of four types.
    bytes body;
    put(body, {4, 2, 0x7F, 2, 0x7E, 2, 0x7D, 2, 0x7C});
    put(body, b);
    put(body, {0x0B});
    put_size(all, body.size());
    put(all, body);
  }
  put(m, {10});
  put_size(m, all.size());
  put(m, all);
  section(m, 11, {2, 0, 0x41, 3, 0x0B, 5, 'h', 'e', 'l', 'l', 'o', 1, 3, 'x', 'y', 'z'});
  return m;
}

/** @brief The module that the input stands for. */
bytes module_of(reloco_fuzz::input &in, bool inside) {
  const auto rest = in.bytes();
  if (!inside) {
    return bytes(rest.begin(), rest.end());
  }
  std::vector<bytes> bodies;
  std::size_t at = 0;
  for (int i = 0; i < 3; ++i) {
    const std::size_t left = rest.size() - at;
    const std::size_t n = left == 0 ? 0
                          : i == 2  ? std::min<std::size_t>(left, 4000)
                                    : std::min<std::size_t>(std::to_integer<std::size_t>(rest[at++]), left - 1);
    const auto part = rest.subspan(at, n);
    bodies.emplace_back(part.begin(), part.end());
    at += n;
  }
  return around(bodies);
}

/** @brief One instance, with what it runs in: each of exactly the size that is needed, for the sanitizer. */
struct running {
  words more;
  bytes memory;
  reloco::expected<wasm::instance, wasm::problem> i;
  running(const wasm::program &m, const wasm::host &host, std::size_t size)
      : more(static_cast<std::size_t>(m.words_for(300, 4))), memory(size),
        i(wasm::instance::make(m, host, more, memory, 4)) {}
};

/** @brief Answers each call of the host with 3 times its first argument, and looks at the memory. */
bool answer(wasm::instance &i) {
  const auto x = i.argument<std::uint32_t>(0);
  const auto part = i.bytes(x, 4);
  RELOCO_FUZZ_CHECK(!part || part->size() == 4);
  if (part) {
    (*part)[0] ^= std::byte{1};
  }
  return i.host_id() == 2 ? i.give().has_value() : i.give(static_cast<std::uint32_t>(x * 3U)).has_value();
}

/** @brief What @p i has and does, in as many bytes as that needs. */
bytes state_of(const wasm::instance &i) {
  bytes out;
  RELOCO_FUZZ_CHECK(i.save_with([&out](span<const std::byte> b) {
    out.insert(out.end(), b.begin(), b.end());
    return reloco::result<void>();
  }));
  return out;
}

bool is_restored(wasm::instance &i, const bytes &state, words &work) {
  return i.restore(span<const std::byte>(state), span<std::uint64_t>(work)).has_value();
}

/** @brief Changes some bytes of a state, and goes on from it if that is possible. */
void forge(wasm::instance &i, bytes state, std::uint64_t numbers, std::size_t work_size) {
  const std::size_t n = state.size() - 8U;
  for (unsigned k = 0; k <= numbers % 3U; ++k) {
    const std::uint64_t x = numbers >> (k * 20U + 2U);
    // Most of them near the end: where it is, and the stack.
    const std::size_t back =
        x % 4U == 0 ? static_cast<std::size_t>(x >> 2U) % n : (x >> 2U) % std::min<std::size_t>(n, 64);
    state[n - 1U - back] = static_cast<std::byte>(x >> 12U & 0xFFU);
  }
  const std::uint64_t sum = reloco::xxh64(span<const std::byte>(state).first(n));
  for (unsigned k = 0; k < 8; ++k) {
    state[n + k] = static_cast<std::byte>(sum >> (8U * k) & 0xFFU);
  }
  words work(work_size);
  if (!is_restored(i, state, work)) {
    RELOCO_FUZZ_CHECK(!i.is_running());
    return;
  }
  for (int k = 0; k < 40 && i.is_running(); ++k) {
    const wasm::stop s = i.run(numbers % 7U + 1U);
    RELOCO_FUZZ_CHECK(is_restored(i, state_of(i), work));
    if (s == wasm::stop::host_call) {
      RELOCO_FUZZ_CHECK(i.run(1) == s && answer(i));
    }
  }
}

/** @brief Runs what was begun, in pieces of @p piece steps, and at most @p most of them. */
wasm::stop go(wasm::instance &i, std::uint64_t piece, std::uint64_t most) {
  for (std::uint64_t n = 0; n < most; ++n) {
    const wasm::stop s = i.run(piece);
    if (s == wasm::stop::host_call) {
      RELOCO_FUZZ_CHECK(answer(i));
    } else if (s != wasm::stop::out_of_steps) {
      return s;
    }
  }
  return wasm::stop::out_of_steps;
}
} // namespace

namespace {
/** @brief Two instances of one module, which take turns. */
struct pair {
  wasm::instance &b;
  wasm::instance &c;
  std::size_t work_size; // to look at the module again
  bool in_b{true};

  [[nodiscard]] wasm::instance &now() const { return in_b ? b : c; }
  /** @brief Goes on in the other one. */
  void move() {
    words work(work_size);
    const bytes state = state_of(now());
    in_b = !in_b;
    RELOCO_FUZZ_CHECK(is_restored(now(), state, work) && state_of(now()) == state);
  }
  /** @brief Runs what was begun, in pieces, and moves before each of the first ones if @p moves. */
  wasm::stop go(std::uint64_t piece, std::uint64_t most, bool moves) {
    for (std::uint64_t n = 0; n < most; ++n) {
      if (moves && n < 100) { // to look at the module each time takes long
        move();
      }
      const wasm::stop s = now().run(piece);
      if (s == wasm::stop::host_call) {
        RELOCO_FUZZ_CHECK(answer(now()));
      } else if (s != wasm::stop::out_of_steps) {
        return s;
      }
    }
    return wasm::stop::out_of_steps;
  }
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned flags = in.take_byte();
  const std::uint64_t piece = in.take_byte() % 32U + 1U;
  const std::uint64_t numbers = in.take_u64();
  const bytes code = module_of(in, flags % 2 != 0);

  words notes(code.size() * 2 + 17000);
  const auto m = wasm::program::load(code, notes);
  if (!m) {
    RELOCO_FUZZ_CHECK(m.error().at <= code.size() && !m.error().what.empty());
    RELOCO_FUZZ_CHECK(m.error().code != reloco::error::no_space);
    return 0;
  }
  // With fewer words it is the same module, or there are too few.
  words fewer(m->words_used() + static_cast<std::size_t>(numbers % 64U));
  const auto again = wasm::program::load(code, fewer);
  RELOCO_FUZZ_CHECK(again ? again->words_used() == m->words_used() : again.error().code == reloco::error::no_space);

  const std::uint64_t needs = m->memory_size();
  if (needs > 1U << 20U || m->words_for(300, 4) > 1U << 20U) {
    return 0;
  }
  const auto room = static_cast<std::size_t>(std::min<std::uint64_t>(m->most_memory(), needs + 100));
  const reloco::array<wasm::host_function, 2> functions{{{"h", "h", "i>i", 1}, {"env", "log", "ii>", 2}}};
  const wasm::host host{functions, {}};
  running a(*m, host, room);
  running b(*m, host, room);
  running c(*m, host, room);
  RELOCO_FUZZ_CHECK(a.i.has_value() == b.i.has_value());
  if (!a.i) {
    return 0;
  }
  constexpr std::uint64_t most = 20000;
  const bool moves = flags & 2U;
  pair both{*b.i, *c.i, notes.size() + 700};
  if (a.i->is_running()) { // what it begins with
    const wasm::stop x = go(*a.i, most, 50);
    if (x == wasm::stop::out_of_steps) {
      return 0;
    }
    RELOCO_FUZZ_CHECK(x == both.go(piece, most * 60, moves) && a.memory == (both.in_b ? b.memory : c.memory));
  }
  for (std::uint32_t k = 0; k < std::min(m->functions(), 8U); ++k) {
    const wasm::function_id f{k};
    const auto takes = m->parameters(f);
    const auto gives = m->results(f);
    std::vector<wasm::value> arguments;
    for (std::size_t n = 0; n < takes.size(); ++n) {
      const std::uint64_t x = numbers >> (n % 4 * 16U);
      const bool small = takes[n] == wasm::type::i32 || takes[n] == wasm::type::f32;
      const bool number = small || takes[n] == wasm::type::i64 || takes[n] == wasm::type::f64;
      arguments.emplace_back(takes[n], !number ? 0U : small ? x & 0xFFFFFFFFU : x);
    }
    const bool begun = a.i->begin(f, span<const wasm::value>(arguments)).has_value();
    RELOCO_FUZZ_CHECK(begun == both.now().begin(f, span<const wasm::value>(arguments)).has_value());
    if (!begun) {
      continue;
    }
    if ((flags & 4U) != 0) {
      (void)both.now().run(numbers % 97U + 1U);
      forge(both.now(), state_of(both.now()), numbers, both.work_size);
      return 0;
    }
    const wasm::stop x = go(*a.i, most, 50);
    const wasm::stop y = x == wasm::stop::out_of_steps ? x : both.go(piece, most * 60, moves);
    RELOCO_FUZZ_CHECK(x == y && a.i->results() == both.now().results());
    RELOCO_FUZZ_CHECK(a.i->results() == (x == wasm::stop::done ? gives.size() : 0U));
    if (x == wasm::stop::out_of_steps) {
      return 0;
    }
    RELOCO_FUZZ_CHECK(!a.i->is_running() && a.i->where() <= code.size());
    for (std::size_t n = 0; n < a.i->results(); ++n) {
      const wasm::value v = a.i->returned_value(n);
      RELOCO_FUZZ_CHECK(v.kind() == gives[n] && v.bits() == both.now().returned_value(n).bits());
    }
    RELOCO_FUZZ_CHECK(x != wasm::stop::trap || a.i->why() == both.now().why());
    RELOCO_FUZZ_CHECK(a.memory == (both.in_b ? b.memory : c.memory) && a.i->memory().size() <= room);
  }
  return 0;
}
