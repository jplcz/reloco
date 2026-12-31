// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// zstd_compress.hpp, with the decoder of zstd.hpp. `zstd -d` has read the same output while this was written.

#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/zstd.hpp>
#include <reloco/zstd_compress.hpp>

#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

namespace {

using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::zstd_level;
using bytes = std::vector<std::byte>;

constexpr reloco::array<zstd_level, 3> levels{{zstd_level::fastest, zstd_level::balanced, zstd_level::smallest}};

/** @brief Numbers that are the same each time. */
struct numbers {
  std::uint32_t state{1};
  std::size_t below(std::size_t n) noexcept {
    state ^= state << 13U;
    state ^= state >> 17U;
    state ^= state << 5U;
    return static_cast<std::size_t>(state) % n;
  }
};

/** @brief Something like text: words, some more often than others. */
bytes words(std::size_t size) {
  constexpr reloco::array<string_view, 8> list{
      {"device ", "the ", "a ", "interrupt\n", "0x40001000 ", "of ", "is ", "not enabled, "}};
  numbers random;
  bytes out;
  while (out.size() < size) {
    const std::size_t most = random.below(8) + 1;
    const std::size_t which = random.below(most);
    for (const std::byte b : list[which].as_bytes()) {
      out.push_back(b);
    }
  }
  out.resize(size);
  return out;
}
bytes noise(std::size_t size, std::size_t values) {
  numbers random;
  bytes out;
  for (std::size_t i = 0; i < size; ++i) {
    out.push_back(static_cast<std::byte>(random.below(values)));
  }
  return out;
}
bytes copy_of(span<const std::byte> in) {
  bytes out;
  for (const std::byte b : in) {
    out.push_back(b);
  }
  return out;
}
bytes joined(const bytes &a, const bytes &b) {
  bytes out(a);
  for (const std::byte v : b) {
    out.push_back(v);
  }
  return out;
}

/** @brief Compresses, checks that the same comes back, and gives the size. */
template <unsigned WindowBits> std::size_t there_and_back(const bytes &in, zstd_level level) {
  std::vector<reloco::basic_zstd_workspace<WindowBits>> work(1); // too large for the stack
  std::vector<reloco::zstd_decoder> decoder(1);
  bytes out(reloco::zstd_bound(in.size()));
  const auto n = zstd_compress(in, out, work.at(0), level);
  EXPECT_TRUE(n);
  if (!n) {
    return 0;
  }
  const auto frame = span<const std::byte>(out).first(*n);
  const auto info = reloco::zstd_read_header(frame);
  EXPECT_TRUE(info && info->has_value());
  if (info && info->has_value()) {
    EXPECT_EQ((*info)->content_size.value_or(1), in.size());
    EXPECT_LE((*info)->window, std::size_t{1} << WindowBits);
    EXPECT_TRUE((*info)->checksum);
  }
  bytes back(in.size());
  const auto r = decoder.at(0).decompress(frame, back);
  EXPECT_TRUE(r && r->consumed == *n && r->produced == in.size());
  EXPECT_TRUE(back == in);
  return *n;
}

TEST(ZstdCompress, ThereAndBack) {
  for (const zstd_level level : levels) {
    for (const std::size_t size : {0U,   1U,   2U,   3U,    4U,    8U,    9U,    31U,    32U,    33U,
                                   255U, 256U, 257U, 1023U, 1024U, 1025U, 5000U, 65791U, 65792U, 300000U}) {
      const std::size_t n = there_and_back<12>(words(size), level);
      EXPECT_LE(n, size + 13) << size;
      EXPECT_EQ(there_and_back<16>(noise(size, 256), level) <= reloco::zstd_bound(size), true) << size;
      there_and_back<10>(noise(size, 7), level);
    }
  }
}

TEST(ZstdCompress, Kinds) {
  for (const zstd_level level : levels) {
    // One byte again and again: a few bytes for each block of 64 KiB.
    EXPECT_LE(there_and_back<16>(bytes(1000000), level), 90U);
    // Literals without repetitions: 3 bits and a little.
    const std::size_t few = there_and_back<16>(noise(200000, 8), level);
    EXPECT_GE(few, 75000U);
    EXPECT_LE(few, 79000U);
    // Values above 128, whose code can only be told in one way.
    bytes high = noise(50000, 60);
    for (std::byte &b : high) {
      b |= std::byte{0xC0};
    }
    EXPECT_LE(there_and_back<16>(high, level), 39000U);
    // What cannot be compressed, between what can: the code of a block that was thrown away must not be used again.
    bytes mixed;
    for (std::size_t i = 0; i < 6; ++i) {
      mixed = joined(joined(mixed, words(5000)), noise(9000, 256));
    }
    EXPECT_LE(there_and_back<12>(mixed, level), 6U * 9000U + 9000U);
    EXPECT_LE(there_and_back<17>(mixed, level), 6U * 9000U + 3000U);
    // Repetitions longer than a block, and from far away.
    const bytes far = noise(100000, 256);
    EXPECT_LE(there_and_back<17>(joined(far, joined(far, far)), level), 100300U);
    EXPECT_GE(there_and_back<16>(joined(far, joined(far, far)), level), 300000U); // beyond the window
    // Two and three bytes in turns.
    bytes turns;
    for (std::size_t i = 0; i < 100000; ++i) {
      turns.push_back(static_cast<std::byte>(i % 3));
    }
    EXPECT_LE(there_and_back<16>(turns, level), 60U);
  }
}

TEST(ZstdCompress, LevelsAndWindows) {
  const bytes text = words(400000);
  const std::size_t fast = there_and_back<16>(text, zstd_level::fastest);
  const std::size_t normal = there_and_back<16>(text, zstd_level::balanced);
  const std::size_t small = there_and_back<16>(text, zstd_level::smallest);
  EXPECT_LT(normal, fast);
  EXPECT_LE(small, normal + normal / 100);
  EXPECT_LT(normal, text.size() / 4);
  EXPECT_LT(there_and_back<17>(text, zstd_level::balanced), there_and_back<11>(text, zstd_level::balanced));
}

TEST(ZstdCompress, SaysWhatDoesNotFit) {
  std::vector<reloco::basic_zstd_workspace<11>> work(1);
  for (const bytes &in : {words(6000), noise(3000, 256), bytes(5000), bytes()}) {
    bytes out(reloco::zstd_bound(in.size()));
    const auto n = zstd_compress(in, out, work.at(0));
    ASSERT_TRUE(n);
    for (std::size_t size = 0; size < *n; ++size) {
      bytes less(size);
      const auto r = zstd_compress(in, less, work.at(0));
      // It may have to write a block in another way, so it can fit into less than it took.
      if (!r) {
        EXPECT_EQ(r.error(), error::capacity_exceeded);
      } else {
        EXPECT_LE(*r, size);
      }
    }
    bytes exact(*n);
    EXPECT_TRUE(zstd_compress(in, exact, work.at(0))); // and never needs more
  }
}

TEST(ZstdCompress, PiecesWithAWindow) {
  // Two frames in a row, which a decoder with a small window reads step by step.
  std::vector<reloco::basic_zstd_workspace<12>> work(1);
  const bytes first = words(50000);
  const bytes second = noise(20000, 30);
  bytes out(reloco::zstd_bound(first.size()) + reloco::zstd_bound(second.size()));
  const auto a = zstd_compress(first, out, work.at(0));
  ASSERT_TRUE(a);
  const auto b = zstd_compress(second, span<std::byte>(out).subspan(*a), work.at(0));
  ASSERT_TRUE(b);
  span<const std::byte> in = span<const std::byte>(out).first(reloco::checked_add(*a, *b).value());
  const auto info = reloco::zstd_read_header(in);
  ASSERT_TRUE(info && info->has_value());
  EXPECT_EQ((*info)->window, 4096U);
  std::vector<reloco::zstd_decoder> decoder(1);
  bytes window(reloco::zstd_window_size(**info));
  EXPECT_EQ(window.size(), 8192U);
  bytes back;
  decoder.at(0).begin();
  while (!in.empty()) {
    const auto step = decoder.at(0).next(in, window);
    ASSERT_TRUE(step);
    ASSERT_NE(step->consumed, 0U);
    for (const std::byte v : step->output) {
      back.push_back(v);
    }
    in = in.subspan(step->consumed);
  }
  EXPECT_TRUE(back == joined(first, second));
}

void add(bytes &out, string_view s) {
  for (const std::byte b : s.as_bytes()) {
    out.push_back(b);
  }
}
void add_digits(bytes &out, numbers &random, std::size_t digits) {
  for (std::size_t i = 0; i < digits; ++i) {
    add(out, string_view("0123456789").substr(random.below(10), 1));
  }
}
/** @brief What a device reports, a little different each time. */
bytes report(numbers &random) {
  constexpr reloco::array<string_view, 4> names{{"boiler", "pump", "gateway", "roof sensor"}};
  bytes out;
  add(out, "{\"device\":\"");
  add(out, names[random.below(4)]);
  add(out, "\",\"time\":17");
  add_digits(out, random, 8);
  add(out, random.below(3) == 0 ? ",\"state\":\"no answer\"" : ",\"state\":\"ok\"");
  add(out, ",\"temperature\":");
  add_digits(out, random, 3);
  add(out, "}");
  return out;
}

/** @brief Compresses with a dictionary, checks that the same comes back, and gives the size. */
template <unsigned WindowBits, unsigned ContentBits>
std::size_t with_dictionary(const bytes &in, const bytes &dictionary, const reloco::zstd_options &options) {
  std::vector<reloco::basic_zstd_workspace<WindowBits>> work(1);
  std::vector<reloco::basic_zstd_dictionary<ContentBits>> prepared(1);
  std::vector<reloco::zstd_decoder> decoder(1);
  EXPECT_TRUE(prepared.at(0).load(dictionary));
  bytes out(reloco::zstd_bound(in.size()));
  const auto n = zstd_compress(in, out, work.at(0), prepared.at(0), options);
  EXPECT_TRUE(n);
  if (!n) {
    return 0;
  }
  const auto frame = span<const std::byte>(out).first(*n);
  const auto info = reloco::zstd_read_header(frame);
  EXPECT_TRUE(info && info->has_value() && (*info)->checksum == options.checksum);
  if (info && info->has_value()) {
    EXPECT_EQ((*info)->dictionary, options.id ? prepared.at(0).id().value_or(0) : 0U);
  }
  bytes back(in.size());
  const auto r = decoder.at(0).decompress(frame, back, dictionary);
  EXPECT_TRUE(r && r->consumed == *n && r->produced == in.size());
  EXPECT_TRUE(back == in);
  bytes exact(*n);
  EXPECT_TRUE(zstd_compress(in, exact, work.at(0), prepared.at(0), options)); // it needs no more than that
  return *n;
}

TEST(ZstdCompress, DictionaryOfBytes) {
  numbers random;
  bytes dictionary;
  for (int i = 0; i < 20; ++i) {
    dictionary = joined(dictionary, report(random));
  }
  std::size_t plain = 0;
  std::size_t with = 0;
  for (int i = 0; i < 40; ++i) {
    const bytes in = report(random);
    plain += there_and_back<12>(in, zstd_level::balanced);
    with += with_dictionary<12, 12>(in, dictionary, {zstd_level::balanced, false});
    for (const zstd_level level : levels) {
      (void)with_dictionary<10, 8>(in, dictionary, {level}); // only the end of the dictionary is used
    }
  }
  EXPECT_LT(with, plain / 2);
  // All of the dictionary and more, its very end, and something that goes on after it.
  const zstd_level best = zstd_level::smallest;
  EXPECT_LT((with_dictionary<12, 12>(dictionary, dictionary, {best})), 40U);
  EXPECT_LT((with_dictionary<12, 12>(joined(dictionary, dictionary), dictionary, {best})), 40U);
  const bytes tail = copy_of(span<const std::byte>(dictionary).last(9));
  bytes repeated;
  for (int i = 0; i < 30; ++i) {
    repeated = joined(repeated, tail);
  }
  EXPECT_LT((with_dictionary<12, 12>(repeated, dictionary, {best})), 30U);
  // More than the window: from there on the dictionary is out of reach.
  bytes large = words(3000);
  for (int i = 0; i < 60; ++i) {
    large = joined(large, report(random));
  }
  (void)with_dictionary<10, 12>(large, dictionary, {best});
  for (const bytes &in : {bytes(), bytes(1), bytes(500), noise(700, 256)}) {
    (void)with_dictionary<10, 12>(in, dictionary, {});
    (void)with_dictionary<10, 12>(in, bytes(), {});
    (void)with_dictionary<10, 12>(in, bytes(3), {});
  }
}

void add_number(bytes &out, std::uint32_t v) {
  for (unsigned i = 0; i < 4; ++i) {
    out.push_back(static_cast<std::byte>(v >> (8U * i) & 0xFFU));
  }
}
/** @brief An FSE code of 32 symbols with one state each. */
void add_equal_code(bytes &out) {
  // First the logarithm less 5, then 2 for each share of 1, with fewer bits when less is left.
  std::uint64_t bits = 0;
  unsigned count = 4;
  std::int32_t left = 33;
  std::int32_t threshold = 32;
  unsigned width = 6;
  while (left > 1) {
    const std::int32_t most = 2 * threshold - 1 - left;
    const std::int32_t v = 2 >= threshold ? 2 + most : 2;
    bits |= static_cast<std::uint64_t>(v) << count;
    count += width - (v < most ? 1U : 0U);
    --left;
    while (left < threshold) {
      --width;
      threshold >>= 1U;
    }
    for (; count >= 8; count -= 8) {
      out.push_back(static_cast<std::byte>(bits & 0xFFU));
      bits >>= 8U;
    }
  }
  if (count != 0) {
    out.push_back(static_cast<std::byte>(bits & 0xFFU));
  }
}
/** @brief A dictionary with codes in which all is equally likely, for the bytes below 128, and @p content. */
bytes with_codes(const bytes &content, std::uint32_t id) {
  bytes out;
  add_number(out, 0xEC30A437U);
  add_number(out, id);
  out.push_back(std::byte{127 + 127}); // so many weights are told, and the last one follows
  for (int i = 0; i < 64; ++i) {
    out.push_back(i == 63 ? std::byte{0x10} : std::byte{0x11});
  }
  add_equal_code(out);
  add_equal_code(out);
  add_equal_code(out);
  for (const std::uint32_t last : {1U, 4U, 8U}) {
    add_number(out, last);
  }
  return joined(out, content);
}

TEST(ZstdCompress, DictionaryWithCodes) {
  numbers random;
  bytes content;
  for (int i = 0; i < 10; ++i) {
    content = joined(content, report(random));
  }
  for (const std::uint32_t id : {1U, 255U, 256U, 65536U, 0xFFFFFFFFU}) {
    const bytes dictionary = with_codes(content, id);
    EXPECT_EQ(reloco::zstd_dictionary_id(dictionary).value_or(0), id);
    for (int i = 0; i < 10; ++i) {
      const bytes in = i == 9 ? words(5000) : report(random);
      for (const zstd_level level : levels) {
        const std::size_t told = with_dictionary<11, 12>(in, dictionary, {level, false, true});
        const std::size_t silent = with_dictionary<11, 12>(in, dictionary, {level, false, false});
        EXPECT_EQ(told - silent, id < 256 ? 1U : id < 65536 ? 2U : 4U);
      }
    }
  }
  // Letters that come only once: too few for a code of their own, but the dictionary has one.
  bytes letters;
  for (unsigned i = 0; i < 88; ++i) {
    letters.push_back(static_cast<std::byte>(40U + i));
  }
  EXPECT_LT((with_dictionary<11, 12>(letters, with_codes(content, 3), {zstd_level::balanced, false})),
            (with_dictionary<11, 12>(letters, content, {zstd_level::balanced, false})));

  std::vector<reloco::basic_zstd_dictionary<12>> prepared(1);
  const bytes good = with_codes(content, 9);
  ASSERT_TRUE(prepared.at(0).load(good));
  for (const std::size_t size : {8U, 9U, 60U, 75U, 100U, 130U}) {
    const bytes part = copy_of(span<const std::byte>(good).first(size));
    EXPECT_EQ(prepared.at(0).load(part).error(), error::bad_message) << size;
    EXPECT_FALSE(prepared.at(0).id().has_value());
  }
}

} // namespace
