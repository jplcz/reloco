// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// flatbuffers.hpp: a message that the official compiler (flatc 26.12.11) made, what the writer makes, alignment, all
// errors, and messages that were cut or damaged.

#include <reloco/flatbuffers.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::flatbuffer_put;
using reloco::flatbuffer_reference;
using reloco::flatbuffer_table;
using reloco::flatbuffer_writer;
using reloco::span;
using reloco::string_view;

// enum Color : byte { Red = 0, Green, Blue = 2 }
// union Equipment { Weapon, Shield }
// struct Vec3 { x:int; y:short; z:long; }
// table Weapon { name:string (key); damage:short; }
// table Shield { size:int; }
// table Monster { pos:Vec3; mana:short = 150; hp:short = 100; name:string; friendly:bool = false; inventory:[ubyte];
//   color:Color = Blue; weapons:[Weapon]; equipped:Equipment; path:[Vec3]; big:ulong; ratio:float = 1.5;
//   names:[string]; levels:[uint]; boss:Monster; }
// root_type Monster; file_identifier "MONS";
enum monster : std::uint16_t {
  pos,
  mana,
  hp,
  name,
  friendly,
  inventory,
  color,
  weapons,
  equipped_type,
  equipped,
  path,
  big,
  ratio,
  names,
  levels,
  boss
};
enum class shade : std::int8_t { red, green, blue };

constexpr std::string_view from_flatc =
    "300000004d4f4e530000000024004e000800060000001c000000200004002400050028002c0040003000340038003c002400000001025000"
    "ffffffff02000000fdffffffffffffff000000002c0100001c010000c0000000b400000080000000000020404c0000003c00000020000000"
    "00000000000000800000000000000e000c00000000000000080007000e000000000000010400000004000000426f73730000000002000000"
    "0700000000286bee0300000020000000140000000400000004000000666f7572000000000000000000000000010000006100000002000000"
    "ffffffff02000000fdffffffffffffff04000000050000000000000000010000000000000000060008000400060000004d00000003000000"
    "400000002000000004000000d4ffffff0000fdff040000000500000053776f7264000000ecffffff000007000400000003000000426f7700"
    "08000c00080006000800000000000500040000000300000041786500050000000102030405000000030000004f726300";

std::vector<std::byte> unhex(std::string_view hex) {
  const auto digit = [](char c) noexcept { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); };
  std::vector<std::byte> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit(hex.at(i)) << 4U | digit(hex.at(i + 1))));
  }
  return out;
}
span<const std::byte> view(const std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) noexcept {
  return span<const std::byte>(v);
}
span<std::byte> room(std::vector<std::byte> &v RELOCO_LIFETIMEBOUND) noexcept { return span<std::byte>(v); }

/** @brief That it has what the message of flatc has. */
void expect_orc(span<const std::byte> message) {
  const auto m = flatbuffer_table::open(message, "MONS");
  ASSERT_TRUE(m);
  EXPECT_EQ(m->number<std::int16_t>(mana, 150), std::int16_t{80});
  EXPECT_EQ(m->number<std::int16_t>(hp, 100), std::int16_t{100});
  EXPECT_FALSE(m->has(hp));
  EXPECT_EQ(m->text(name), string_view("Orc"));
  EXPECT_EQ(m->number<bool>(friendly), false);
  EXPECT_EQ(m->number<shade>(color, shade::blue), shade::green);
  EXPECT_EQ(m->number<std::uint64_t>(big), std::uint64_t{1} << 63U);
  EXPECT_EQ(m->number<std::uint32_t>(ratio, 0x3FC0'0000U), 0x4020'0000U); // 2.5
#if defined(RELOCO_ENABLE_FLOAT)
  EXPECT_EQ(m->number<float>(ratio, 1.5F), 2.5F);
#endif
  const auto at = m->record(pos, 16);
  ASSERT_TRUE(at);
  EXPECT_EQ(at->number<std::int32_t>(0), -1);
  EXPECT_EQ(at->number<std::int16_t>(4), 2);
  EXPECT_EQ(at->number<std::int64_t>(8), -3);

  const auto bag = m->numbers<std::uint8_t>(inventory);
  ASSERT_TRUE(bag);
  ASSERT_EQ(bag->size(), 5U);
  EXPECT_EQ((*bag)[4], 5U);
  EXPECT_EQ(bag->bytes().size(), 5U);
  const auto numbers = m->numbers<std::uint32_t>(levels);
  ASSERT_TRUE(numbers);
  ASSERT_EQ(numbers->size(), 2U);
  EXPECT_EQ((*numbers)[1], 4'000'000'000U);
  const auto way = m->records(path, 16);
  ASSERT_TRUE(way);
  ASSERT_EQ(way->size(), 2U);
  EXPECT_EQ((*way)[1].number<std::int64_t>(8), std::int64_t{1} << 40U);
  const auto texts = m->texts(names);
  ASSERT_TRUE(texts);
  ASSERT_EQ(texts->size(), 3U);
  EXPECT_EQ(texts->at(1), string_view(""));
  EXPECT_EQ(texts->at(2), string_view("four"));

  const auto arms = m->tables(weapons);
  ASSERT_TRUE(arms);
  ASSERT_EQ(arms->size(), 3U);
  const auto bow = arms->at(1);
  ASSERT_TRUE(bow);
  EXPECT_EQ(bow->text(0), string_view("Bow"));
  for (const auto &[what, damage] :
       {std::pair{string_view("Axe"), 5}, std::pair{string_view("Bow"), 7}, std::pair{string_view("Sword"), -3}}) {
    const auto found = arms->find(0, what);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->number<std::int16_t>(1), static_cast<std::int16_t>(damage));
  }
  EXPECT_EQ(arms->find(0, string_view("Spear")).error(), error::not_found);
  EXPECT_EQ(m->number<std::uint8_t>(equipped_type), std::uint8_t{2});
  const auto shield = m->table(equipped);
  ASSERT_TRUE(shield);
  EXPECT_EQ(shield->number<std::int32_t>(0), 77);
  const auto other = m->table(boss);
  ASSERT_TRUE(other);
  EXPECT_EQ(other->text(name), string_view("Boss"));
  EXPECT_EQ(other->number<bool>(friendly), true);
  EXPECT_EQ(other->table(boss).error(), error::not_found);
  EXPECT_EQ(other->record(pos, 16).error(), error::not_found);
  EXPECT_EQ(other->text(200), string_view(""));
  const auto none = other->tables(weapons);
  EXPECT_TRUE(none && none->empty());
  const auto silent = other->texts(names);
  EXPECT_TRUE(silent && silent->empty());
  const auto still = other->records(path, 16);
  EXPECT_TRUE(still && still->empty());
}

TEST(Flatbuffers, ReadsWhatFlatcMade) { expect_orc(view(unhex(from_flatc))); }

reloco::result<std::size_t> write_orc(span<std::byte> buffer, bool sized = false) {
  flatbuffer_writer w(buffer);
  array<flatbuffer_reference, 3> arms{};
  std::size_t i = 0;
  for (const auto &[what, damage] :
       {std::pair{string_view("Axe"), 5}, std::pair{string_view("Bow"), 7}, std::pair{string_view("Sword"), -3}}) {
    const auto called = w.text(what);
    w.begin();
    w.add(0, called);
    w.add(1, static_cast<std::int16_t>(damage));
    arms[i++] = w.end();
  }
  const auto all_arms = w.references(arms);
  const auto called = w.text("Orc");
  const array<std::uint8_t, 5> things{1, 2, 3, 4, 5};
  const auto bag = w.numbers<std::uint8_t>(things);
  const array<std::uint32_t, 2> two{7, 4'000'000'000U};
  const auto numbers = w.numbers<std::uint32_t>(two);
  array<std::byte, 32> places{};
  flatbuffer_put(places, 0, std::int32_t{-1});
  flatbuffer_put(places, 4, std::int16_t{2});
  flatbuffer_put(places, 8, std::int64_t{-3});
  flatbuffer_put(places, 16, std::int32_t{4});
  flatbuffer_put(places, 20, std::int16_t{5});
  flatbuffer_put(places, 24, std::int64_t{1} << 40U);
  const auto way = w.records(places, 16, 8);
  const array<flatbuffer_reference, 3> words{w.text("a"), w.text(""), w.text("four")};
  const auto texts = w.references(words);
  w.begin();
  w.add(0, std::int32_t{77});
  const auto shield = w.end();
  const auto boss_name = w.text("Boss");
  w.begin();
  w.add(name, boss_name);
  w.add(friendly, true);
  const auto other = w.end();

  w.begin();
  w.add(big, std::uint64_t{1} << 63U);
  w.add<std::int16_t>(mana, 80, 150);
  w.add<std::int16_t>(hp, 100, 100);
  w.add(name, called);
  w.add(inventory, bag);
  w.add(color, shade::green, shade::blue);
  w.add(weapons, all_arms);
  w.add<std::uint8_t>(equipped_type, 2);
  w.add(equipped, shield);
  w.add(path, way);
  w.add_record(pos, places.as_span().first(16), 8);
#if defined(RELOCO_ENABLE_FLOAT)
  w.add(ratio, 2.5F, 1.5F);
#else
  w.add<std::uint32_t>(ratio, 0x4020'0000U, 0x3FC0'0000U);
#endif
  w.add(names, texts);
  w.add(levels, numbers);
  w.add(boss, other);
  const auto root = w.end();
  const auto message = w.finish(root, "MONS", sized);
  if (!message) {
    return reloco::unexpected(message.error());
  }
  return message->size();
}

TEST(Flatbuffers, WritesTheSame) {
  std::vector<std::byte> buffer(1000);
  const auto size = write_orc(room(buffer));
  ASSERT_TRUE(size);
  EXPECT_LE(*size, 384U); // as flatc needs
  EXPECT_EQ(*size % 8U, 0U);
  const auto message = view(buffer).last(*size);
  expect_orc(message);
  EXPECT_EQ(flatbuffer_table::identifier_of(message), string_view("MONS"));

  const auto with_size = write_orc(room(buffer), true);
  ASSERT_TRUE(with_size);
  const auto sized = view(buffer).last(*with_size);
  EXPECT_TRUE(flatbuffer_table::open_sized(sized, "MONS"));
  expect_orc(sized.subspan(4));
  EXPECT_EQ(flatbuffer_table::open_sized(sized.first(sized.size() - 1U)).error(), error::bad_message);
  EXPECT_EQ(flatbuffer_table::open_sized({}).error(), error::bad_message);
  for (std::size_t n = 0; n < *size; ++n) { // any buffer that is too small is refused
    EXPECT_EQ(write_orc(room(buffer).first(n)).error(), error::no_space);
  }
  EXPECT_TRUE(write_orc(room(buffer).first(*size)));
}

TEST(Flatbuffers, AlignsAll) {
  for (std::size_t n = 0; n < 9; ++n) {
    std::vector<std::byte> buffer(200);
    flatbuffer_writer w(room(buffer));
    const auto odd = w.text(string_view("12345678").substr(0, n));
    const array<std::uint64_t, 1> one{0x1122'3344'5566'7788U};
    const auto longs = w.numbers<std::uint64_t>(one);
    w.begin();
    w.add(0, std::uint8_t{1});
    w.add(1, std::uint64_t{0x1122'3344'5566'7788U});
    w.add(2, longs);
    w.add(3, odd);
    const auto root = w.end();
    const auto message = w.finish(root);
    ASSERT_TRUE(message);
    EXPECT_EQ(message->size() % 8U, 0U);
    std::size_t seen = 0;
    for (std::size_t i = 0; i + 8U <= message->size(); i += 8) { // both are at a multiple of 8
      seen +=
          flatbuffer_table::open(*message) &&
                  reloco::flatbuffer_record(message->subspan(i, 8)).number<std::uint64_t>(0) == 0x1122'3344'5566'7788U
              ? 1U
              : 0U;
    }
    EXPECT_EQ(seen, 2U);
  }
}

TEST(Flatbuffers, SharesListsOfFields) {
  std::vector<std::byte> buffer(1000);
  flatbuffer_writer w(room(buffer));
  array<flatbuffer_reference, 20> all{};
  for (std::size_t i = 0; i < all.size(); ++i) {
    w.begin();
    w.add(0, static_cast<std::uint32_t>(i + 1U));
    all[i] = w.end();
  }
  const auto list = w.references(all);
  w.begin();
  w.add(1, list);
  const auto top = w.end();
  const auto message = w.finish(top);
  ASSERT_TRUE(message);
  EXPECT_LE(message->size(), 20U * 8U + 6U + 84U + 30U);
  const auto root = flatbuffer_table::open(*message);
  ASSERT_TRUE(root);
  const auto tables = root->tables(1);
  ASSERT_TRUE(tables);
  for (std::uint32_t key = 1; key <= 20; ++key) {
    const auto found = tables->find(0, key);
    ASSERT_TRUE(found);
    EXPECT_EQ(found->number<std::uint32_t>(0), key);
  }
  EXPECT_EQ(tables->find(0, 21U).error(), error::not_found);
  EXPECT_EQ(tables->find(0, 0U).error(), error::not_found);
}

TEST(Flatbuffers, WriterRefusesMisuse) {
  std::vector<std::byte> buffer(200);
  const auto after = [&buffer](auto &&f) {
    flatbuffer_writer w(room(buffer));
    f(w);
    const auto root = w.end();
    const auto got = w.finish(root);
    return got ? reloco::optional<error>() : reloco::optional<error>(got.error());
  };
  EXPECT_FALSE(after([](flatbuffer_writer &w) { w.begin(); })); // an empty table is good
  EXPECT_EQ(after([](flatbuffer_writer &) {}), error::invalid_state);
  EXPECT_EQ(after([](flatbuffer_writer &w) { w.add(0, 1); }), error::invalid_state);
  EXPECT_EQ(after([](flatbuffer_writer &w) {
              w.begin();
              w.begin();
            }),
            error::invalid_state);
  EXPECT_EQ(after([](flatbuffer_writer &w) {
              w.begin();
              (void)w.text("inside");
            }),
            error::invalid_state);
  EXPECT_EQ(after([](flatbuffer_writer &w) {
              w.begin();
              w.add(64, 1);
            }),
            error::invalid_argument);
  EXPECT_EQ(after([](flatbuffer_writer &w) {
              w.begin();
              w.add(0, flatbuffer_reference());
            }),
            error::invalid_argument);
  const array<std::byte, 6> six{};
  EXPECT_EQ(after([&six](flatbuffer_writer &w) {
              w.begin();
              w.add_record(0, six, 4);
            }),
            error::invalid_argument);
  EXPECT_EQ(after([&six](flatbuffer_writer &w) {
              (void)w.records(six, 4, 4);
              w.begin();
            }),
            error::invalid_argument);
  EXPECT_EQ(after([&six](flatbuffer_writer &w) {
              (void)w.bytes(six, 3);
              w.begin();
            }),
            error::invalid_argument);
  flatbuffer_writer w(room(buffer));
  w.begin();
  const auto root = w.end();
  EXPECT_EQ(w.finish(root, "TOO LONG").error(), error::invalid_argument);

  std::vector<std::byte> large(70'000);
  flatbuffer_writer v(room(large));
  v.begin();
  v.add(0, std::uint8_t{1});
  const std::vector<std::byte> too_much(66'000);
  v.add_record(1, view(too_much), 1); // offsets in a table have 16 bits
  const auto huge = v.end();
  EXPECT_EQ(v.finish(huge).error(), error::out_of_range);
}

template <typename R> std::size_t is_good(const R &r) noexcept { return r ? 1U : 0U; }
/** @brief Goes everywhere, and gives how much was good. */
std::size_t walk(const flatbuffer_table &t, unsigned depth) { // NOLINT(misc-no-recursion): at most 3 deep
  std::size_t good = 0;
  for (std::uint16_t f = 0; f < 17; ++f) {
    good += is_good(t.number<std::uint64_t>(f));
    good += is_good(t.record(f, 16));
    good += is_good(t.text(f));
    const auto records = t.records(f, 16);
    if (records && !records->empty()) {
      good += is_good(reloco::result<std::uint8_t>((*records)[records->size() - 1U].number<std::uint8_t>(15)));
    }
    if (const auto texts = t.texts(f)) {
      for (std::uint32_t i = 0; i < std::min(texts->size(), 5U); ++i) {
        good += is_good(texts->at(i));
      }
    }
    if (depth == 0) {
      continue;
    }
    if (const auto inner = t.table(f)) {
      good += walk(*inner, depth - 1U);
    }
    if (const auto tables = t.tables(f)) {
      for (std::uint32_t i = 0; i < std::min(tables->size(), 5U); ++i) {
        if (const auto one = tables->at(i)) {
          good += walk(*one, depth - 1U);
        }
      }
    }
  }
  return good;
}

TEST(Flatbuffers, DamagedMessagesDoNoHarm) { // asan sees if something outside is read
  const std::vector<std::byte> message = unhex(from_flatc);
  for (std::size_t n = 0; n < message.size(); ++n) {
    std::vector<std::byte> cut(n); // a copy, so that asan knows its end
    room(cut).copy_from(view(message).first(n));
    if (const auto m = flatbuffer_table::open(view(cut))) {
      EXPECT_GT(walk(*m, 1), 0U);
    }
    for (const unsigned change : {1U, 0x80U, 0xFFU}) {
      std::vector<std::byte> damaged = message;
      damaged.at(n) ^= static_cast<std::byte>(change);
      if (const auto m = flatbuffer_table::open(view(damaged))) {
        EXPECT_GT(walk(*m, 2), 0U);
      }
    }
  }
  EXPECT_EQ(flatbuffer_table::open({}).error(), error::bad_message);
  EXPECT_EQ(flatbuffer_table::open(view(message), "NONE").error(), error::bad_message);
}

} // namespace
