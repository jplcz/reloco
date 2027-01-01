// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cddl.hpp: specifications, and CBOR in hexadecimal that they allow or do not; most are examples of RFC 8610 and its
// successors.

#include <gtest/gtest.h>

#include <reloco/cddl.hpp>
#include <reloco/detail/exact_double.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using reloco::cddl;
using reloco::error;

unsigned digit_of(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
std::vector<std::byte> bytes_of(const std::string &hex) {
  std::vector<std::byte> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit_of(hex.at(i)) << 4U | digit_of(hex.at(i + 1))));
  }
  return out;
}

/** What the specification says to the CBOR: '+', '-', or why there is no answer. Both ways to ask say the same. */
std::string answer(const cddl &spec, const std::string &hex) {
  const std::vector<std::byte> in = bytes_of(hex);
  const auto good = spec.accepts(in);
  const auto verdict = spec.check(in);
  EXPECT_EQ(good.has_value(), verdict.has_value()) << hex;
  if (!good) {
    return std::string("error ") + std::to_string(static_cast<int>(good.error()));
  }
  EXPECT_EQ(*good, verdict->valid) << hex;
  EXPECT_TRUE(*good || (verdict->offset < in.size() && verdict->line != 0)) << hex;
  return std::string(1, *good ? '+' : '-');
}

/** All of @p good fit, and none of @p bad. */
void expect(const std::string &text, const std::vector<std::string> &good, const std::vector<std::string> &bad) {
  std::size_t line = 0;
  const auto spec = cddl::compile(text, {}, reloco::default_allocator(), line);
  ASSERT_TRUE(spec.has_value()) << text << ": error " << static_cast<int>(spec.error()) << " in line " << line;
  for (const std::string &hex : good) {
    EXPECT_EQ(answer(*spec, hex), "+") << text << " with " << hex;
  }
  for (const std::string &hex : bad) {
    EXPECT_EQ(answer(*spec, hex), "-") << text << " with " << hex;
  }
}

error error_of(const std::string &text, reloco::optional<std::size_t &> line = {}, reloco::string_view root = {}) {
  std::size_t where = 0;
  const auto spec = cddl::compile(text, root, reloco::default_allocator(), where);
  EXPECT_FALSE(spec.has_value()) << text;
  if (line) {
    *line = where;
  }
  return spec ? error::invalid_state : spec.error();
}

TEST(Cddl, Values) {
  expect("a = 1", {"01", "1801", "1b0000000000000001"}, {"02", "20", "f93c00", "6131"});
  expect("a = -1", {"20"}, {"01", "21"});
  expect("a = -18446744073709551615", {"3bfffffffffffffffe"}, {"3bffffffffffffffff"});
  expect("a = 0x1F / 0b101", {"181f", "05"}, {"06"});
  expect("a = 1.5", {"f93e00", "fa3fc00000", "fb3ff8000000000000"}, {"01", "f93c00"});
  expect("a = 0x1.8p1", {"f94200"}, {"03"});
  expect("a = 1e2", {"f95640"}, {"1864"});
  expect("a = 0.1", {"fb3fb999999999999a"}, {"fa3dcccccd"});
  expect("a = \"a\\u00e9\\n\\u{1F600}\"", {"6861c3a90af09f9880", "7f616167c3a90af09f9880ff"}, {"6161"});
  expect("a = \"\\uD83D\\uDE00\"", {"64f09f9880"}, {"60"});
  expect("a = h'00 fF'", {"4200ff", "5f410041ffff"}, {"626161", "4100"});
  expect("a = b64'AP8=' / b64'_-8'", {"4200ff", "42ffef"}, {"40"});
  expect("a = 'it\\'s'", {"4469742773"}, {"6469742773"});
}

TEST(Cddl, ThePrelude) {
  expect("a = int", {"00", "3863"}, {"f90000", "60"});
  expect("a = float16", {"f93e00"}, {"fa3fc00000"});
  expect("a = float", {"f93e00", "fa3fc00000", "fb3ff8000000000000", "f97e00"}, {"01", "f6"});
  expect("a = bool / nil", {"f4", "f5", "f6"}, {"f7", "00"});
  expect("a = undefined", {"f7"}, {"f6"});
  expect("a = bstr / tstr", {"40", "60", "5fff"}, {"80"});
  expect("a = time", {"c11a514b67b0", "c1fb41d452d9ec200000"}, {"c060", "1a514b67b0", "c160"});
  expect("a = integer", {"01", "c249010000000000000000"}, {"c260"});
  expect("a = bigfloat", {"c5822003"}, {"c58120"});
  expect("a = any", {"00", "a10102", "c100", "f8ff"}, {});
  expect("int = tstr\na = int", {"60"}, {"00"}); // the first rule counts, and one's own comes first
}

TEST(Cddl, MajorTypes) {
  expect("a = #", {"00"}, {});
  expect("a = #0", {"1818"}, {"20"});
  expect("a = #1.3", {"23"}, {"22", "03"});
  expect("a = #4 / #5", {"80", "a0"}, {"60"});
  expect("a = #6", {"c100"}, {"00"});
  expect("a = #6.32(tstr)", {"d82060"}, {"d82040", "d82160", "60"});
  expect("a = #6(int)", {"c100", "d8ff01"}, {"c160"});
  expect("a = #7.25", {"f93c00"}, {"fa3f800000"});
  expect("a = #7.32", {"f820"}, {"f821"});
  expect("a = #6.<1668546817..1668612095>(int)", {"da6374010100", "da6374ffff00"}, {"da6375000000", "c100"});
  expect("a = #7.<20 / 32..40>", {"f4", "f820"}, {"f5", "f829"});
}

TEST(Cddl, Ranges) {
  expect("a = 0..10", {"00", "0a"}, {"0b", "20", "f90000"});
  expect("a = 0...10", {"00", "09"}, {"0a"});
  expect("a = -5 .. -2", {"21", "24"}, {"20", "25"});
  expect("a = -1..1", {"20", "00", "01"}, {"21", "02"});
  expect("a = 0.5..1.5", {"f93800", "f93c00", "f93e00"}, {"01", "f94000", "f97e00", "f97c00"});
  expect("a = low .. high\nlow = 3\nhigh = max\nmax = 5", {"03", "05"}, {"02", "06"});
  EXPECT_EQ(error_of("a = 1..1.5"), error::bad_message);
  EXPECT_EQ(error_of("a = 1..tstr"), error::bad_message);
}

TEST(Cddl, Arrays) {
  expect("a = [int, tstr]", {"820160", "9f0160ff"}, {"8101", "83016001", "826001", "a10160"});
  expect("a = [* int]", {"80", "83010203"}, {"8160"});
  expect("a = [+ int, tstr]", {"820160", "83010260"}, {"8160", "80", "8101"});
  expect("a = [2*3 int]", {"820101", "83010101"}, {"8101", "8401010101"});
  expect("a = [*2 int, ? tstr]", {"80", "820101", "83010160", "8160"}, {"83010101"});
  expect("a = [2* int]", {"820101", "8401010101"}, {"8101"});
  expect("a = [* (int, tstr)]", {"80", "820160", "8401600260"}, {"8101", "83016001"});
  expect("a = [x: int, y: int // tstr]", {"820102", "8160"}, {"8101", "80"});
  expect("a = [(int // tstr), bool]", {"8201f4", "8260f4"}, {"82f4f4"});
  expect("a = [0*0 int]", {"80"}, {"8101"});
  expect("a = []", {"80"}, {"8101"});
  // A repetition takes all it can get, and the first choice that fits is kept.
  expect("a = [* int, int]", {}, {"80", "8101", "820102"});
  expect("a = [(int // int, int)]", {"8101"}, {"820102"});
  // One that takes nothing ends.
  expect("a = [* (* int)]", {"80", "820102"}, {"8160"});
  expect("a = [5* (? int)]", {"80", "8101"}, {"8160"});
}

TEST(Cddl, Maps) {
  const std::string person = "person = {\n  name: tstr,\n  age: uint, ; in years\n  ? 7 => bool,\n}";
  expect(person, {"a2646e616d6561416361676501", "a26361676501646e616d656141", "a3646e616d656141636167650107f5"},
         {"a1646e616d656141",
          "a2646e616d656141636167652"
          "0",
          "a3646e616d656141636167650108f5", "80",
          "a3646e616d6561416361676501636167650"
          "1"});
  expect("a = {* tstr => int}", {"a0", "a2616101616202"}, {"a1616160", "a10101", "a2616101616260"});
  expect("a = {1*2 int => int}", {"a10101", "a201010202"}, {"a0", "a3010102020303"});
  expect("a = {\"x\": int, 1: int, 1.5 => int}", {"a36178010101f93e0001"}, {"a26178010101"});
  expect("a = {[int, int] => tstr}", {"a182010260"}, {"a1810160"});
  expect("a = {(a: 1, b: 2) // (c: 3)}", {"a2616101616202", "a1616303"}, {"a1616101", "a3616101616202616303", "a0"});
  expect("a = {t: 1, x: int // t: 2, y: tstr}", {"a2617401617801", "a2617402617960"}, {"a2617402617801"});
}

TEST(Cddl, Cuts) {
  // {"optional-key": "nonsense"}, and with 1
  const std::string wrong = "a16c6f7074696f6e616c2d6b6579686e6f6e73656e7365";
  const std::string right = "a16c6f7074696f6e616c2d6b657901";
  expect("a = {? \"optional-key\" => int, * tstr => any}", {wrong, right}, {});
  expect("a = {? \"optional-key\" ^ => int, * tstr => any}", {right, "a0", "a1616160"}, {wrong});
  expect("a = {? \"optional-key\": int, * tstr => any}", {right, "a0", "a1616160"}, {wrong});
  expect("a = {? optional-key: int, * tstr => any}", {right, "a0", "a1616160"}, {wrong});
}

TEST(Cddl, GroupsAndNames) {
  expect("person = {identity, employer: tstr}\nidentity = (age: int, name: tstr)",
         {"a3636167650168656d706c6f79657260646e616d6560"}, {"a2636167650168656d706c6f79657260"});
  expect("a = [b, c]\nb = (int, int)\nc = b", {"8401020304"}, {"820102"});
  expect("a = b\nb = (c)\nc = int", {"01"}, {"60"});
  expect("a = [+ b]\nb = ((int // tstr))", {"820160"}, {"81f4"});
  expect("tree = [value: int, ? left: tree, ? right: tree]",
         {"8101", "83018102820381"
                  "04"},
         {"80", "820160"});
  expect("a = [$$more]\n$$more //= (int)\n$$more //= (tstr, tstr)", {"8101", "826060"}, {"8160", "80"});
  expect("a = $kind\n$kind /= int\n$kind /= tstr", {"01", "60"}, {"f4"});
  expect("a = [int, * $$later] / $never", {"8101"}, {"01"});
  expect("a = int\na /= tstr", {"01", "60"}, {"f4"});
}

TEST(Cddl, Generics) {
  expect("messages = message<\"reboot\", \"now\"> / message<\"sleep\", 1..100>\n"
         "message<t, v> = {type: t, value: v}",
         {"a26474797065667265626f6f746576616c7565636e6f77", "a2647479706565736c6565706576616c75651832"},
         {"a26474797065667265626f6f746576616c756501"});
  expect("a = list<int>\nlist<t> = [t, ? list<t>] / nil", {"8101", "82018102", "8201f6"}, {"8160", "82018160"});
  expect("rect = {interval<X>, interval<Y>}\nX = 0\nY = 3\n"
         "interval<BASE> = (BASE => int, (BASE .plus 1) => int, ? (BASE .plus 2) => int)",
         {"a40000010003000400", "a500000100030004000500"}, {"a3000001000300", "a500000100030004000600"});
  EXPECT_EQ(error_of("a = b<int>\nb<x, y> = [x, y]"), error::bad_message);
  EXPECT_EQ(error_of("a = b\nb<x> = [x]"), error::bad_message);
  EXPECT_EQ(error_of("a = b<int>\nb<t> = [* b<[t]>]"), error::capacity_exceeded);
}

TEST(Cddl, UnwrappingAndEnumerations) {
  expect("advanced = [~basic, field3: bytes, field4: ~time]\nbasic = [field1: int, field2: text]", {"8401604001"},
         {"84016040c101", "838201604001"});
  expect("a = {~b, c: int}\nb = {a: int}", {"a2616101616301"}, {"a1616301"});
  expect("a = [* &(one: 1, two: 2, more)]\nmore = (five: 5, six: \"6\")", {"80", "840102056136"}, {"8103"});
  expect("color = &colors\ncolors = (black: 0, red: 1)", {"00", "01"}, {"02"});
  EXPECT_EQ(error_of("a = ~int"), error::bad_message);
  EXPECT_EQ(error_of("a = ~[int]"), error::bad_message);
  EXPECT_EQ(error_of("a = ~b\nb = [int]"), error::bad_message);
}

TEST(Cddl, Controls) {
  expect("a = bstr .size 4", {"4400000000"}, {"43000000", "04"});
  expect("a = tstr .size (1..3)", {"6161", "63616161"}, {"60", "6461616161"});
  expect("a = uint .size 3", {"00", "1a00ffffff"}, {"1a01000000", "20"});
  expect("a = uint .size (1..2)", {"19ffff"}, {"1a00010000"});
  expect("flags = bstr .bits &(\n fin: 8, syn: 9, rst: 10, psh: 11, ack: 12, urg: 13, ece: 14, cwr: 15, ns: 0 ) ",
         {"420100", "4201fc", "40"}, {"429001", "43000001"});
  expect("a = uint .bits &(r: 2, w: 1, x: 0)", {"00", "07"}, {"08", "1b8000000000000000"});
  expect("nai = tstr .regexp \"[A-Za-z0-9]+@[A-Za-z0-9]+(\\\\.[A-Za-z0-9]+)+\"", {"664e3140432e34"}, {"644e314043"});
  expect("a = bytes .cbor [int]", {"428101", "5f41814101ff"}, {"428160", "4181", "43810101", "40", "8101"});
  expect("a = bytes .cborseq [* int]", {"40", "420102"}, {"420160", "4118"});
  expect("a = bytes .cbor b\nb = bytes .cbor int", {"424101", "5f41414101ff"}, {"424160"});
  expect("a = number .ge 0", {"00", "f90000", "f93800"}, {"20", "f9bc00"});
  expect("a = int .lt 10 ", {"09", "20"}, {"0a"});
  expect("a = (number .gt 0) .default 1", {"02", "f93c00"}, {"01", "00"});
  expect("a = int .ne 5", {"04"}, {"05", "60"});
  expect("a = [* any] .eq [1, [\"a\"]]", {"8201816161"}, {"8201816162"});
  expect("a = $m .within [0..255, * any]\n$m /= [3, tstr]\n$m /= [256, tstr]", {"820360"}, {"8219010060", "8103"});
  expect("a = (int .feature \"new\") / tstr", {"01", "60"}, {"f4"});
  expect("a = 5 .plus -7 / (-3 .plus -4) / (-2 .plus 2)", {"21", "26", "00"}, {"01", "22"});
  expect("c = \"foo\" .cat '\n  bar\n  baz\n'", {"70666f6f0a20206261720a202062617a0a"}, {"60"});
  expect("c = \"foo\" .det '\n  bar\n   baz\n '", {"6d666f6f0a6261720a2062617a0a"}, {"60"});
  expect("a = b .cat c\nb = c .cat \"1\"\nc = \"2\"", {"63323132"}, {"60"});
}

TEST(Cddl, WhatIsNoCddl) {
  std::size_t line = 0;
  EXPECT_EQ(error_of(""), error::bad_message);
  EXPECT_EQ(error_of("; nothing"), error::bad_message);
  EXPECT_EQ(error_of("a"), error::bad_message);
  EXPECT_EQ(error_of("a = int\nb = [\n  c\n]", line), error::not_found);
  EXPECT_EQ(line, 3U);
  EXPECT_EQ(error_of("a = int\n\nb = int int", line), error::bad_message);
  EXPECT_EQ(line, 3U);
  EXPECT_EQ(error_of("a = [int"), error::bad_message);
  EXPECT_EQ(error_of("a = int\na = tstr"), error::already_exists);
  EXPECT_EQ(error_of("a = (int, int)"), error::bad_message);
  EXPECT_EQ(error_of("a = b\nb = a"), error::bad_message);
  EXPECT_EQ(error_of("a = tstr .abnf \"x\""), error::unsupported_operation);
  EXPECT_EQ(error_of("a = tstr .regexp \"(\""), error::bad_message);
  EXPECT_EQ(error_of("a = tstr .regexp tstr"), error::bad_message);
  EXPECT_EQ(error_of("a = 18446744073709551616"), error::out_of_range);
  EXPECT_EQ(error_of("a = 1e400"), error::out_of_range);
  EXPECT_EQ(error_of("a = h'0'"), error::bad_message);
  EXPECT_EQ(error_of("a = b64'A'"), error::bad_message);
  EXPECT_EQ(error_of("a = \"\\x\""), error::bad_message);
  EXPECT_EQ(error_of("a = \"open"), error::bad_message);
  EXPECT_EQ(error_of("a = [3*2 int]"), error::bad_message);
  EXPECT_EQ(error_of("a = &(b)\nb = (b)"), error::bad_message);
  EXPECT_EQ(error_of("a = b .plus 1\nb = a .plus 1"), error::bad_message);
  EXPECT_EQ(error_of("a = int", {}, "b"), error::not_found);
}

TEST(Cddl, AnotherRoot) {
  const auto spec = cddl::compile("a = int\nb = [a]", "b");
  ASSERT_TRUE(spec.has_value());
  EXPECT_EQ(answer(*spec, "8101"), "+");
  EXPECT_EQ(answer(*spec, "01"), "-");
}

TEST(Cddl, WhatIsNoCbor) {
  const auto spec = cddl::compile("a = any");
  ASSERT_TRUE(spec.has_value());
  const std::string bad = "error " + std::to_string(static_cast<int>(error::bad_message));
  const std::vector<std::string> all = {"",
                                        "18",
                                        "1c",
                                        "ff",
                                        "81",
                                        "8101ff",
                                        "0101",
                                        "61ff",
                                        "7f41ffff",
                                        "7f61c361a9ff",
                                        "bf01ff",
                                        "9f",
                                        "c1",
                                        "9fc1ff",
                                        "f800",
                                        "9bffffffffffffffff",
                                        "bb8000000000000000",
                                        "5bffffffffffffffff",
                                        "1f"};
  for (const std::string &hex : all) {
    EXPECT_EQ(answer(*spec, hex), bad) << hex;
  }
}

/** Where it is wrong: the place in the CBOR, and the line. */
TEST(Cddl, WhereItIsWrong) {
  const auto spec = cddl::compile("person = {\n  name: tstr,\n  age: uint,\n  ? tags: [* tag]\n}\ntag = tstr .size 1");
  ASSERT_TRUE(spec.has_value());
  const auto check = [&spec](const std::string &hex, std::size_t offset, std::size_t line) {
    const std::vector<std::byte> in = bytes_of(hex);
    const auto v = spec->check(in);
    ASSERT_TRUE(v.has_value());
    EXPECT_FALSE(v->valid);
    EXPECT_EQ(v->offset, offset) << hex;
    EXPECT_EQ(v->line, line) << hex;
  };
  check("01", 0, 1);
  check("a2646e616d6561416361676520", 12, 3);                       // the age is -1
  check("a1646e616d656141", 0, 3);                                  // there is none
  check("a3646e616d65614163616765016474616773826161626162", 21, 6); // a tag of two letters
  check("a3646e616d6561416361676501617801", 13, 1);                 // one too many
}

/** Neither deep nor endless CBOR, nor rules that begin with themselves, take the stack or for ever. */
TEST(Cddl, Limits) {
  const auto deep = cddl::compile("a = [? a]");
  ASSERT_TRUE(deep.has_value());
  std::string hex;
  for (int i = 0; i < 1000; ++i) {
    hex += "81";
  }
  EXPECT_EQ(answer(*deep, hex + "80"), "+");
  reloco::cddl_limits limits;
  limits.max_depth = 100;
  const std::vector<std::byte> nested = bytes_of(hex + "80");
  const auto r = deep->accepts(nested, reloco::default_allocator(), limits);
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error(), error::capacity_exceeded);

  const auto left = cddl::compile("a = a / int");
  const std::vector<std::byte> one = bytes_of("01");
  ASSERT_TRUE(left.has_value());
  EXPECT_FALSE(left->accepts(one).has_value());
  const auto group = cddl::compile("a = [b]\nb = (b, int // int)");
  ASSERT_TRUE(group.has_value());
  const std::vector<std::byte> array = bytes_of("8101");
  EXPECT_FALSE(group->accepts(array).has_value());

  const auto many = cddl::compile("a = {* &(x: 1, y: 2) => int}");
  ASSERT_TRUE(many.has_value());
  limits.max_steps = 5;
  const std::vector<std::byte> map = bytes_of("a2617801617902");
  EXPECT_FALSE(many->accepts(map, reloco::default_allocator(), limits).has_value());
}

TEST(ExactDouble, TheNearestOne) {
  using reloco::detail::exact_double_bits;
  EXPECT_EQ(exact_double_bits(1, 0, 0), 0x3FF0000000000000U);
  EXPECT_EQ(exact_double_bits(1, -1, 0), 0x3FB999999999999AU);
  EXPECT_EQ(exact_double_bits(9007199254740993U, 0, 0), 0x4340000000000000U); // between two: the even one
  EXPECT_EQ(exact_double_bits(9007199254740995U, 0, 0), 0x4340000000000002U);
  EXPECT_EQ(exact_double_bits(49406564584124654U, -340, 0), 1U); // the smallest
  EXPECT_EQ(exact_double_bits(24703282292062327U, -340, 0), 0U); // less than half of it
  EXPECT_EQ(exact_double_bits(24703282292062328U, -340, 0), 1U);
  EXPECT_EQ(exact_double_bits(22250738585072011U, -324, 0), 0x000FFFFFFFFFFFFFU);
  EXPECT_EQ(exact_double_bits(17976931348623157U, 292, 0), 0x7FEFFFFFFFFFFFFFU); // the largest
  EXPECT_FALSE(exact_double_bits(17976931348623159U, 292, 0).has_value());
  EXPECT_EQ(exact_double_bits(3, 0, -1), 0x3FF8000000000000U);
}

} // namespace
