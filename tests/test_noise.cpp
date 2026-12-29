// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// noise.hpp, with the crypto library that RELOCO_CRYPTO_* names, if any.

// CommonCrypto and CNG have no X25519, so there is nothing to test with these.
#if !defined(RELOCO_CRYPTO_COMMONCRYPTO) && !defined(RELOCO_CRYPTO_CNG)

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/hex.hpp>
#include <reloco/noise.hpp>

#include <string>
#include <vector>

namespace {

using reloco::error;
using reloco::noise_handshake;
using reloco::noise_options;
using reloco::noise_role;
using reloco::noise_session;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reloco::x25519;
using bytes = std::vector<std::byte>;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes unhex(string_view text) {
  bytes out(text.size() / 2);
  EXPECT_TRUE(reloco::hex_decode(text, room(out)));
  return out;
}
std::string str(span<const std::byte> s) {
  std::string out;
  for (const std::byte b : s) {
    out += std::to_integer<char>(b);
  }
  return out;
}
template <typename T> error error_of(const result<T> &r) {
  error out{};
  if (!r) {
    out = r.error();
  }
  return out;
}

// What all these vectors of the cacophony project have (github.com/haskell-cryptography/cacophony, vectors).
constexpr string_view initiator_secret = "e61ef9919cde45dd5f82166404bd08e38bceb5dfdfded0a34c8df7ed542214d1";
constexpr string_view responder_secret = "4a3acbfdb163dec651dfa3194dece676d437029c62a408b4c5ea9114246e4893";
constexpr string_view initiator_random = "893e28b9dc6ca8d611ab664754b8ceb7bac5117349a4439a6b0569da977c464a";
constexpr string_view responder_random = "bbdb4cdbd309f1a1f2e1456967fe288cadd6f712d65dc7b7793d5e63da6b375b";
constexpr string_view shared_psk = "This is my Austrian perspective!";
constexpr reloco::array<string_view, 6> payloads{{"Ludwig von Mises", "Murray Rothbard", "F. A. Hayek", "Carl Menger",
                                                  "Jean-Baptiste Say", "Eugen B\xF6hm von Bawerk"}};

struct RELOCO_POINTER sample {
  string_view pattern;
  bool aes;
  string_view hash;     ///< Of the handshake.
  string_view messages; ///< SHA-256 of all messages, one behind the other.
};
constexpr reloco::array<sample, 72> samples{{
    {"NN", true, "6301958d25cd7d1ffe6ad7d0ca2ad284b4e478d9acd9198f7750432d225043d0",
     "526daba94e05b56462601d3b1ee03a77859557e9a8217a19322ce1cae2d979ee"},
    {"NN", false, "9223fec1b892ec9d0dc2fb3bbeb261f170d1ea679f9c44ccf34aa131b4f5d97e",
     "e02884a72c77e3d2f689d3018780d8c9ccc0e4d20ec13920cf48acab6701886d"},
    {"KN", true, "a89b3209b5f21864f2e5320642d438adba7c60bf9137a899106c18215c878b48",
     "420d75e063df378b168bf800e14c7d7f628ed1843e2eaebec9f50eee27ea6fd7"},
    {"KN", false, "ad54d8295f1c0edeb777a54cc3f11c8d47a52a768e95ec07fdec2157186d8a6f",
     "a04db67765bd8911f862aae832ccf8490e5b7449112d226f524011471c03a913"},
    {"NK", true, "f8a87aa8add4fea6e33365b89637486c2f6564546ce29d1df9ce9abf78c507d7",
     "87f59edadd0f20a2274cdd646dda5792699d6a5bd9c799eef3166d2f3b874461"},
    {"NK", false, "2efa38a9c7c93ac98f3a097af25c2f58b9e7673787717bc27e98827118c2c1a5",
     "55ed037f1aeda4f156fc4254e077d4f99caf6d4af611ca972c6eec72152c79fc"},
    {"KK", true, "c03693acd830588fac76dd414c9e100e8c601d27511de855100239f7705fa3f2",
     "07428aed7f0c9cb06e8ac8d4fda9569638a9c875542eaf9c7e16c45b25ad0ae6"},
    {"KK", false, "24c6b51ecb76277140ca018b5985bc9f03de321dae2d34dcae433dafef0131d9",
     "528e3cbcb72df75ce3671abd79d7dbb283bb7dc2b023397f503f155a454747b6"},
    {"NX", true, "3011330d120f21c20d157acf436e8ae24828bee5376bc97108575beb04563b45",
     "dd7e137a942d23a633f4b58ac47b509276f21b8500714863749f81efe1f0f11f"},
    {"NX", false, "6959d38aed4b70824a50c722b47c07e00e88eb3eb14f351c11cbee4f56dac33b",
     "b008980d063e498527c52120d54428890c8c838b30761f5af53334a67e429291"},
    {"KX", true, "3c6a56a8e3bb67120369557545f8133dd78a70185d5e0f03fd4a04c868c3293b",
     "e5910498484269a3479db2ee2bb3380cf7ff2cf992e9ea98a5c598582862e74c"},
    {"KX", false, "c19eadd0f8d8522be26697831dc1aa24832dd6ed448bbd5c838e5085507f0fe1",
     "fdd592ab8d4d7be2b9a96dae6e5c627d9cd787fe20b53b1bc3479e0c83b59946"},
    {"XN", true, "ea857410640563bf41a6f634ff0a10d53cea36c7c66acb2c48fed81f451968aa",
     "f363a3af39b80c2fb97bf8f710f0bd19f306f4a57aed0fa20af151ba3a2bb318"},
    {"XN", false, "3e9a5237b8680385267a50da8ecaa453d59509e21cc4f392988514d182a63691",
     "7b5cfc880be5875a554f9990eef8c0e21e11eb656e635b8c4d3ef77c5a0c0f7f"},
    {"IN", true, "7bcab21e118355452f104373e6e92d151122c23688ca5ce9fd24f7f6fe0f8190",
     "8d665590b983fe18269721b6ba6fe3ddaad3d09656d4e6826fe3b1c5b33108b3"},
    {"IN", false, "158e0eacd5ea04ec3802b531dc7ad64f55ef7fa8fad6300eb6d21b70fcc65fef",
     "3e6534b58d545eccd01eb45d2816cbb1520a009def110c30bc88430d4874d08d"},
    {"XK", true, "4f5a40e425d3adcdb2c715d988e4ef8763ed0f8aa0fe78e2d2879d71b2d38186",
     "0257fcc61f79149beecc8d37c9068e5ec4c2c692eec59e7143f72845468fd3a3"},
    {"XK", false, "cefffc5d1074126cc980ebfe902587ff36ba61dc77d4447ebe0f96dc22ae59d7",
     "0198173b6a41509ec8b5e6d27a207a3094de56bbd2b38e3ec9cebf21f5eb7d1b"},
    {"IK", true, "669c8640d9e42a3cda2f232f78597ceefb01daa6e3df81181ccce6fc6b5026bf",
     "3a33cb7197ea24e3d622be8945b3c8a9a882d59b31517bec5cbeab0004a84b74"},
    {"IK", false, "0b0f68fb0c27e03ce9b97565995ed4838cc0581b762ef72b062f6a546419fad7",
     "b424c09721051ed808d2665e9be55ad3c197fac5d655e69b044b6f009593b12e"},
    {"XX", true, "1b7aefb1125762aa21a252890d00af54519638b76437444538f9a52f21e2e0dc",
     "459938ffdde4b861b1e1e725146c34bd09295c8b69acee0abbbd0ec5cfe0f6a3"},
    {"XX", false, "c8e5f64e846193be2a834104c2a009868d6c9f3bd3c186299888b488b2f1f58e",
     "520b58894900da16ca23725386258bf27a0c38b5b49caba1ac479837de975349"},
    {"IX", true, "a59954350219531eec9452c90afca10db17192bbd066a936c89f81490a77ba05",
     "3ad618024fa8fbab8dfcf4c4dbe893259aa8c50e720bb95497f1b3d49ba97d1d"},
    {"IX", false, "c95696b7e335ad2ef3b5a35cb407b40c6376ee4f39c4619ffa37929b6dd8026d",
     "be80dddd60eb237c88b254bdbb4401243fb89995cdfb8dbc3818628c63cb60d6"},
    {"N", true, "a0ade8324bb678105734fd68f9968c4045f993547de138803ab5aa8e7169b53b",
     "12e2cab642218ede4bbceb7037c9892d74dd0f3a0b99ec9e4fb16257c06b7920"},
    {"N", false, "6497ab83a10e5d03b42e6f770738f62f91584b0b589380fddff642b141af56b6",
     "dff309a2c240c7d0c54e06b6d24b71a2b29a73ed0f28d594d86cd76084e6cc0a"},
    {"K", true, "9b20b0e928f41c5307c239deaa547f0d1f3d8779bd7c896dcf8e8834a7ae892c",
     "9118cdd4603c9007fa4baf20ff5059246cce0e2b99c460ca23cfe582b51ad403"},
    {"K", false, "915e6abc619b45fbdda6e1a72b2b99d586f0457a0cc370823ff2af2cfa8c0ce7",
     "6f2e1917ede3e2092b523694f376371a8b29eb590820d4992788944cc14d942e"},
    {"X", true, "e761ec4e29a2d951745dcad46b28d1211c550bdd94042500f51dd4d789e456b0",
     "c250e63e98cee43f3c6d44372c600740ede0dcb32a04e712cf815b2a19c58a59"},
    {"X", false, "e6adfaa886b76b16b2aa79c54434c77fed488c8aa66d2c545608f4352f70f664",
     "d100cc2b9ff9b4c88fb839beca369d6e2bbcc041437c49ce180fa943db092aee"},
    {"NNpsk0", true, "9f3b1f9afd7767767b5b9d1069844a6154fdbdcc36dfb3e31c0fffc5c973d530",
     "222d32d04a5e6727a65c105d1028acc1dd0fe64423ffedefd26b733f8aee4ce5"},
    {"NNpsk0", false, "f4d03dc34495c95729ea6de9e1b59004b59733102488b3e24bc441e0be208eaf",
     "fd52e77f2d3e790349a3ba8de9dc9761db472ed4559ba7da6afa979ec99d6c9b"},
    {"NNpsk2", true, "dcc300b6aeb3a6876515bb0544fd994f1427bbe1b584ecf9b1e287dcb5051734",
     "e10acaee7a711e93370c73683d1fd39c80a6da94900bc803c46516cb7392cfec"},
    {"NNpsk2", false, "bb9704f2303bd8b98b40fdb2ee50c2a9a46d7d20ea4d0949ae3094e376b29b1c",
     "dadc68f46765bc7c1756d9a53b16889543cc83fcd664d3ebcdaa1f3dd6890ce2"},
    {"NKpsk0", true, "c9855b6c52aeba6b7d07097d260e058ea90e85fa810c0c3e2ec3869f3f4319c9",
     "220ee93dacc54dc3b1ac5946a4d4733850b998d7f4b894327ae0369644177c8b"},
    {"NKpsk0", false, "1609ef057bdd62c752b5960546a255a78aebff08c5f07ef2adaa1db8350e7077",
     "c29455d982dbb873e4e3384e2d1a048fb8a80d4a726e58c6f3d19ad0ba5dc570"},
    {"NKpsk2", true, "7a637696770a0ceda501798a4f1bd6608e60a78d774e84b4e125ee8fb26bc913",
     "bbacc74eba987351fa6b1484d7960b39f3aa6c141c416eb38651818b3c95c53c"},
    {"NKpsk2", false, "5a0c1a79a0b863fe5d000e829b7e4ffc76200e5c08082d4494968e3f47d0ff61",
     "ea4f47861172c02954bdb2ff75e4e406c6e6878cf968870e0766de476fc0db08"},
    {"NXpsk2", true, "6ef73347bebab85e878242e7b4a676d34b65220433390ba98d42a8582394555a",
     "aa58cd817029dfb1fb99acaae4f73ce7d8dc14705c003c645a77133add03b993"},
    {"NXpsk2", false, "74e26875dcebc377c4b5c6c2b5a4373de697cc6741a1c80fed99d87734c0c963",
     "8fb1b1c622ba69ede5936d6c1721ddeff8df0d4b9cff3a94872ff5acd9160742"},
    {"XNpsk3", true, "cbc84e0b23c6a769fffe6cf03f1ee8e767384f38364ff22deffdecbcae02da8f",
     "c0eda87a21ccc0adeff81aa5cbdaba6a8f42963956dcc4990ead44e75fc2ec3a"},
    {"XNpsk3", false, "8b20c9e687e3a40f8669457a82ed091cdd51c82fb7e8529e8fe905c073b67ca5",
     "a89b6a35a61b1f406191115cbc2cae56b86a7030f1250af8eb576bf221d5edcb"},
    {"XKpsk3", true, "7d896ec6c2df47dfc0018daf83e13a3de26864da2d7a83c80a14866400af2686",
     "ff06e05ad96e54b6bc30edcd5fe06127fba0c5bf10553d9f18a067ef007c9ea1"},
    {"XKpsk3", false, "2474cc7525e37a139f3f2d82cefa382b6844f36a8c179c3c057bc2b8bc171454",
     "037550450ae6cd3ffad04831d78e5c62f79d893b31a1190893851a4e7bbd0e46"},
    {"XXpsk3", true, "033c8317037cb66a83308d5ae57ebbbea254e7ef2267f296c40baa4beaae4fcc",
     "5d229777740dfbae7a94b34a3e07031fb047fe452bc8075c9cc4281720e85232"},
    {"XXpsk3", false, "a477edf6a131bbdb54707f6ea30eab6cd935d9b560f0e5fd1f053a95a99669fb",
     "19b7f9cf04475e99c9b8991a06b12044c9eddeba2a93a9d649b8fb8390da8186"},
    {"KNpsk0", true, "c00c866735dd2199539304d8835efd4a1308b9c6985d7806b5727c30a0adcdfb",
     "8ce2e10ac5288b2b35f8c6f77252b2f8dcc5ab7a2ca06d8ed2dc1c11f495e4c9"},
    {"KNpsk0", false, "6666957c410fa2026336015177f44403bd7c5fd95a9fcf73b0f927d9414a5e13",
     "ee857075f201e07e8e700457196e819d70ca22988bc8b8f738e2ed518b98d731"},
    {"KNpsk2", true, "43ad70ccf3ff0c9b720881fab3fadf7928ea57604033e5ffcb41465831d009bc",
     "05ab06f505a1f0d4a545ad75052189f9846e0cb4876441b38f0c60e0e07317dd"},
    {"KNpsk2", false, "8c6a4b1e13ca969ad52d5ac54b1e4633e221c37fe4cda6f5575a0b477127380f",
     "7fad97fffb445524e69ac484fb73231ce5bbc7c52e63ab72f7635adaa38a6304"},
    {"KKpsk0", true, "574508da75f9e5a1c25707190adc49e63c754ec27a4183d9e6acc312e076613a",
     "7f367ba6f99c4aadebccfa2aaf246724f32438ea29ec8d7d1004ddee231e8abe"},
    {"KKpsk0", false, "32afcdbb63cf90f25409090bc11f7546c534dfb03f37c1626a0cf758881e746f",
     "2715a64d6159913d7310bb9783942b9427757d6040d17c0be1e2c308d5d746c0"},
    {"KKpsk2", true, "1d2be5b73c43962fa87db816e6b5a73a0d67053e29b3d89fcee6ae299b5a5c1f",
     "9eebe0b08a4a783019ecabe63ab25e521351f67a8de12851028c11045551ef20"},
    {"KKpsk2", false, "7f3c5fdcdd3767e2835473a2683971490339f5bbeee82c3690bc606e14db70ed",
     "b5ce140096ff90013bd0410fa9174deb552a94cdce51a09d081df68acee399b1"},
    {"KXpsk2", true, "45b39e85f9549e2a06d990d6774e5ce96ca9fa7e10d37ee67acab984892700ee",
     "226841df46abdf9c00e00c98decc63f123a855e3945132a7e9f2545d9c681296"},
    {"KXpsk2", false, "d6916d67b733461179fca16e3be361ed41a0864388064937cf250f782d6d2882",
     "8677e4e0319b7f58981038832902041d694f7b0a9c85743e59b365e2650ea77b"},
    {"INpsk1", true, "53e2bb6a0a7f747063cefef51a2c5ed1e34ab0a563e55d54180763e2a5100ef2",
     "55fafef220a3f30002305a37582b627cdad52f3677ef5c1fa974b8b5e45a827a"},
    {"INpsk1", false, "3e6f686946e3e18fc73bc6e5d197f5469ba3f005f98560e4e2db47db0904c2dd",
     "8f5d9327d52f9a1e0fbe4b42cd3a8f2cbc2147ce3118d9339bcd2f281f995f4b"},
    {"INpsk2", true, "20c36eefb7f047e2acbad82d66cec6afbd14b4f95fcb191a985c14da25a7a7e1",
     "acf8e037080b5f8977150f3b1643d31d448c4de4a2b4c9061ecb4fd32d0b3f18"},
    {"INpsk2", false, "098bb714ddb61fd4321e37d08b4967dcaee6bc85ef0a2843060929015e3088a5",
     "37a486776b2d4912820d64618950c641b1ca964c8e2a067ac4f0d8c397896910"},
    {"IKpsk1", true, "60b2cc6a78e5c5170469bf6be88f6f083363113fe4216b791f04c79659884185",
     "93404e8d7e2e8753a213b0a7a98ec18cf2823ca1c0d20d3618ee4cf0f79ba690"},
    {"IKpsk1", false, "3ad252ed6f724c52da3450383b7d8b806c183e1ef157bbe0465ad24997ec4717",
     "20e6e30504052bff1ac6c2aeccee7ea3c7113ef3277b96ea53835587505ae720"},
    {"IKpsk2", true, "48c3f1eb397c797af6b139032c6074cb41282ff033ee25d5aee4a4badd3a2c3f",
     "048ef2c23686cbeeead67c85158748f11d616f59b844d6667ba7309f6a421662"},
    {"IKpsk2", false, "8310f86394dc0dabb40beb8210031556db4403ab1202db7034c526232147a700",
     "361b061ce13b8c081f15469d031eb1427ca8fbc42d9cb0dda418c000508a0449"},
    {"IXpsk2", true, "08828c700999da6ff082b66b995d22c7abd22eb9d5accc9b317825821c3b66c4",
     "5518e637f9b9bcdab21dfc46a2a0438de37c636ce53222fca5e85a2264cb7c39"},
    {"IXpsk2", false, "0e10c507d5006d1a7724c64777a8452bbc752bb5da5934c327206145788b38ab",
     "c39e75a2e7d9e77e8965570c73209447454648a1854b0bf1f05658cd33f8d9c2"},
    {"Npsk0", true, "09ac0f93b0456373d8132432acb58a2a19ddf1d8aa47d78178e8a768a3ef1d50",
     "e479e34ce96072cf6edd3c04342807196b6f53ebf1230d53c2ebe3abbc134965"},
    {"Npsk0", false, "ee775949deda7ae61c3bd3b400b71eb303cf74c532321d5931c565c58de24f09",
     "20690853910affb9a6f2945bf1a3a4fec699119bee4055c327688b91e53e73d6"},
    {"Kpsk0", true, "c2d6b144a833c8f5f91736824f28d39eef66052e2ef87b3e5d0aed6f588a0dda",
     "af6b33d4607162db42c47b4fb7b2165f80536befc4414f14fccaedd3b34be278"},
    {"Kpsk0", false, "4f1546b23d5596e8033d1d8349a2aef682b5107f3ecd1a34c883ee3f43460748",
     "a9c05b1bcb5eae2c08a1fb94831f07e5a0a352b78a9f0789dceb15f9503ea0eb"},
    {"Xpsk1", true, "7be599ee12ad2254bc37f165b1e7376b10d360d68ed39c570dc2e67992ed5fa7",
     "f290473ee3d085c33bdc64e14724812b405aa211cf8d22482e0f4345469e1042"},
    {"Xpsk1", false, "15bd72b990b7f9a62c0cbe779a6199d51d837541335a26d61d86722fd1048ec9",
     "edd04111489a36fbf50befeaec79ed22e257e7a9abd48501af5952289c54e6d8"},
}};

const bytes &secret_of(bool initiator) {
  static const bytes a = unhex(initiator_secret);
  static const bytes b = unhex(responder_secret);
  return initiator ? a : b;
}
/** The public key of one of the two. */
reloco::x25519_public_key key_of(bool initiator) {
  x25519 k(view(secret_of(initiator)));
  const auto key = k.public_key();
  EXPECT_TRUE(key);
  return key ? *key : reloco::x25519_public_key{};
}
/** Two that talk to each other. */
template <typename Aead> struct pair {
  noise_handshake<Aead> initiator;
  noise_handshake<Aead> responder;
  noise_session<Aead> initiator_session;
  noise_session<Aead> responder_session;

  void begin(string_view pattern) {
    const auto a = key_of(true);
    const auto b = key_of(false);
    noise_options options;
    options.secret = view(secret_of(true));
    options.prologue = string_view("John Galt").as_bytes();
    options.psk = pattern.find('p') == string_view::npos ? span<const std::byte>() : shared_psk.as_bytes();
    options.them = b;
    ASSERT_TRUE(initiator.begin(pattern, noise_role::initiator, options));
    options.secret = view(secret_of(false));
    options.them = a;
    ASSERT_TRUE(responder.begin(pattern, noise_role::responder, options));
  }
  /** One message of the handshake, from @p from; empty if it went wrong. */
  static bytes send(noise_handshake<Aead> &from, noise_handshake<Aead> &to, string_view random, string_view payload) {
    bytes message(payload.size() + from.overhead());
    EXPECT_EQ(from.overhead(), to.overhead());
    const auto sent = from.write(payload.as_bytes(), view(unhex(random)), room(message));
    EXPECT_TRUE(sent);
    EXPECT_EQ(sent ? sent->size() : 0, message.size());
    bytes got(payload.size());
    const auto read = to.read(view(message), room(got));
    EXPECT_TRUE(read) << reloco::error_name(error_of(read));
    EXPECT_EQ(str(view(got)), str(payload.as_bytes()));
    return message;
  }
  void split() {
    ASSERT_TRUE(initiator.finished() && responder.finished());
    ASSERT_TRUE(initiator.split(initiator_session));
    ASSERT_TRUE(responder.split(responder_session));
  }
};

template <typename Aead>
result<void> pass(noise_session<Aead> &from, noise_session<Aead> &to, bytes &message, reloco::sha256_hasher &all) {
  const auto tag = from.seal(room(message));
  if (!tag) {
    return reloco::unexpected(tag.error());
  }
  all.update(view(message)).update(tag->as_span());
  return to.open(room(message), *tag);
}

template <typename Aead> void check(const sample &s) {
  pair<Aead> two;
  two.begin(s.pattern);
  reloco::sha256_hasher all;
  bool ours = true;
  std::size_t i = 0;
  for (; !two.initiator.finished(); ++i) {
    ASSERT_LT(i, 3U);
    EXPECT_EQ(two.initiator.writes_next(), ours);
    EXPECT_EQ(two.responder.writes_next(), !ours);
    const bytes m = ours ? two.send(two.initiator, two.responder, initiator_random, payloads[i])
                         : two.send(two.responder, two.initiator, responder_random, payloads[i]);
    all.update(view(m));
    ours = !ours;
  }
  EXPECT_EQ(str(two.initiator.hash().as_span()), str(view(unhex(s.hash))));
  EXPECT_EQ(str(two.responder.hash().as_span()), str(view(unhex(s.hash))));
  two.split();
  const bool one_way = s.pattern.substr(0, s.pattern.find('p')).size() == 1;
  for (; i < payloads.size(); ++i) {
    bytes message;
    for (const std::byte b : payloads[i].as_bytes()) {
      message.push_back(b);
    }
    const auto tag = one_way || i % 2 == 0 ? pass(two.initiator_session, two.responder_session, message, all)
                                           : pass(two.responder_session, two.initiator_session, message, all);
    ASSERT_TRUE(tag);
    EXPECT_EQ(str(view(message)), str(payloads[i].as_bytes()));
  }
  const auto h = all.finish();
  ASSERT_TRUE(h);
  EXPECT_EQ(str(h->as_span()), str(view(unhex(s.messages))));
  if (one_way) {
    EXPECT_EQ(error_of(two.responder_session.seal({})), error::not_initialized);
  }
}

TEST(Noise, Vectors) {
  for (const sample &s : samples) {
    SCOPED_TRACE(str(s.pattern.as_bytes()));
    if (!s.aes) {
      check<reloco::chacha20_poly1305>(s);
    } else if constexpr (reloco::detail::aead_engine::supports(reloco::detail::aead_kind::aes_256_gcm)) {
      check<reloco::aes_256_gcm>(s);
    }
  }
}

using cipher = reloco::chacha20_poly1305;

TEST(Noise, EveryChangeIsNoticed) {
  for (const string_view pattern : {"XX", "IKpsk2", "NN", "Xpsk1"}) {
    SCOPED_TRACE(str(pattern.as_bytes()));
    pair<cipher> good;
    good.begin(pattern);
    std::vector<bytes> sent;
    for (bool ours = true; !good.initiator.finished(); ours = !ours) {
      sent.push_back(ours ? good.send(good.initiator, good.responder, initiator_random, "one")
                          : good.send(good.responder, good.initiator, responder_random, "two"));
    }
    // The responder gets the first message with one bit changed. It may take it if nothing is encrypted yet, but then
    // the next message does not fit.
    for (std::size_t i = 0; i < sent.at(0).size(); i += 5) {
      pair<cipher> p;
      p.begin(pattern);
      bytes first(sent.at(0).size());
      ASSERT_TRUE(p.initiator.write(string_view("one").as_bytes(), view(unhex(initiator_random)), room(first)));
      first.at(i) ^= std::byte{4};
      bytes out(8);
      const auto r = p.responder.read(view(first), room(out));
      if (!r) {
        EXPECT_EQ(r.error(), error::security_violation);
        EXPECT_EQ(error_of(p.responder.read(view(first), room(out))), error::invalid_state);
        continue;
      }
      ASSERT_FALSE(p.responder.finished());
      bytes second(200);
      const auto answer = p.responder.write({}, view(unhex(responder_random)), room(second));
      ASSERT_TRUE(answer);
      EXPECT_EQ(error_of(p.initiator.read(*answer, room(out))), error::security_violation) << i;
    }
  }
}

TEST(Noise, WrongUse) {
  noise_handshake<cipher> h;
  bytes out(300);
  const bytes random = unhex(initiator_random);
  EXPECT_EQ(error_of(h.write({}, view(random), room(out))), error::invalid_state);
  EXPECT_EQ(error_of(h.read({}, room(out))), error::invalid_state);
  const auto key = key_of(true);
  noise_options mine;
  mine.secret = view(secret_of(true));
  noise_options known;
  known.them = key;
  known.psk = shared_psk.as_bytes();
  noise_options all = known;
  all.secret = mine.secret;
  for (const string_view bad : {"", "ZZ", "xx", "XXpsk4", "NNpsk3", "XXpsk", "XXpsk33", "XXpsk0+psk2", "XXfallback"}) {
    EXPECT_EQ(error_of(h.begin(bad, noise_role::initiator, all)), error::invalid_argument) << str(bad.as_bytes());
    EXPECT_FALSE(h.writes_next());
  }
  EXPECT_EQ(error_of(h.begin("XXpsk0", noise_role::initiator, mine)), error::invalid_argument); // no psk
  EXPECT_EQ(error_of(h.begin("IK", noise_role::initiator, mine)), error::invalid_argument);     // not their key
  EXPECT_EQ(error_of(h.begin("IK", noise_role::initiator, known)), error::invalid_argument);    // nor ours
  EXPECT_EQ(error_of(h.begin("XX", noise_role::responder)), error::invalid_argument);
  EXPECT_TRUE(h.begin("NX", noise_role::initiator));
  EXPECT_TRUE(h.begin("KN", noise_role::responder, known));
  EXPECT_TRUE(h.begin("IK", noise_role::responder, mine));
  ASSERT_TRUE(h.begin("NK", noise_role::initiator, known));
  EXPECT_EQ(h.overhead(), 48U);
  EXPECT_EQ(error_of(h.read(view(out), room(out))), error::invalid_state);
  EXPECT_EQ(error_of(h.write({}, view(random), room(out).first(47))), error::capacity_exceeded);
  EXPECT_EQ(error_of(h.write({}, view(random).first(31), room(out))), error::invalid_argument);
  bytes large(65536);
  EXPECT_EQ(error_of(h.write(view(large).first(65535 - 47), view(random), room(large))), error::message_too_large);
  EXPECT_TRUE(h.write({}, view(random), room(out).first(48))); // nothing had happened
  noise_session<cipher> s;
  EXPECT_EQ(error_of(h.split(s)), error::invalid_state);
  EXPECT_EQ(error_of(s.seal({})), error::not_initialized);
  EXPECT_EQ(error_of(h.read(view(out).first(47), room(out).subspan(100))), error::bad_message);
}

TEST(Noise, WrongKeys) {
  pair<cipher> two;
  two.begin("XX");
  x25519 other(view(unhex(responder_random)));
  const auto key = other.public_key();
  ASSERT_TRUE(key);
  noise_options options;
  options.them = *key; // not the one that will be sent
  options.prologue = string_view("John Galt").as_bytes();
  options.secret = view(secret_of(true));
  ASSERT_TRUE(two.initiator.begin("XX", noise_role::initiator, options));
  (void)pair<cipher>::send(two.initiator, two.responder, initiator_random, "");
  EXPECT_FALSE(two.initiator.them().has_value());
  bytes message(200);
  bytes out(10);
  const auto sent = two.responder.write({}, view(unhex(responder_random)), room(message));
  ASSERT_TRUE(sent);
  EXPECT_EQ(error_of(two.initiator.read(*sent, room(out))), error::security_violation);
  // A different prologue.
  two.begin("NN");
  ASSERT_TRUE(two.responder.begin("NN", noise_role::responder));
  (void)pair<cipher>::send(two.initiator, two.responder, initiator_random, "");
  const auto next = two.responder.write({}, view(unhex(responder_random)), room(message));
  ASSERT_TRUE(next);
  EXPECT_EQ(error_of(two.initiator.read(*next, room(out))), error::security_violation);
}

TEST(Noise, Sessions) {
  pair<cipher> two;
  two.begin("IK");
  (void)pair<cipher>::send(two.initiator, two.responder, initiator_random, "");
  ASSERT_TRUE(two.responder.them());
  EXPECT_TRUE(*two.responder.them() == key_of(true));
  (void)pair<cipher>::send(two.responder, two.initiator, responder_random, "");
  two.split();
  EXPECT_EQ(error_of(two.initiator.split(two.initiator_session)), error::invalid_state);
  const bytes header(3);
  bytes a(20);
  bytes b(20);
  const auto ta = two.initiator_session.seal(room(a), view(header));
  const auto tb = two.initiator_session.seal(room(b));
  ASSERT_TRUE(ta && tb);
  EXPECT_EQ(two.initiator_session.sent(), 2U);
  EXPECT_FALSE(a == b);
  // In another order, by number; then in order, for a wrong one does not count.
  bytes copy = b;
  EXPECT_TRUE(two.responder_session.open_at(1, room(copy), *tb));
  copy = b;
  EXPECT_EQ(error_of(two.responder_session.open(room(copy), *tb)), error::security_violation);
  EXPECT_TRUE(copy == bytes(20));
  copy = a;
  EXPECT_EQ(error_of(two.responder_session.open(room(copy), *ta)), error::security_violation); // without the header
  EXPECT_TRUE(two.responder_session.open(room(a), *ta, view(header)));
  EXPECT_TRUE(two.responder_session.open(room(b), *tb));
  EXPECT_EQ(error_of(two.responder_session.open_at(~std::uint64_t{0}, room(b), *tb)), error::invalid_argument);
  // New keys for one direction.
  ASSERT_TRUE(two.initiator_session.rekey_sending());
  const auto tc = two.initiator_session.seal(room(a));
  ASSERT_TRUE(tc);
  copy = a;
  EXPECT_EQ(error_of(two.responder_session.open(room(copy), *tc)), error::security_violation);
  ASSERT_TRUE(two.responder_session.rekey_receiving());
  EXPECT_TRUE(two.responder_session.open(room(a), *tc));
  EXPECT_TRUE(a == bytes(20));
  const auto td = two.responder_session.seal(room(b));
  ASSERT_TRUE(td);
  EXPECT_TRUE(two.initiator_session.open(room(b), *td));
  bytes large(65520);
  EXPECT_EQ(error_of(two.initiator_session.seal(room(large))), error::message_too_large);
  EXPECT_TRUE(two.initiator_session.seal(room(large).first(65519)));
}

} // namespace

#endif // !RELOCO_CRYPTO_COMMONCRYPTO && !RELOCO_CRYPTO_CNG
