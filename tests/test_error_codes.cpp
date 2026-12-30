// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// galois.hpp, reed_solomon.hpp, erasure_code.hpp, secded.hpp and bch.hpp.

#include <gtest/gtest.h>

#include <reloco/bch.hpp>
#include <reloco/erasure_code.hpp>
#include <reloco/galois.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/reed_solomon.hpp>
#include <reloco/secded.hpp>

#include <algorithm>
#include <random>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using bytes = std::vector<std::byte>;

span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

bytes noise(std::mt19937 &random, std::size_t size) {
  bytes out;
  for (std::size_t i = 0; i < size; ++i) {
    out.push_back(static_cast<std::byte>(random()));
  }
  return out;
}
/** @p count different numbers below @p limit. */
std::vector<std::size_t> places(std::mt19937 &random, std::size_t count, std::size_t limit) {
  std::vector<std::size_t> out;
  while (out.size() < count) {
    const std::size_t at = random() % limit;
    if (std::find(out.begin(), out.end(), at) == out.end()) {
      out.push_back(at);
    }
  }
  return out;
}

template <typename Field, typename Other> void check_field() {
  for (unsigned a = 0; a < 256; ++a) {
    const auto x = static_cast<std::uint8_t>(a);
    for (unsigned b = 0; b < 256; ++b) {
      const auto y = static_cast<std::uint8_t>(b);
      ASSERT_EQ(Field::mul(x, y), Other::mul(x, y));
      ASSERT_EQ(Field::mul(x, y), Field::mul(y, x));
      if (b != 0) {
        ASSERT_EQ(Field::mul(Field::div(x, y), y), x);
      }
    }
    ASSERT_EQ(Field::power(a), Other::power(a));
    if (a != 0) {
      ASSERT_EQ(Field::inverse(x), Other::inverse(x));
    }
    bytes block;
    bytes sum;
    for (unsigned b = 0; b < 256; ++b) {
      block.push_back(static_cast<std::byte>(b));
      sum.push_back(static_cast<std::byte>(b ^ Field::mul(x, static_cast<std::uint8_t>(b))));
    }
    bytes out = block;
    Field::mul_add(room(out), x, room(block));
    ASSERT_EQ(out, sum);
  }
}

TEST(GaloisTest, TablesAndBitsAgree) {
  using reloco::gf256;
  using reloco::gf_mode;
  check_field<gf256<>, gf256<0x11D, 2, gf_mode::bitwise>>();
  check_field<gf256<0x187, 2>, gf256<0x187, 2, gf_mode::bitwise>>();
  check_field<gf256<0x11B, 3>, gf256<0x11B, 3, gf_mode::bitwise>>();
  static_assert(gf256<0x11B, 3>::mul(0x57, 0x83) == 0xC1); // the example of FIPS 197
}

template <std::size_t N> reloco::array<std::byte, N> of(const std::uint8_t (&v)[N]) {
  reloco::array<std::byte, N> out{};
  std::size_t i = 0;
  for (const std::uint8_t b : v) {
    out[i] = static_cast<std::byte>(b);
    ++i;
  }
  return out;
}

TEST(ReedSolomonTest, QrCode) { // "HELLO WORLD" in version 1-M, from the QR code tutorial of thonky.com
  const auto data = of({32, 91, 11, 120, 209, 114, 220, 77, 67, 64, 236, 17, 236, 17, 236, 17});
  EXPECT_EQ(reloco::reed_solomon<10>::encode(data.as_span()), of({196, 35, 39, 119, 235, 215, 231, 226, 93, 23}));
}

template <typename Code> void check_reed_solomon(unsigned seed) {
  constexpr std::size_t parity = Code::parity_size;
  std::mt19937 random(seed);
  for (int round = 0; round < 400; ++round) {
    const std::size_t size = random() % (Code::max_data + 1U);
    const bytes data = noise(random, size);
    bytes got = data;
    auto sent = Code::encode(room(got));
    EXPECT_EQ(Code::decode(room(got), sent.as_span()).value_or(99), 0U);

    const std::size_t lost = std::min<std::size_t>(random() % (parity + 1U), size + parity);
    const std::size_t errors = std::min((parity - lost) / 2U, size + parity - lost);
    const auto at = places(random, lost + errors, size + parity);
    const auto good = sent;
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < at.size(); ++i) {
      const std::size_t p = at.at(i);
      const auto flip =
          static_cast<std::byte>(i < lost ? random() % 256U : random() % 255U + 1U); // a lost one may be right
      (p < size ? got.at(p) : sent[p - size]) ^= flip;
      wrong += flip != std::byte{0} ? 1U : 0U;
    }
    const auto fixed = Code::decode(room(got), sent.as_span(), span<const std::size_t>(at).first(lost));
    ASSERT_TRUE(fixed) << size << ' ' << lost << ' ' << errors;
    EXPECT_EQ(*fixed, wrong);
    ASSERT_EQ(got, data);
    ASSERT_EQ(sent, good);
  }
}

TEST(ReedSolomonTest, RepairsWhatItCan) {
  check_reed_solomon<reloco::reed_solomon<1>>(1);
  check_reed_solomon<reloco::reed_solomon<2>>(2);
  check_reed_solomon<reloco::reed_solomon<16>>(3);
  check_reed_solomon<reloco::reed_solomon<7>>(4);
  check_reed_solomon<reloco::reed_solomon<32, reloco::gf256<0x187, 173>, 112>>(5); // CCSDS
  check_reed_solomon<reloco::reed_solomon<8, reloco::gf256<0x11B, 3, reloco::gf_mode::bitwise>, 1>>(6);
  check_reed_solomon<reloco::reed_solomon<100>>(7);
}

TEST(ReedSolomonTest, NoticesTooManyErrors) {
  using code = reloco::reed_solomon<8>;
  std::mt19937 random(9);
  int unnoticed = 0;
  for (int round = 0; round < 2000; ++round) {
    bytes data = noise(random, 100);
    auto parity = code::encode(room(data));
    const std::size_t errors = 5 + random() % 20U;
    for (const std::size_t p : places(random, errors, 100)) {
      data.at(p) ^= static_cast<std::byte>(random() % 255U + 1U);
    }
    const bytes before = data;
    if (const auto r = code::decode(room(data), parity.as_span()); r) {
      ++unnoticed; // it is then another word of the code
      EXPECT_EQ(parity, code::encode(room(data)));
    } else {
      EXPECT_EQ(r.error(), error::bad_message);
      EXPECT_EQ(data, before);
    }
  }
  EXPECT_LT(unnoticed, 40); // 1 in 4! at most, and less for shortened words
}

TEST(ErasureCodeTest, RebuildsAnyLoss) {
  std::mt19937 random(4);
  for (std::size_t data_count = 1; data_count <= 6; ++data_count) {
    for (std::size_t parity = 0; parity <= 4; ++parity) {
      const std::size_t count = data_count + parity;
      std::vector<bytes> memory;
      for (std::size_t i = 0; i < count; ++i) {
        memory.push_back(noise(random, 50));
      }
      std::vector<span<std::byte>> blocks;
      for (bytes &b : memory) {
        blocks.push_back(room(b));
      }
      const span<const span<std::byte>> all(blocks.data(), blocks.size());
      reloco::erasure_encode(all, data_count);
      std::vector<bytes> good;
      for (const auto &b : blocks) {
        good.push_back(bytes(b.begin(), b.end()));
      }
      for (unsigned mask = 0; mask < 1U << count; ++mask) {
        std::vector<std::size_t> lost;
        for (std::size_t i = 0; i < count; ++i) {
          if ((mask >> i & 1U) != 0) {
            lost.push_back(i);
            all[i].fill(std::byte{0xEE});
          }
        }
        reloco::erasure_workspace<4> work;
        const auto r =
            reloco::erasure_rebuild(all, data_count, span<const std::size_t>(lost.data(), lost.size()), work);
        ASSERT_EQ(static_cast<bool>(r), lost.size() <= parity);
        for (std::size_t i = 0; i < count; ++i) {
          if (r) {
            ASSERT_TRUE(std::equal(all[i].begin(), all[i].end(), good.at(i).begin(), good.at(i).end())) << mask;
          }
          blocks.at(i).copy_from(room(good.at(i)));
        }
      }
    }
  }
}

TEST(ErasureCodeTest, AllBlocksThereCanBe) {
  std::mt19937 random(5);
  std::vector<bytes> memory;
  std::vector<span<std::byte>> blocks;
  for (int i = 0; i < 256; ++i) {
    memory.push_back(noise(random, 8));
  }
  for (bytes &b : memory) {
    blocks.push_back(room(b));
  }
  const span<const span<std::byte>> all(blocks.data(), blocks.size());
  reloco::erasure_encode(all, 240);
  std::vector<bytes> good;
  for (const auto &b : blocks) {
    good.push_back(bytes(b.begin(), b.end()));
  }
  const auto lost = places(random, 16, 256);
  for (const std::size_t i : lost) {
    blocks.at(i).fill(std::byte{0});
  }
  const span<const std::size_t> which(lost.data(), lost.size());
  reloco::erasure_workspace<2> small;
  EXPECT_EQ(reloco::erasure_rebuild(all, 240, which, small).error(), error::capacity_exceeded);
  reloco::erasure_workspace<16> work;
  ASSERT_TRUE(reloco::erasure_rebuild(all, 240, which, work));
  for (std::size_t i = 0; i < 256; ++i) {
    EXPECT_TRUE(std::equal(blocks.at(i).begin(), blocks.at(i).end(), good.at(i).begin(), good.at(i).end()));
  }

  bytes change = noise(random, 8); // of block 7
  for (std::size_t k = 0; k < 8; ++k) {
    all[7][k] ^= change.at(k);
  }
  for (std::size_t p = 0; p < 16; ++p) {
    reloco::erasure_update(all[240 + p], p, 7, room(change));
  }
  const bytes updated(all[255].begin(), all[255].end());
  reloco::erasure_encode(all, 240);
  EXPECT_TRUE(std::equal(all[255].begin(), all[255].end(), updated.begin(), updated.end()));
}

template <typename Word> void check_secded() {
  constexpr unsigned bits = std::numeric_limits<Word>::digits;
  constexpr unsigned total = bits + reloco::detail::secded_layout<Word>::checks + 1U;
  std::mt19937_64 random(1);
  for (int round = 0; round < 20; ++round) {
    const auto word = static_cast<Word>(random());
    const std::uint8_t check = reloco::secded_encode(word);
    const auto flipped = [&](unsigned a, unsigned b) {
      Word w = word;
      std::uint8_t c = check;
      for (const unsigned at : {a, b}) {
        if (at < bits) {
          w = static_cast<Word>(w ^ static_cast<Word>(Word{1} << at));
        } else if (at < total) {
          c = static_cast<std::uint8_t>(c ^ 1U << (at - bits));
        }
      }
      const Word before = w;
      const auto state = reloco::secded_decode(w, c);
      if (state == reloco::secded_state::damaged) {
        EXPECT_EQ(w, before);
      } else {
        EXPECT_EQ(w, word);
        EXPECT_EQ(c, check);
      }
      return state;
    };
    EXPECT_EQ(flipped(total, total), reloco::secded_state::good);
    for (unsigned a = 0; a < total; ++a) {
      EXPECT_EQ(flipped(a, total), reloco::secded_state::corrected);
      for (unsigned b = 0; b < a; ++b) {
        EXPECT_EQ(flipped(a, b), reloco::secded_state::damaged);
      }
    }
  }
}

TEST(SecdedTest, OneBitAndTwo) {
  check_secded<std::uint8_t>();
  check_secded<std::uint16_t>();
  check_secded<std::uint32_t>();
  check_secded<std::uint64_t>();
}

// Generators from the literature: BCH(15,7), BCH(15,5) as in the format of a QR code, BCH(31,21) as in POCSAG.
constexpr auto generator_4_2 = reloco::detail::make_bch_generator<4, 2>();
static_assert(generator_4_2.bits[0] == 0x1D1);
constexpr auto generator_4_3 = reloco::detail::make_bch_generator<4, 3>();
static_assert(generator_4_3.bits[0] == 0x537);
constexpr auto generator_5_2 = reloco::detail::make_bch_generator<5, 2>();
static_assert(generator_5_2.bits[0] == 0x769);
static_assert(reloco::bch<13, 8>::parity_bits == 104 && reloco::bch<14, 24>::parity_bits == 336);
static_assert(reloco::bch<13, 8>::max_data == 1010);

template <typename Code> void check_bch(unsigned seed, int rounds) {
  std::mt19937 random(seed);
  for (int round = 0; round < rounds; ++round) {
    const std::size_t size = round == 0 ? Code::max_data : random() % (Code::max_data + 1U);
    const bytes data = noise(random, size);
    reloco::array<std::byte, Code::parity_size> parity{};
    bytes got = data;
    Code::encode(room(got), parity.as_span());
    const auto good = parity;
    const std::size_t total = size * 8U + Code::parity_bits;
    const std::size_t errors = std::min<std::size_t>(random() % (Code::correctable + 1U), total);
    for (const std::size_t at : places(random, errors, total)) {
      (at / 8U < size ? got.at(at / 8U) : parity[at / 8U - size]) ^= std::byte{0x80} >> (at % 8U);
    }
    const auto fixed = Code::decode(room(got), parity.as_span());
    ASSERT_TRUE(fixed) << size << ' ' << errors;
    EXPECT_EQ(*fixed, errors);
    ASSERT_EQ(got, data);
    ASSERT_EQ(parity, good);
  }
}

TEST(BchTest, RepairsWhatItCan) {
  check_bch<reloco::bch<4, 1>>(1, 300);
  check_bch<reloco::bch<5, 3>>(2, 300);
  check_bch<reloco::bch<8, 5>>(3, 300);
  check_bch<reloco::bch<13, 8>>(4, 60);
  check_bch<reloco::bch<14, 24>>(5, 20);
}

TEST(BchTest, NoticesTooManyErrors) {
  using code = reloco::bch<13, 4>;
  std::mt19937 random(9);
  int unnoticed = 0;
  for (int round = 0; round < 300; ++round) {
    bytes data = noise(random, 512);
    reloco::array<std::byte, code::parity_size> parity{};
    code::encode(room(data), parity.as_span());
    const std::size_t errors = 5 + random() % 9U;
    for (const std::size_t at : places(random, errors, 4096)) {
      data.at(at / 8U) ^= std::byte{0x80} >> (at % 8U);
    }
    const bytes before = data;
    if (code::decode(room(data), parity.as_span())) {
      ++unnoticed;
    } else {
      EXPECT_EQ(data, before);
    }
  }
  EXPECT_LT(unnoticed, 15);
}

} // namespace
