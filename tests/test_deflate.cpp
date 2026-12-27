// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// deflate.hpp, read back by inflate.hpp. tests/test_codec_interop.cpp reads it with zlib.

#include <gtest/gtest.h>

#include <reloco/deflate.hpp>
#include <reloco/inflate.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/string_view.hpp>

#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using reloco::deflate_level;
using reloco::error;
using reloco::result;
using reloco::span;

span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }

/** The value of @p r, which has one. */
template <typename T> T get(result<T> r) {
  EXPECT_TRUE(r);
  return std::move(*r);
}
std::vector<std::byte> bytes(const std::string &s) {
  const auto b = reloco::string_view(s).as_bytes();
  return {b.begin(), b.end()};
}

std::vector<std::vector<std::byte>> samples() {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    std::mt19937 random(7);
    std::vector<std::vector<std::byte>> all;
    all.push_back({});
    all.push_back(bytes("a"));
    all.push_back(bytes("abcabcabcabcabcabcabcabcabcabcabcabcabcabc"));
    all.push_back(std::vector<std::byte>(300'000, std::byte{0}));
    std::string text;
    while (text.size() < 200'000) {
      text += "line " + std::to_string(random() % 1000) + ": the quick brown fox " + std::to_string(text.size()) + "\n";
    }
    all.push_back(bytes(text));
    std::vector<std::byte> noise(150'000);
    for (std::byte &b : noise) {
      b = static_cast<std::byte>(random());
    }
    all.push_back(noise);
    std::vector<std::byte> mixed = noise; // repetitions at every distance, the largest included
    for (std::size_t i = 40'000; i < mixed.size(); ++i) {
      mixed[i] =
          random() % 50 == 0 ? static_cast<std::byte>(random()) : mixed[i - 32'768 + (i / 9'000) * 2'000 % 32'000];
    }
    all.push_back(mixed);
    std::vector<std::byte> skewed; // Fibonacci frequencies: the longest codes there can be
    std::size_t a = 1;
    std::size_t b = 1;
    for (unsigned s = 0; s < 22; ++s) {
      skewed.insert(skewed.end(), a, static_cast<std::byte>(s * 11));
      b += a;
      std::swap(a, b);
    }
    std::shuffle(skewed.begin(), skewed.end(), random);
    all.push_back(skewed);
    for (std::size_t n = 2; n < 40; ++n) {
      std::vector<std::byte> few(n * n);
      for (std::byte &v : few) {
        v = static_cast<std::byte>(random() % n);
      }
      all.push_back(few);
    }
    return all;
  }
}

template <unsigned Bits> void round_trips() {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto work = std::make_unique<reloco::basic_deflate_workspace<Bits>>();
    const auto back_work = std::make_unique<reloco::inflate_workspace>();
    for (const auto &data : samples()) {
      for (const auto level : {deflate_level::fastest, deflate_level::balanced, deflate_level::smallest}) {
        std::vector<std::byte> out(reloco::deflate_bound(data.size()));
        std::vector<std::byte> back(data.size());
        const auto n = reloco::deflate(view(data), room(out), *work, level);
        ASSERT_TRUE(n);
        const auto r = reloco::inflate(view(out).first(*n), room(back), *back_work);
        ASSERT_TRUE(r) << data.size();
        EXPECT_EQ(r->consumed, *n);
        EXPECT_EQ(r->produced, data.size());
        EXPECT_TRUE(back == data);
        if (*n != 0) { // a byte less is too little, and nothing is written behind it
          std::vector<std::byte> tight(*n, std::byte{0x5A});
          EXPECT_EQ(reloco::deflate(view(data), room(tight).first(*n - 1), *work, level).error(),
                    error::capacity_exceeded);
          EXPECT_EQ(tight.back(), std::byte{0x5A});
          EXPECT_TRUE(reloco::deflate(view(data), room(tight), *work, level));
        }
      }
    }
  }
}

TEST(DeflateTest, LargestWindow) { round_trips<15>(); }
TEST(DeflateTest, MiddleWindow) { round_trips<12>(); }
TEST(DeflateTest, SmallestWindow) { round_trips<9>(); }

TEST(DeflateTest, Containers) {
  RELOCO_UNSAFE("test code: raw pointers, C functions and unchecked accessors are used on live objects the test made, "
                "within their bounds") {
    const auto work = std::make_unique<reloco::deflate_workspace>();
    const auto back_work = std::make_unique<reloco::inflate_workspace>();
    for (const auto &data : samples()) {
      std::vector<std::byte> out(reloco::deflate_bound(data.size()));
      std::vector<std::byte> back(data.size());
      const auto z = reloco::zlib_compress(view(data), room(out), *work);
      ASSERT_TRUE(z);
      EXPECT_TRUE(reloco::zlib_decompress(view(out).first(*z), room(back), *back_work));
      EXPECT_TRUE(back == data);
      const auto g = reloco::gzip_compress(view(data), room(out), *work);
      ASSERT_TRUE(g);
      EXPECT_EQ(get(reloco::gzip_uncompressed_size(view(out).first(*g))), data.size());
      EXPECT_TRUE(reloco::gzip_decompress(view(out).first(*g), room(back), *back_work));
      EXPECT_TRUE(back == data);
    }
    std::vector<std::byte> tiny(17);
    EXPECT_EQ(reloco::gzip_compress({}, room(tiny), *work).error(), error::capacity_exceeded);
  }
}

} // namespace
