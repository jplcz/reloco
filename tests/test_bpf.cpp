// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// bpf.hpp. Two of the programs were made by clang; what the larger one gives was compared with the same source as code
// for this machine.

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/bpf.hpp>
#include <reloco/error.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <vector>

namespace {

using reloco::array;
using reloco::bpf_address;
using reloco::bpf_region;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

/** One instruction. */
struct op {
  unsigned code{0};
  unsigned to{0};
  unsigned from{0};
  int offset{0};
  std::int32_t value{0};
};
constexpr op leave{0x95};
bytes code_of(const std::vector<op> &all) {
  bytes out;
  for (const op &o : all) {
    const unsigned offset = static_cast<std::uint16_t>(o.offset);
    const auto value = static_cast<std::uint32_t>(o.value);
    for (const unsigned b : {o.code, o.from << 4U | o.to, offset & 0xFFU, offset >> 8U, value & 0xFFU,
                             value >> 8U & 0xFFU, value >> 16U & 0xFFU, value >> 24U}) {
      out.push_back(static_cast<std::byte>(b));
    }
  }
  return out;
}
bytes decoded(string_view text) {
  bytes out(reloco::base64_decoded_max_size(text.size()));
  const auto n = reloco::base64_decode(text, out);
  EXPECT_TRUE(n);
  out.resize(n ? *n : 0);
  return out;
}
/** Why it is refused, or nothing. */
std::string refused(const std::vector<op> &all) {
  reloco::bpf_verifier<16> work;
  const bytes code = code_of(all);
  const auto p = work.verify(code);
  return p ? std::string() : std::to_string(p.error().at) + ": " + std::string(p.error().what);
}
result<std::uint64_t> run(const std::vector<op> &all, span<const bpf_region> memory = {}, std::uint64_t most = 1000) {
  reloco::bpf_verifier<64> work;
  reloco::bpf_machine<2> machine;
  const bytes code = code_of(all);
  const auto p = work.verify(code);
  if (!p) {
    ADD_FAILURE() << p.error().at << ": " << std::string(p.error().what);
    return reloco::unexpected(error::invalid_argument);
  }
  return machine.run(*p, memory, most);
}
/** What an instruction makes of R1 and R2; it leaves the result in R1. */
std::uint64_t calculated(const op &o, std::uint64_t a, std::uint64_t b) {
  const auto half = [](std::uint64_t v, unsigned shift) { return static_cast<std::int32_t>(v >> shift & 0xFFFFFFFFU); };
  const auto r = run({{0x18, 1, 0, 0, half(a, 0)},
                      {0, 0, 0, 0, half(a, 32)},
                      {0x18, 2, 0, 0, half(b, 0)},
                      {0, 0, 0, 0, half(b, 32)},
                      o,
                      {0xBF, 0, 1},
                      leave});
  EXPECT_TRUE(r);
  return r ? *r : 0;
}

TEST(Bpf, Calculates) {
  constexpr std::uint64_t all = ~std::uint64_t{0};
  constexpr std::uint64_t least = std::uint64_t{1} << 63U;
  struct row {
    op o;
    std::uint64_t a;
    std::uint64_t b;
    std::uint64_t wanted;
  };
  const std::vector<row> rows{
      {{0x0F, 1, 2}, all, 2, 1},                                        // +
      {{0x0C, 1, 2}, all, 2, 1},                                        // in 32 bits, the others are 0
      {{0x07, 1, 0, 0, -1}, 5, 0, 4},                                   // a constant has a sign
      {{0x04, 1, 0, 0, -1}, 0, 0, 0xFFFFFFFF},                          //
      {{0x1F, 1, 2}, 1, 2, all},                                        // -
      {{0x2F, 1, 2}, all, all, 1},                                      // *
      {{0x3F, 1, 2}, all, 0, 0},                                        // by 0
      {{0x9F, 1, 2}, all, 0, all},                                      //
      {{0x9C, 1, 2}, all, 0, 0xFFFFFFFF},                               //
      {{0x3F, 1, 2}, all, 10, all / 10},                                // no signs
      {{0x3F, 1, 2, 1}, all - 6, 2, all - 2},                           // -7 / 2 = -3
      {{0x9F, 1, 2, 1}, all - 6, 2, all},                               // -7 % 2 = -1
      {{0x9F, 1, 2, 1}, 7, all - 1, 1},                                 // 7 % -2 = 1
      {{0x3F, 1, 2, 1}, least, all, least},                             // the quotient that there is no number for
      {{0x9F, 1, 2, 1}, least, all, 0},                                 //
      {{0x3C, 1, 2, 1}, 0x80000000, all, 0x80000000},                   //
      {{0x3C, 1, 2, 1}, 0xFFFFFFF9, 2, 0xFFFFFFFD},                     //
      {{0x6F, 1, 2}, 1, 64 + 3, 8},                                     // shifts by the lowest bits only
      {{0x6C, 1, 2}, 1, 32 + 3, 8},                                     //
      {{0x7F, 1, 2}, all, 63, 1},                                       //
      {{0xCF, 1, 2}, least, 63, all},                                   // with the sign
      {{0xCC, 1, 2}, 0x80000000, 31, 0xFFFFFFFF},                       //
      {{0xC7, 1, 0, 0, 0}, least, 0, least},                            //
      {{0x87, 1}, 1, 0, all},                                           // the negative
      {{0x84, 1}, 1, 0, 0xFFFFFFFF},                                    //
      {{0xBC, 1, 2}, 0, all, 0xFFFFFFFF},                               // copies
      {{0xBF, 1, 2, 8}, 0, 0x80, all - 0x7F},                           // and extends
      {{0xBF, 1, 2, 32}, 0, 0x80000000, all - 0x7FFFFFFF},              //
      {{0xBC, 1, 2, 16}, 0, 0x8000, 0xFFFF8000},                        //
      {{0xD4, 1, 0, 0, 16}, 0x1122334455667788, 0, 0x7788},             // little-endian
      {{0xDC, 1, 0, 0, 16}, 0x1122334455667788, 0, 0x8877},             // big-endian
      {{0xDC, 1, 0, 0, 64}, 0x1122334455667788, 0, 0x8877665544332211}, //
      {{0xD7, 1, 0, 0, 32}, 0x1122334455667788, 0, 0x88776655},         // turned
  };
  for (const row &r : rows) {
    EXPECT_EQ(calculated(r.o, r.a, r.b), r.wanted) << std::hex << r.o.code << ' ' << r.a << ' ' << r.b;
  }
}

TEST(Bpf, Compares) {
  struct row {
    unsigned code;
    std::uint64_t a;
    std::uint64_t b;
    bool wide;
    bool narrow; // what comes out if only 32 bits are compared
  };
  constexpr std::uint64_t minus = ~std::uint64_t{0};
  constexpr std::uint64_t high = std::uint64_t{1} << 32U;
  for (const row &r : std::vector<row>{{0x1D, high, 0, false, true},
                                       {0x5D, high, 0, true, false},
                                       {0x2D, minus, 1, true, true},
                                       {0x3D, 1, 1, true, true},
                                       {0x4D, high, high, true, false},
                                       {0x6D, minus, 1, false, false},
                                       {0x7D, 0x80000000, 1, true, false},
                                       {0xAD, 1, minus, true, true},
                                       {0xBD, high, 0, false, true},
                                       {0xCD, minus, 0, true, true},
                                       {0xCD, 0x80000000, 0, false, true},
                                       {0xDD, 5, 5, true, true}}) {
    for (const bool wide : {true, false}) {
      const auto half = [](std::uint64_t v, unsigned shift) {
        return static_cast<std::int32_t>(v >> shift & 0xFFFFFFFFU);
      };
      const auto v = run({{0x18, 1, 0, 0, half(r.a, 0)},
                          {0, 0, 0, 0, half(r.a, 32)},
                          {0x18, 2, 0, 0, half(r.b, 0)},
                          {0, 0, 0, 0, half(r.b, 32)},
                          {0xB7, 0, 0, 0, 1},
                          {wide ? r.code : r.code + 1, 1, 2, 1},
                          {0xB7, 0, 0, 0, 0},
                          leave});
      ASSERT_TRUE(v);
      EXPECT_EQ(*v != 0, wide ? r.wide : r.narrow) << std::hex << r.code << ' ' << wide;
    }
  }
}

TEST(Bpf, UsesOnlyItsMemory) {
  array<std::byte, 16> own{};
  const array<std::byte, 8> given{{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{0x84}}};
  const array<bpf_region, 2> memory{{bpf_region::read_only(given), bpf_region::writable(own)}};
  const auto load = [&memory](unsigned code, int offset) { return run({{code, 0, 1, offset}, leave}, memory); };
  EXPECT_EQ(load(0x71, 3).value_or(0), 0x84U);
  EXPECT_EQ(load(0x91, 3).value_or(0), ~std::uint64_t{0} - 0x7B); // with its sign
  EXPECT_EQ(load(0x61, 0).value_or(0), 0x84030201U);
  EXPECT_EQ(load(0x81, 0).value_or(0), 0xFFFFFFFF84030201U);
  EXPECT_EQ(load(0x79, 0).value_or(0), 0x84030201U);
  EXPECT_EQ(load(0x79, 1).error(), error::permission_denied);
  EXPECT_EQ(load(0x71, 8).error(), error::permission_denied);
  EXPECT_EQ(load(0x71, -1).error(), error::permission_denied);
  EXPECT_EQ(run({{0x71, 0, 2}, leave}, memory).error(), error::permission_denied); // a size is no address
  EXPECT_EQ(run({{0x72, 1, 0, 0, 1}, {0xB7, 0}, leave}, memory).error(), error::permission_denied); // read-only

  // R3 = the second region: a number, and then atomic operations on it.
  const auto high = static_cast<std::int32_t>(bpf_address(1, 0) >> 32U);
  const auto r = run({{0x18, 3, 0, 0, 8},
                      {0, 0, 0, 0, high},
                      {0x7A, 3, 0, 0, -2},   // -2
                      {0xB7, 4, 0, 0, 5},    //
                      {0xDB, 3, 4, 0, 0x01}, // adds 5, and gives -2
                      {0xBF, 0, 4},          //
                      {0xB7, 5, 0, 0, 9},    //
                      {0xDB, 3, 5, 0, 0xF1}, // not equal to R0: gives 3
                      {0xDB, 3, 5, 0, 0xF1}, // equal: 9
                      {0xC3, 3, 5, 0, 0x40}, // or 9
                      {0xDB, 3, 5, 0, 0xE1}, // the same for the same
                      leave},
                     memory);
  EXPECT_EQ(r.value_or(0), 3U);
  EXPECT_EQ(own[8], std::byte{9});
  EXPECT_EQ(own[9], std::byte{0});
  EXPECT_EQ(own[7], std::byte{0});

  // Its stack begins empty and ends at R10.
  EXPECT_EQ(run({{0x79, 0, 10, -512}, {0x7B, 10, 0, -8}, leave}).value_or(1), 0U);
  EXPECT_EQ(run({{0xBF, 2, 10}, {0x71, 0, 2, 600}, leave}).error(), error::permission_denied);
}

TEST(Bpf, Stops) {
  EXPECT_EQ(run({{0x05, 0, 0, -1}}).error(), error::timed_out);
  EXPECT_EQ(run({{0xB7, 0}, leave}, {}, 2).value_or(1), 0U);
  EXPECT_EQ(run({{0xB7, 0}, leave}, {}, 1).error(), error::timed_out);
  EXPECT_EQ(run({{0x85, 0, 1, 0, -1}, leave}).error(), error::capacity_exceeded); // calls itself without end
  EXPECT_EQ(run({{0x85, 0, 0, 0, 3}, leave}).error(), error::not_found);
}

TEST(Bpf, FindsMistakes) {
  EXPECT_EQ(refused({}), "0: no whole instructions");
  EXPECT_EQ(refused(std::vector<op>(17, leave)), "16: too many instructions");
  EXPECT_EQ(refused({leave}), "0: a register may have no value yet");
  EXPECT_EQ(refused({{0xB7, 0}, leave}), "");
  EXPECT_EQ(refused({{0xB7, 0}}), "0: the program goes on after its end");
  EXPECT_EQ(refused({{0xB7, 11}, leave}), "0: no such register");
  EXPECT_EQ(refused({{0xB7, 10}, leave}), "0: R10 is not to be written");
  EXPECT_EQ(refused({{0xDB, 10, 10, -8, 1}, leave}), "0: R10 is not to be written");
  EXPECT_EQ(refused({{0xB7, 0}, {0x37, 0, 0, 0, 0}, leave}), "1: division by 0");
  EXPECT_EQ(refused({{0xB7, 0}, {0x64, 0, 0, 0, 32}, leave}), "1: a shift by more bits than there are");
  EXPECT_EQ(refused({{0xB7, 0}, {0x67, 0, 0, 0, 32}, leave}), "");
  EXPECT_EQ(refused({{0xB7, 0}, {0x05, 0, 0, 1}, leave}), "1: a jump to nowhere");
  EXPECT_EQ(refused({{0xB7, 0}, {0x05, 0, 0, -3}, leave}), "1: a jump to nowhere");
  EXPECT_EQ(refused({{0x05, 0, 0, 1}, {0x18, 0}, {}, leave}), "0: a jump to nowhere"); // into a constant
  EXPECT_EQ(refused({{0x18, 0}}), "0: half of a 64-bit constant");
  EXPECT_EQ(refused({{0x18, 0}, leave}), "0: half of a 64-bit constant");
  EXPECT_EQ(refused({{0x18, 0, 1}, {}, leave}),
            "0: an instruction for old packet filters, or a constant that stands for a map");
  EXPECT_EQ(refused({{0x7A, 10, 0, 0, 0}, {0xB7, 0}, leave}), "0: memory outside of the stack");
  EXPECT_EQ(refused({{0x7A, 10, 0, -513, 0}, {0xB7, 0}, leave}), "0: memory outside of the stack");
  EXPECT_EQ(refused({{0x8D, 0}, leave}), "0: no such kind of call");
  EXPECT_EQ(refused({{0xEF, 0}, leave}), "0: no such instruction");
  EXPECT_EQ(refused({{0x85, 0, 0, 0, 1}, {0xBF, 0, 1}, leave}), "1: a register may have no value yet"); // R1 is lost
  EXPECT_EQ(refused({{0x85, 0, 1, 0, 9}, leave}), "0: a call to nowhere");
  // One way there sets R3, the other doesn't.
  EXPECT_EQ(refused({{0x15, 1, 0, 1, 0}, {0xB7, 3}, {0xBF, 0, 3}, leave}), "2: a register may have no value yet");
  EXPECT_EQ(refused({{0x15, 1, 0, 2, 0}, {0xB7, 3}, {0x05, 0, 0, 1}, {0xB7, 3}, {0xBF, 0, 3}, leave}), "");
  // A function knows its arguments, but not what else its caller has.
  EXPECT_EQ(refused({{0xB7, 6}, {0x85, 0, 1, 0, 1}, leave, {0xBF, 0, 1}, leave}), "");
  EXPECT_EQ(refused({{0xB7, 6}, {0x85, 0, 1, 0, 1}, leave, {0xBF, 0, 6}, leave}),
            "3: a register may have no value yet");
}

TEST(Bpf, AnswersForPackets) { // lets UDP to port 53 through
  constexpr string_view filter{
      "twAAAAAAAAClAhEAKgAAAHETDAAAAAAAVgMPAAgAAABxEw0AAAAAAFYDDQAAAAAAcRMXAAAAAABWAwsAEQAAAHETJQAAAAAAcREkAAAAAABk"
      "AQAACAAAAEwxAAAAAAAAVgEGADUAAAC/IQAAAAAAAIUAAAAHAAAAvwEAAAAAAAC3AAAAAgAAABUBAQAAAAAAtwAAAAEAAACVAAAAAAAAAA=="};
  reloco::bpf_verifier<32> work;
  const bytes code = decoded(filter);
  const auto p = work.verify(code);
  ASSERT_TRUE(p);
  EXPECT_EQ(p->size(), 20U);
  reloco::bpf_machine<1> machine;
  bytes packet(60);
  std::uint64_t counted = 0;
  auto count = [&counted](std::uint32_t number, const reloco::bpf_arguments &a,
                          const reloco::bpf_memory &) noexcept -> result<std::uint64_t> {
    if (number != 7) {
      return reloco::unexpected(error::not_found);
    }
    counted += a[0];
    return std::uint64_t{1};
  };
  auto verdict = [&](span<const std::byte> of) {
    const array<bpf_region, 1> memory{{bpf_region::read_only(of)}};
    return machine.run(*p, memory, 100, count).value_or(99);
  };
  EXPECT_EQ(verdict(packet), 0U);
  packet.at(12) = std::byte{8};
  packet.at(23) = std::byte{17};
  packet.at(37) = std::byte{53};
  EXPECT_EQ(verdict(packet), 1U);
  EXPECT_EQ(verdict(span<const std::byte>(packet).first(41)), 0U);
  packet.at(37) = std::byte{54};
  EXPECT_EQ(verdict(packet), 0U);
  EXPECT_EQ(counted, 60U);
}

TEST(Bpf, FunctionsGetMemory) {
  const std::vector<op> program{{0x7A, 10, 0, -8, 0x01020304}, // on its stack
                                {0xBF, 1, 10},
                                {0x07, 1, 0, 0, -8},
                                {0xB7, 2, 0, 0, 8},
                                {0x85, 0, 0, 0, 1},
                                {0x79, 0, 10, -8},
                                leave};
  reloco::bpf_verifier<16> work;
  const bytes code = code_of(program);
  const auto p = work.verify(code);
  ASSERT_TRUE(p);
  const auto turn = [](std::uint32_t, const reloco::bpf_arguments &a,
                       const reloco::bpf_memory &m) noexcept -> result<std::uint64_t> {
    EXPECT_FALSE(m.write(a[0], a[1] + 1));
    EXPECT_FALSE(m.write(a[0], std::numeric_limits<std::uint64_t>::max()));
    const auto b = m.write(a[0], a[1]);
    if (!b) {
      return reloco::unexpected(b.error());
    }
    (*b)[7] = (*b)[0];
    return std::uint64_t{0};
  };
  reloco::bpf_machine<1> machine;
  EXPECT_EQ(machine.run(*p, {}, 100, turn).value_or(0), 0x0400000001020304U);
}

/** Sorts, calls itself, divides with and without signs, extends, turns bytes, and uses atomic instructions. */
constexpr string_view everything{
    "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"};
struct row {
  std::uint32_t seed;
  std::uint64_t returned;
  std::uint64_t left; // a sum of what is in the memory after it
};
constexpr array<row, 4> known{{
    {0, 0x130D17DA35E3B78A, 0xC0BC714658813D6D},
    {1, 0xACABD8CEFEF531BF, 0xA11E14B2D75B826F},
    {77, 0x8044B6D4E79701AC, 0x5A14A5FF091CA69F},
    {200, 0x9F201171574C5C5B, 0x6982895CBF11AFE7},
}};
TEST(Bpf, RunsWhatClangMakes) {
  std::vector<reloco::bpf_verifier<512>> work(1);
  std::vector<reloco::bpf_machine<>> machine(1);
  const bytes code = decoded(everything);
  const auto p = work.at(0).verify(code);
  ASSERT_TRUE(p) << p.error().at << ' ' << std::string(p.error().what);
  for (const row &r : known) {
    bytes data(64);
    std::uint32_t x = r.seed;
    for (std::byte &b : data) {
      b = static_cast<std::byte>(r.seed == 0 ? 0 : x >> 16U);
      x = x * 1103515245U + 12345U;
    }
    const array<bpf_region, 1> memory{{bpf_region::writable(data)}};
    const auto v = machine.at(0).run(*p, memory, 100000);
    ASSERT_TRUE(v);
    EXPECT_EQ(*v, r.returned);
    std::uint64_t sum = 0;
    for (const std::byte b : data) {
      sum = sum * 131 + std::to_integer<std::uint64_t>(b);
    }
    EXPECT_EQ(sum, r.left);
  }
}

} // namespace
