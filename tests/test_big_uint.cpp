// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// big_uint.hpp. The expected numbers are Python's.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/big_uint.hpp>

#include <random>
#include <string>
#include <string_view>

namespace {

using reloco::big_uint;
using reloco::error;
using reloco::montgomery;

template <std::size_t N> big_uint<N> hex(reloco::string_view text) {
  big_uint<N> out;
  EXPECT_TRUE(out.read_hex(text).has_value()) << std::string(std::string_view(text));
  return out;
}
template <std::size_t N> std::string hex(const big_uint<N> &v) {
  reloco::array<char, big_uint<N>::hex_size> room{};
  const auto text = v.write_hex(room.as_span());
  EXPECT_TRUE(text.has_value());
  return std::string(std::string_view(*text));
}
template <std::size_t N> std::string decimal(big_uint<N> v) {
  reloco::array<char, big_uint<N>::decimal_size> room{};
  const auto text = v.write_decimal(room.as_span());
  EXPECT_TRUE(text.has_value());
  EXPECT_TRUE(v.is_zero());
  return std::string(std::string_view(*text));
}
/** Half of them in long runs of equal bits, which reach the rare cases. */
template <std::size_t N> big_uint<N> any(std::mt19937 &random) {
  big_uint<N> out;
  const bool runs = random() % 2 == 0;
  std::uint32_t run = 0;
  for (std::size_t i = 0; i < out.limb_count; ++i) {
    run = random() % 3 == 0 ? ~run : run;
    out.set_limb(i, runs ? (random() % 8 == 0 ? run << (random() % 32) : run) : static_cast<std::uint32_t>(random()));
  }
  out >>= random() % 3 == 0 ? random() % N : 0;
  return out;
}

struct division {
  reloco::string_view number;
  reloco::string_view by;
  reloco::string_view quotient;
  reloco::string_view rest;
};

TEST(BigUint, DividesAsPython) {
  // the last four need Knuth's rare step, where the digit was still one too many
  const reloco::array<division, 18> all{
      {division{"87b0b125ec1d7da0a6eb8c9ebd69fe29d76d4330f1446beab0c11fdecb91ce375bc8fbbcbde5c0994164d8399f767c45",
                "d7210dff", "a17812dcf09b587a4629de7f74aa183c9267cba895cb3cf2131045dd703e82d6ef8793a5c80424a46b6a2678",
                "7f4e12bd"},
       division{"fffff8000000000000000000000000001ffffffffffffffe000001fffffffffffffffffff", "80000000",
                "1fffff0000000000000000000000000003ffffffffffffffc000003fffffffffff", "7fffffff"},
       division{"f7f35634f0e3cd972e81d66d346c6e2ba02fdaa1ad864c44e049548e8a0a8c9632ea6928f6236bf2504b74ba4a0fe75d",
                "1f7108e96f770c226", "7e2d62c81c02f4ae463b09589f6c485366cb14524b9cd71124e870ebbfeccea66abf197b9fae9a54",
                "11e4da4dbb47156e5"},
       division{"fffffffffffffffffffffffffffffffffffffffefffffffffff000000000000000000000000000fffffffffffe000000",
                "ffffffff", "100000001000000010000000100000000ffffffffffffffffffefffffffefffffffeffffffff000fffff000ff",
                "fdf000ff"},
       division{"1e782196324f3e81f453324ef486ab739faba8272e50bd4eb52fa53c0bf64ef773ec28d00252f615d75b1e249419cf4d",
                "1d1ca4dc4edfde416", "10befaeff5ecfecf5b5433ae7accc410fd51e8eb4b11c017fe0067e143d1e1854238dbaf8b740a8d",
                "1c5f228744862532f"},
       division{"7c00000000000000000000000003ffff800000000000000000001ffffffffffffffffff", "ffffffff",
                "7c0000007c0000007c0000007c03fffffc03fffffc03fffffc041ffffc041ff", "ffc041fe"},
       division{"b057c1627cf7fcf6f5cb2afc741b324d85ae8770f9dba1db2b56955dda2d3b3d9ed2aa0cffd21f09ec08693c7401f5ce",
                "785737974a807546462731417aa286ac", "17722072ac3868251016129ca3e302d172d5e67f731d3c57e99be660907985b36",
                "7aed6f0f21b0fba56ff389a25ba6986"},
       division{"fffe000000000000000000000000000000000ffffff000000001ffffffffffffffff000000000000000",
                "fffffffffffffffe00000000", "fffe000000000001fffc000000000003fff80ffffff00007fff21fffffe",
                "fffe33fffffc00000000"},
       division{"abf0ca69536e816b402d5ebbc61251908c07985b796bfa0002f6f33dda1101aa94a6300c2dbbf762a6523995570f0cbe",
                "d111eb3749f088d476832b62", "d28940bd523b4565f5996530a4689a6b0aa78857633fd5fa6d2cb4000677607799495452",
                "a5d94ada4d2a93c165dcff5a"},
       division{"7ffffffffffe00000000000fffffffffffff80000000000000000000000000000000000000000000", "3ffff",
                "2000080001ff807fe01ff80bfe02ff80bfe00ff803fe00ff803fe00ff803fe00ff803fe00ff8", "ff8"},
       division{"aa61e4888436682694b24700efac6de6c7c66f539de552dd2bfcd6866aa87c09baf87131abbd5e94b83d5f7b142ea4cd",
                "45a309b1a6ddfc1c08c6530cc38d9f07119fad3bf44d7b8661", "2725cb15428e815e4eec07f41bde975c5ba94bccf3599d5",
                "dd7a1e1befbbfe8ef55aa99566e0e8072c829cb708802dd18"},
       division{"f000000000000007fffff80000001ffffffffffffffffffffffffffffff00000000007fffffffffff800000000000000",
                "7fffffffff000000000000000000000", "1e000000003c000100007700020004ee00040009dc00080013b800100025700020",
                "25f0001fffffff800000000000000"},
       division{"28226f9c24617bfa77ac435f5e93cc5789d3a4b7a46d8bd9905d11ddd0201a4168c422a76b4a439921109d0dd18aa866",
                "9b220b2d2df7cea56e32fbfa70f50be2717a1eb92d9059129e", "423ad8338c66abc76e8abc724167323fa9c1feb135bb5d",
                "87de0d47bb3f569e26024ea12b78f0157fefaefffb37df7b00"},
       division{"fff80000000001ffffffffffffffffffffffffffffffffffffe0000000000000007fffffffffffc00000000000007fff",
                "fffffffffffffffffffffffffffffffffff81ffffffffffffc", "fff800000000020000000000000000000007dfc1000000",
                "139fe000000000080080003e020fdfc000001f7f04007fff"},
       division{"3ded97f880000000000000001e5a9228", "80000000000000005f2a14ef", "7bdb2ff0", "7fffffffd1f54d1f6f9a1118"},
       division{"212d297b00000000000000000fb8e57900000000", "800000000000000064158953", "425a52f5ffffffff",
                "660f22974fdc59b764158953"},
       division{"2890e77d00000000000000003602afc00000000000000000", "80000000000000007ebc3692",
                "5121cef9ffffffffafab6c03", "4379e92c27c4b012db3fc44a"},
       division{"37162b7e80000000000000003f48e981000000000000000000000000", "800000000000000053cf5c6c",
                "6e2c56fcffffffffb7dcc456ef7c958a", "179ddae0265ce309891d51c8"}}};
  for (const division &d : all) {
    auto n = hex<384>(d.number);
    big_uint<384> q;
    ASSERT_TRUE(n.divide(hex<384>(d.by), q).has_value());
    EXPECT_EQ(hex(q), std::string_view(d.quotient));
    EXPECT_EQ(hex(n), std::string_view(d.rest));
  }
}

template <std::size_t N, std::size_t E>
void check_power(reloco::string_view a, reloco::string_view e, reloco::string_view m, const std::string &expected) {
  montgomery<N> mod;
  ASSERT_TRUE(mod.set_modulus(hex<N>(m)).has_value());
  big_uint<N> x;
  big_uint<N> y;
  big_uint<N> scratch;
  mod.enter(hex<N>(a), x);
  mod.power(x, hex<E>(e), y, scratch);
  mod.leave(y, x);
  EXPECT_EQ(hex(x), expected);
}

TEST(BigUint, PowersAsPython) {
  check_power<256, 128>("c2a97ce20423e5e21e40fa8ce51ee6ffbe54430ce172eb9f9a962848dd0d2149", "84847ec0e4cfa01162043a7e2",
                        "a516a27384aa0116798171f9fe1362ae9ba859ef7e0502c84b0e62be492582c1",
                        "4947f40aa1f03257a4ff851ff186751b9da44850f3aca86230cfa4965d852e0b");
  check_power<384, 128>(
      "e35012c71b8bb700eaa48aedaf8c30a074a319dc8da05d44409eca5900b9deaf095367c221ea2f04973efa14d0090a86",
      "30f1209f8babefb1affacc99",
      "beb9722bae87eb6f5c6d13a1598a2ea576dec5ce06d04b9087a565a4bb34e7074bfc89839d1305f5560c117eb54146ed",
      "ab160afb99858b6e66f3d8367cc9b6f3a506ae3645ce1c29ca8f534f62c51cb68ae3373e6d2806b5e8dc66e31dc91ebe");
  check_power<384, 128>(
      "6ecd4c51c76c6515b1d2b6ae00d372e6d6165b4e4dbc03c210e8eef3c2192e41d47c6c29770fc9de4be40e2fe61e2017",
      "ca5fd2fec494ef5af950554f8", "649b8385312da163580aead0f8064514f4279c8c49062ae5e51d758e8c7e9662ca3dbd34bed",
      "4008ed003d53dbc78602859059259c8bcaceace9e6ad8eb9c88f060cf051ece3234d94e3edc");
  check_power<2048, 128>(
      "5f07e388dd0e82233c02f833cedafa3a223f7633f9a0594d8459d49e488fab7dc025eb90d525cb1041129cc93c5265e6"
      "8d3a97b5102cf77f436423243878a0819ef1d9788cc52c868e0d53f3f12501d9e911738d4a4cf15e817effd8ad8df1c8"
      "a19fe31a9192edbb26af17c14b730c46b28202512363325f0e45b65dea2ffeb15fcb740ea7f9c1adf04406ef5a789cbb"
      "7d55197d7d4c2fe899a7dcd1af7b62455087a27e1768774c6e81f549028d52522263a3b69fac19b8e0e290ce66061874"
      "be09d6a41e4c73df9343f55b9233d3f60ebc557247a5968c126ed9a6bedacbe961133069a903a2561bb3f5bd8e35f901"
      "0b26efff369043d59f55eff41135d98c",
      "10001",
      "a94315eacd5380da69f7b9c02f6ee85d9c5110712edeb6cd2654b4ad701ed40ceb01e7ddb4ad99794ae0d0b1fe7a436f"
      "2276d780e514a97ab662b0351c74b6bff3c6544cd3089014a54f0c369d53827c381f98691f52c148d7916ac11f95817d"
      "0c843f2b7c97c9f5b384ffaf67bf02a8ff92d93f1196a010fa8b2a4a6de8f9c1b8fc388f5542de9d068aa9f1f131cd29"
      "a9e1c814101b5dfdcab0294c15cf6af5d1d0e5364467893c3ae28acdbb8deb7e1183ed800c6e0a5bcfd3a28f8a999938"
      "95fa699b6cf18ca8274d982589b6bf9054ab2e28f91167e37f681505e38130848c918311b1fac6447a793fbe2a5ae45f"
      "2486f35e4f9a7669e922098f78f2762f",
      "802835ac57da9c999310aa65dfacbf5ad59ff46faf5aced64aeb5bf22eb1b78ea74771b206355406b408683ca24d48d2"
      "4d4e46e99cf5fa110e9b0c6a0d19f41e297ad06126c7bf048cc32bc84f450c669b506727cf9bedf597e7934bc2c92f06"
      "d5e7f02c3e2cff03c66f24060689d00d589d538535db52bfbbca69e12c6ac0b355e9237dae8ae9fdb41326d94e644a36"
      "6892df80d4925a61f216e62ff73adf61c002874bb8d976b64009f92f9ad8f6aa85fb000788cf33e22aa932795dc8e07e"
      "ce67694f7676d966b7a356d3dcfdc879362de9ac273eb742ec1483d810d82fe9c8bffa934c28a0dc706e83be125b9c2d"
      "5155466ba7a731e1d94eb595a41dcfa9");
}

TEST(BigUint, Text) {
  EXPECT_EQ(decimal(big_uint<32>()), "0");
  EXPECT_EQ(decimal(big_uint<32>(4294967295U)), "4294967295");
  EXPECT_EQ(decimal(big_uint<64>(1000000000U)), "1000000000");
  EXPECT_EQ(decimal(big_uint<64>(~std::uint64_t{0})), "18446744073709551615");
  const std::string most = "115792089237316195423570985008687907853269984665640564039457584007913129639935";
  big_uint<256> v;
  ASSERT_TRUE(v.read_decimal(most.c_str()).has_value());
  EXPECT_EQ(hex(v), std::string(64, 'f'));
  EXPECT_EQ(decimal(v), most);
  EXPECT_EQ(v.read_decimal("115792089237316195423570985008687907853269984665640564039457584007913129639936").error(),
            error::out_of_range);
  EXPECT_EQ(v.read_decimal("").error(), error::invalid_argument);
  EXPECT_EQ(v.read_decimal("12a").error(), error::invalid_argument);
  EXPECT_EQ(v.read_decimal("-1").error(), error::invalid_argument);
  EXPECT_EQ(v.read_hex("0x1").error(), error::invalid_argument);
  EXPECT_TRUE(v.read_hex(std::string(100, '0').c_str()).has_value());
  EXPECT_EQ(v.read_hex(("1" + std::string(64, '0')).c_str()).error(), error::out_of_range);
  EXPECT_EQ(hex(hex<64>("00aBcDeF0123")), "abcdef0123");
  reloco::array<char, 4> small{};
  EXPECT_EQ(big_uint<32>(12345U).write_decimal(small.as_span()).error(), error::capacity_exceeded);
  EXPECT_EQ(big_uint<32>(0x12345U).write_hex(small.as_span()).error(), error::capacity_exceeded);
}

TEST(BigUint, Bytes) {
  reloco::array<std::byte, 6> bytes{std::byte{0}, std::byte{0}, std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
  big_uint<32> v;
  ASSERT_TRUE(v.read_be(bytes.as_span()).has_value());
  EXPECT_EQ(v, big_uint<32>(0x01020304U));
  EXPECT_EQ(v.read_le(bytes.as_span()).error(), error::out_of_range);
  big_uint<64> w;
  ASSERT_TRUE(w.read_le(bytes.as_span()).has_value());
  EXPECT_EQ(hex(w), "40302010000");
  reloco::array<std::byte, 6> out{};
  ASSERT_TRUE(w.write_le(out.as_span()).has_value());
  EXPECT_EQ(out, bytes);
  ASSERT_TRUE(big_uint<32>(0x01020304U).write_be(out.as_span()).has_value());
  EXPECT_EQ(out, bytes);
  EXPECT_EQ(w.write_be(out.as_span().first(5)).error(), error::out_of_range);
  EXPECT_EQ(w.write_le(out.as_span().first(5)).error(), error::out_of_range);
}

TEST(BigUint, CarriesAndShifts) {
  auto v = hex<96>("ffffffffffffffffffffffff");
  EXPECT_TRUE(v.add(1U));
  EXPECT_TRUE(v.is_zero());
  EXPECT_TRUE(v.subtract(1U));
  EXPECT_EQ(v.bit_length(), 96U);
  EXPECT_TRUE(v.add(big_uint<96>(v)));
  EXPECT_EQ(hex(v), "fffffffffffffffffffffffe");
  EXPECT_FALSE(v.subtract(hex<96>("fffffffffffffffffffffffd")));
  EXPECT_EQ(v, big_uint<96>(1U));
  EXPECT_TRUE(v.subtract(big_uint<96>(2U)));
  EXPECT_EQ(v.multiply(16), 15U);
  EXPECT_EQ(hex(v), "fffffffffffffffffffffff0");
  v <<= 40;
  EXPECT_EQ(hex(v), "fffffffffffff00000000000");
  v >>= 45;
  EXPECT_EQ(hex(v), "7ffffffffffff");
  v <<= 96;
  EXPECT_TRUE(v.is_zero());
  v.set_bit(95);
  v >>= 95;
  EXPECT_EQ(v, big_uint<96>(1U));
  v >>= 1000;
  EXPECT_TRUE(v.is_zero());

  big_uint<32> narrow;
  EXPECT_TRUE(narrow.assign(big_uint<96>(7U)));
  EXPECT_EQ(narrow, big_uint<32>(7U));
  EXPECT_FALSE(narrow.assign(hex<96>("100000001")));
  EXPECT_EQ(narrow, big_uint<32>(1U));
  EXPECT_GT(hex<96>("100000000").compare(big_uint<32>(5U)), 0);
  EXPECT_LT(big_uint<32>(5U).compare(hex<96>("100000000")), 0);
}

TEST(BigUint, DivisionUndoesMultiplication) {
  std::mt19937 random(7);
  for (int i = 0; i < 20'000; ++i) {
    const auto n = any<256>(random);
    const auto d = any<160>(random);
    auto rest = n;
    big_uint<256> q;
    if (d.is_zero()) {
      EXPECT_EQ(rest.divide(d, q).error(), error::division_by_zero);
      continue;
    }
    ASSERT_TRUE(rest.divide(d, q).has_value());
    ASSERT_LT(rest.compare(d), 0);
    big_uint<416> back;
    big_uint<416> wide_rest;
    reloco::multiply(q, d, back);
    ASSERT_TRUE(wide_rest.assign(rest));
    ASSERT_FALSE(back.add(wide_rest));
    ASSERT_EQ(back.compare(n), 0) << hex(n) << " / " << hex(d);
  }
  auto rest = hex<64>("123456789abcdef");
  big_uint<64> q;
  ASSERT_TRUE(rest.divide(hex<256>("10000000000000000"), q).has_value()); // by one with more digits
  EXPECT_TRUE(q.is_zero());
  EXPECT_EQ(hex(rest), "123456789abcdef");
}

/** As the montgomery class has it, by long division. */
template <std::size_t N> void check_modular(const big_uint<N> &m, const big_uint<N> &a, const big_uint<N> &b) {
  montgomery<N> mod;
  ASSERT_TRUE(mod.set_modulus(m).has_value());
  big_uint<N> am;
  big_uint<N> bm;
  mod.enter(a, am);
  mod.enter(b, bm);
  big_uint<N> pm;
  mod.multiply(am, bm, pm);
  big_uint<N> product;
  mod.leave(pm, product);
  big_uint<2 * N> all;
  big_uint<2 * N> unused;
  reloco::multiply(a, b, all);
  ASSERT_TRUE(all.divide(m, unused).has_value());
  ASSERT_EQ(product.compare(all), 0) << hex(m);

  // (a + b) * 2 - b - a = a + b
  auto sum = am;
  mod.add(sum, bm);
  auto other = sum;
  mod.double_it(other);
  mod.subtract(other, bm);
  mod.subtract(other, am);
  ASSERT_EQ(other, sum);
  ASSERT_LT(sum, m);
  mod.leave(mod.one(), product);
  ASSERT_EQ(product, big_uint<N>(1U));
}

TEST(BigUint, Montgomery) {
  std::mt19937 random(11);
  for (int i = 0; i < 3'000; ++i) {
    auto m = any<128>(random);
    m.set_bit(0);
    if (m == big_uint<128>(1U)) {
      continue;
    }
    check_modular(m, any<128>(random), any<128>(random));
  }
  const auto most = hex<64>("ffffffffffffffff");
  check_modular(most, most, most);
  check_modular(big_uint<64>(3U), most, most);
  check_modular(big_uint<32>(0xFFFFFFFFU), big_uint<32>(0xFFFFFFFEU), big_uint<32>(0xFFFFFFFEU));

  montgomery<64> mod;
  EXPECT_EQ(mod.set_modulus(big_uint<64>()).error(), error::invalid_argument);
  EXPECT_EQ(mod.set_modulus(big_uint<64>(1U)).error(), error::invalid_argument);
  EXPECT_EQ(mod.set_modulus(big_uint<64>(10U)).error(), error::invalid_argument);
}

} // namespace
