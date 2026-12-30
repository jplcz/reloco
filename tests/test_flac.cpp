// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flac.hpp. The samples were made for these tests, and what is in them compared with what went in.

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/crc.hpp>
#include <reloco/error.hpp>
#include <reloco/flac.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::flac_info;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;
using numbers = std::vector<std::int32_t>;

struct RELOCO_POINTER sample {
  string_view name;
  std::uint32_t rate;
  std::uint32_t channels;
  std::uint32_t bits;
  std::uint64_t frames;
  std::uint32_t crc; // of the samples in 32 bits
  string_view file;  // in base64
};
constexpr array<sample, 8> samples{{
    {"left and side", 44100, 2, 16, 150, 0xE9959BFA,
     "ZkxhQ4AAACIAQABAAABwAADuCsRC8AAAAJY+Tt1888qFbkFlEYacRm+M//hpiAA/q04AQBu0MqRBG0pbSaJCUzmB5iXgzr/tIEDHj/H6fNSBVA"
     "ErHCVJb2FR3MmTW2Do2fFeqURKKXE2WZi/Jc2auR0v9SdkmxQs4b0CXEfs2p9PwqmiiqBXYhhuLJCegp8QUHc3V44sMkit1O4hpRcHQYC4NM9R"
     "v+EoErgZRRNhCyJE+BzFOHZSSZlwHxduAavpcBUDLPy9UAMa8gJMiZQo+hvPsqm4Qw/wVHCMK5iM3UaSsMIE215U5RFSVpB5AyqkoYUplGTSIB"
     "kNETH330HrCp5dDSVxXOR7tozQLZpRrdLDFfPVzKCbkv/4aYgBP75OJDEmxyWtJDcmYSp9MtA/zeYpm7m8E1AU2HH++SETPyuBJ65sCva1uvgA"
     "ks0A9M5pUMWO7JGG6smEKr3mg6QcmZMsLrteTcq0+YuNyjHUhEwUesSYNBsy+BKservafKdxIXwMm7TSq3FCExCBzcoekneAK+Nn++//NQBFwB"
     "+gLaBNvzEj7vjN1yKQAkGFgOp4DcAJmgnQ23Q0lfCMPIgIv0hflvfMkbzi7Eu1rbwZEVuuZ1RPxHHZLiUnOrjAp8nckJXrmV4ozS46MEXs0Gph"
     "H6czrjaXrs0Z07SMhoIOoXvPyrBp2v/4aYgCFVdMCAwVQiZ7O35NN1wZYC/mK+WhCEiUWmbS4WM/SgCnBMHLV2hXgTTUvOZCfviOzlp0jyD64K"
     "QLlEbhJEPSp1GeU5ikuqMxjO7sIG8AoJUc6FTFAvV3msjkI3iYGM2ttY9bV1KUxUrAyOc="},
    {"side and right, 24 bits", 48000, 2, 24, 100, 0xEEBC934D,
     "ZkxhQ4AAACIAZABkAAITAAITC7gDcAAAAGRNliKpfFHj2Zn5BrZYEOhA//hqnABjC0b1Yxh+CWoBGUUhrdHuYowrxiHXgMOhIdAk1wLQwHDq+O"
     "ajVFI9iVNTzsn4pgNG+ykp0+BjP3v1ICNhHx0YCuUKLStz8JaLliGP+i0ipVEmNUmQt0qvkGmoKX/4ji7FP+t2Yi4VPppL9IkVTJj6jneC6jpO"
     "pKv55Ntg9ncSo0+DQJabezkvd/e9AgSPPc4b5R+Z7gdkXKHQ21Yc495VHbz9hdKC+VXZEXs5Gdx0RR7Ui1abXiJ70taqfMvVui8Z0ufkY1sxJ3"
     "0bUUVMye8h7ohPOuYafJBFMsryZGQBj8v5XIrXLipQR8ddk5FL0owlIH16tEtdlqXdj7tstTDOsGVRJI/O4iqBwmCt0ikQCNlKLdlAByEe6+Dw"
     "YDDa7m8xDH+C/P2hiAgdeYD8YIRz10/jB8jcHPZSl+0wRVEkn2wdNIkmvYsJCy9mMTt3IZzdEBWKszFb9SyAYCQAx7589Kue6LU381+CqCQQYn"
     "p9LlTJO/X3+8C+wXvD+wymqyFR0HUGMlCIZJmqfxuBZst3Ebaan2d0CcsIYZXjsh1YHuB0N0hM1+p+xktZZhWwRQXbo8m35cTDO+tttGTxIYJf"
     "5u6SaWZpG/x5ETwuOfZsmsHSNdHBYAnUed5pNGTxRLR4CygSjbpQJEtVcO6lp2pFqUbRBl0EZhqCfAIIdH8U9jU3QvqFe0TfUHJ14CKe"},
    {"mid and side, fixed", 48000, 2, 16, 120, 0xDFB14F5D,
     "ZkxhQ4AAACIAeAB4AAFkAAFkC7gC8AAAAHjhCgFokTBsES+GlET2Cmz1//hqqAB3LRYHExMrG8QCcAf+Q8X4pD8FsN9r02Pl1XsdYYVEjQ8qPi"
     "snFxKaCX7F2+7Cf1pxWiZqGTK2Vsbk39zHnjoi3rkEuP3ec78dvWD6UNJvP8IeZBFp2QmWMhnbZY/bv7xT0XCEkDXn7NKj80U2sVOKmwIm4t7b"
     "I8QkLB6teKjanS8h4zBMTEkwyo+cXz1r3+qgBNhcylHoaa8eTiWze+jfZiJkTYBHHxteejb4t8fj9ywGHQaqyuS1f6Ta7cGKRQrJdyITw4clYr"
     "WIYF+9wpmSqL6SORffGDmt606VC2cLlq5Z8v9OOfiVLudpilejEKoasCK0IvWI8fPpwPPhKvpVduSO4V5YAm3csDvzb1oBH9EeOZ46DPjMrJRC"
     "yM6tGKoAnE0gXIUdQAi7djcavNJ0M3urXANM/xZBO1Qlfv1N/0cj/nrbDYP5HifVJ3pC9009/96ExCTtBrBRYMWAjZE="},
    {"mid and side, 32 bits", 192000, 2, 32, 80, 0xFD49536C,
     "ZkxhQ4AAACIAUABQAAJZAAJZLuAD8AAAAFDoKh3fb6jZdvgcrkwE98Jj//hjrgBPXkoOVNkNKF8S3ju3YGhFZe7DR5ISXkJA3GLmItPdad/T4L"
     "kq3uZIZBAQNBcYaWYXWrZ3Iytw6kBYggI2vpdj+74sPI0H/ISXb9gCDLxD99e0KfQMFfYKLpYVEPZI1jxKWHFa2Xexp17Uor7JBYrUmN6QCFp9"
     "6iUg39HYX/DB+3w+oK88NCAMwCOXPjpe0rAFpI6VZo/WVM6lGiyJMn8MhyruIaF7dz3yeihxoSOBea0I9ex2bnXA1PqYr5gb1x322P7ewjxxsf"
     "N05qvH3b/heVEZDmiQPYQQSLej3EFaOLyqTBayaBDPv6acHDxYWwmExEGhuOZN2ihR4vCITyeWHObAwAK+JFc9rGXT2xtmiqRQfYoR/PXyXCri"
     "KZpAWUggpFyICJnkkCOj+v91SQOZRHEELuhAw0LFBNHA2l2ozdzaS5ieZxRwB8CQQFtAev4kQ0kbAZKxT+k3FAGn7a1XpTFOguxqrKTl+dFVQY"
     "DQzLxIaENVudDo+lhmQRxm0sc1HaSXt8DuNYaYfcCzwmstqkWudhRFCZi6DdwSUAttSGCtnluG3fkrQSAUaaCE2fcFinPhCA6NgLr2+5t+/aGw"
     "Yr0/0v0v7IVGdYrzesksvFMNHt95KMUi2zq8QKGrw0csGl8GDPGbmleCYdBnUn5cMWAXuFyHmLAQpGSxQ/ETvaafPdRFSdFeo9HjZjqhXT3+dZ"
     "RmNLfsU2lnps+HM+5Xco0UMJm/zI2ElAiZ47+FrQfOCC+bFCUVbik8bgKw50chftX0+Umvx+tv22kXe7VomgXDZw=="},
    {"left and side, 32 bits", 96000, 2, 32, 50, 0x73C748B9,
     "ZkxhQ4AAACIAMgAyAAGyAAGyF3AD8AAAADJF5JP+mLDF76C6DBIeaBDs//hrjgAx0E5/////f////3////9/////gAAAAIAAAACAAAAAgAAAAO"
     "aJ5/i19naKKJWvjF9ttschwiL//8wj//8xj//80r//8RGAABYSAABYyAABaWAABIi///MI///MY///NK///ERgAAWEgAAWMgAAWlgAASIv//zC"
     "P//zGP//zSv//xEYAAFhIAAFjIAAFpYAAEiL//8wj//8xj//80r//8RGAABYSAABYyAABaWAABIi///MI///MY///NK///ERgAAWEgAAWMgAAW"
     "lgAASIv//zCP//yc/////3////+/////3/////AAAAAYAAAADAAAAAYAAAADzRPP8Wvs7RRRK18YvtttjkOkRgAADCQAABjIAAA0sAAAIi///W"
     "Ef//rGP//1pX//6RGAAAMJAAAGMgAADSwAAAiL//9YR//+sY///Wlf//pEYAAAwkAAAYyAAANLAAACIv//1hH//6xj//9aV//+kRgAADCQAABj"
     "IAAA0sAAAIi///WEf//rGP//1pX//6RGAAAMJAAAGMgAADSwAAAiL//9YR//+sY///Wlf//pEYAAAwkAAA1+M="},
    {"three channels, wasted bits", 8000, 3, 24, 90, 0xF7EA4D3C,
     "ZkxhQ4AAACIAWgBaAAGUAAGUAfQFcAAAAFruvkyez2X5YxbpFyT7N51C//hkLABZg08AgBMU+EpAx8G0Y26mQErB8xG7cQzkqf64Ywhczl+A8s"
     "F2saGdW0/hEWL/lQxeAXxarEkufIp9FWs0XAIURAXGii34wrtVYI/T+27mIcyHLm0XYetSAiv+WO1U+XG8cexuQ8LREfYaNQjHECXv1LZ22n5F"
     "AKv7IYmxoWkj9+fn3InjU0Ah8wajjxodvDT8VyihDmI8DgZ7nkb1f7YGcfHECMtC2C1k+ZBz+AvxldQkZGMxnYZH6tsDq/ePRdxVgXlemv0mFR"
     "VNhnc9ntfuSlKSmlGx1rg0QzNXZoqxQTNI92+guTktE1uZK9tiRlK5yQzmXbFl7l9bvD+SmFKu69tOuxA77X08AiIYPPhYgGxAgoD3hS4V18xH"
     "Xa4TyzDI3hfD2n5y/ZcCG5KtRUW18+seuq9U6ktJJuYhqtvKb05NTWb/utMSiimHJgmMSNZ6Wh5ZGzlXK4c3S/e4Bv6D2MXJc4hi84rXyrC0Rx"
     "02YDkX35nghKt/LOqOJB8ZSaTnromJmCL+SSctZCWg688="},
    {"silence, and noise", 22050, 1, 16, 104, 0x471ADAEE,
     "ZkxhQ4AAACIAQABAAAAMAABaBWIg8AAAAGjQ1/TfciWD09aHQc6WlPdl//hmCAA/cgAAAJY8//hmCAEnLwITx8QBVxIWpFRMPajBqRRm46yQzo"
     "CJeZfRuB/4VcAQcVd0bAAuACfbh0bRkH00gJ53Km5vPxGWGvRpgQ91Cr0u57fWhdd7+fJMf7RWRRJV1BWw"},
    {"one channel", 11025, 1, 16, 200, 0x60203CDD,
     "ZkxhQ4AAACIAyADIAAC8AAC8ArEQ8AAAAMgwr1nIHo9IuqvUYDNxqLlY//htCADHKxHPSgAAHn04bEpUUqFR6uWbnrCGgZ9hyKsvlQAnGCwkcN"
     "ci6InxcynW3NR66RJ/u0WGhwIEno3Vz1LRJTEXzI6PnTc4MFFFrdmnLhYQHBoQYsmTKl2bxQtLr50ROkc6KHBowY5S+YIKCBASxwiTGxMbVRkl"
     "60kW209pEBgIDgo5rKqa8ovWe7s2JjoqZRooYKPJUrudHDQkOHiGNkzZkz/vLYmq+bPtq+aFBQaEGMR7OPnAaiU="},
}};
bytes unpacked(string_view text) {
  bytes out(text.size());
  const std::size_t size = reloco::base64_decode(text, out).value();
  out.resize(size);
  return out;
}
bytes file_of(std::size_t i) { return unpacked(samples[i].file); }

/** @brief Puts @p more at the end of @p to. */
template <typename T, typename U> void append(std::vector<T> &to, const U &more) {
  for (const T v : more) {
    to.push_back(v);
  }
}
/** @brief All sound in @p file, in 32 bits. */
reloco::result<numbers> read_all(span<const std::byte> file) {
  const auto info = reloco::read_flac_info(file);
  if (!info) {
    return reloco::unexpected(info.error());
  }
  numbers out;
  numbers memory(info->room());
  numbers part(std::size_t{info->most_block} * info->channels);
  for (span<const std::byte> rest = file.subspan(info->data_at); !rest.empty();) {
    const auto block = info->read_block(rest, memory);
    if (!block) {
      return reloco::unexpected(block.error());
    }
    EXPECT_EQ(block->first * info->channels, out.size());
    const std::size_t n = block->copy_to(span<std::int32_t>(part)).value();
    append(out, span<const std::int32_t>(part).first(n));
    rest = rest.subspan(block->size);
  }
  return out;
}

} // namespace

TEST(Flac, ReadsWhatOthersWrote) {
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const sample &s = samples[i];
    SCOPED_TRACE(std::string(s.name.to_std()));
    const bytes file = file_of(i);
    const auto info = reloco::read_flac_info(file);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->rate, s.rate);
    EXPECT_EQ(info->channels, s.channels);
    EXPECT_EQ(info->bits, s.bits);
    EXPECT_EQ(info->frames, s.frames);
    const auto all = read_all(file);
    ASSERT_TRUE(all);
    ASSERT_EQ(all->size(), s.frames * s.channels);
    EXPECT_EQ(reloco::crc32::compute(span<const std::int32_t>(*all).as_bytes()), s.crc);
  }
}

TEST(Flac, SamplesOfOneBlock) {
  const bytes file = file_of(0);
  const flac_info info = reloco::read_flac_info(file).value();
  numbers memory(info.room());
  const auto block = info.read_block(span<const std::byte>(file).subspan(info.data_at), memory);
  ASSERT_TRUE(block);
  EXPECT_EQ(block->frames, 64U);
  std::vector<std::int16_t> small(128);
  EXPECT_EQ(block->copy_to(span<std::int16_t>(small)).value(), 128U);
  for (std::size_t i = 0; i < 64; ++i) {
    ASSERT_EQ(small.at(2 * i), block->channel(0)[i]);
    ASSERT_EQ(small.at(2 * i + 1), block->channel(1)[i]);
  }
  EXPECT_EQ(block->copy_to(span<std::int16_t>(small).first(127)).error(), error::capacity_exceeded);

  // More bits are rounded.
  const bytes fine = file_of(1);
  const flac_info best = reloco::read_flac_info(fine).value();
  numbers room(best.room());
  const auto b = best.read_block(span<const std::byte>(fine).subspan(best.data_at), room);
  ASSERT_TRUE(b);
  small.resize(200);
  ASSERT_TRUE(b->copy_to(span<std::int16_t>(small)));
  for (std::size_t i = 0; i < 100; ++i) {
    ASSERT_EQ(small.at(2 * i), std::min((b->channel(0)[i] + 128) >> 8U, 32767));
  }
}

TEST(Flac, PartsAndDamage) {
  for (std::size_t i = 0; i < samples.size(); ++i) {
    const bytes file = file_of(i);
    const span<const std::byte> all = file;
    const flac_info info = reloco::read_flac_info(file).value();
    for (std::size_t n = 4; n < info.data_at; ++n) {
      ASSERT_EQ(reloco::read_flac_info(all.first(n)).error(), error::out_of_bounds) << n;
    }
    numbers memory(info.room());
    const span<const std::byte> blocks = all.subspan(info.data_at);
    const std::size_t size = info.read_block(blocks, memory).value().size;
    for (std::size_t n = 0; n < size; ++n) {
      bytes part; // of exactly that size, for the sanitizer
      append(part, blocks.first(n));
      ASSERT_EQ(info.read_block(part, memory).error(), error::out_of_bounds) << i << " " << n;
    }
    // Any wrong bit is noticed.
    for (std::size_t bit = 0; bit / 8 < size; ++bit) {
      bytes wrong;
      append(wrong, blocks);
      wrong.at(bit / 8) ^= static_cast<std::byte>(1U << (bit % 8));
      ASSERT_FALSE(info.read_block(wrong, memory)) << i << " " << bit;
    }
    EXPECT_EQ(info.read_block(blocks, span<std::int32_t>(memory).first(info.room() - 1)).error(),
              error::capacity_exceeded);
  }
}

TEST(Flac, FindsBlocks) {
  bytes file = file_of(0); // blocks of 64, 64 and 22 frames
  const flac_info info = reloco::read_flac_info(file).value();
  const span<const std::byte> all = file;
  numbers memory(info.room());
  std::vector<std::uint64_t> seen;
  for (std::size_t at = 0; at < all.size();) {
    const auto place = reloco::find_flac_block(info, all.subspan(at));
    if (!place) {
      break;
    }
    ASSERT_TRUE(info.read_block(all.subspan(at).subspan(place->at), memory));
    seen.push_back(place->first);
    at += place->at + 1;
  }
  EXPECT_EQ(seen, (std::vector<std::uint64_t>{0, 64, 128}));
  EXPECT_FALSE(reloco::find_flac_block(info, all.first(info.data_at)));
  EXPECT_FALSE(reloco::find_flac_block(info, {}));
}

TEST(Flac, OtherBeginnings) {
  const bytes file = file_of(7);
  const flac_info info = reloco::read_flac_info(file).value();
  // A description as MP3 files have it, and a comment between the first part and the sound.
  bytes other{std::byte{'I'}, std::byte{'D'}, std::byte{'3'}, std::byte{4}, std::byte{0},
              std::byte{0},   std::byte{0},   std::byte{0},   std::byte{1}, std::byte{2}};
  other.resize(10 + 130);
  append(other, span<const std::byte>(file).first(42));
  other.at(140 + 4) = std::byte{0}; // not the last part
  for (const unsigned b : {0x84U, 0U, 0U, 3U, 1U, 2U, 3U}) {
    other.push_back(static_cast<std::byte>(b));
  }
  append(other, span<const std::byte>(file).subspan(42));
  const auto found = reloco::read_flac_info(other);
  ASSERT_TRUE(found);
  EXPECT_EQ(found->data_at, info.data_at + 147);
  EXPECT_EQ(read_all(other).value(), read_all(file).value());

  const bytes wav = unpacked("UklGRgAAAABXQVZF");
  EXPECT_EQ(reloco::read_flac_info(wav).error(), error::bad_message);
  EXPECT_EQ(reloco::read_flac_info({}).error(), error::out_of_bounds);
  bytes twice = other;
  twice.at(140 + 42) = std::byte{0x80}; // says again what the first part said
  EXPECT_EQ(reloco::read_flac_info(twice).error(), error::bad_message);
}
