// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// suit.hpp: the examples of draft-ietf-suit-manifest-36, appendix B, and manifests made here.

#include <gtest/gtest.h>

#if !defined(RELOCO_CRYPTO_COMMONCRYPTO)

#include "flash_sim.hpp"

#include <reloco/array.hpp>
#include <reloco/crc.hpp>
#include <reloco/firmware_update.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/suit.hpp>
#include <reloco/uuid.hpp>

#include <map>
#include <string>
#include <vector>

namespace suit_tests {

using reloco::cbor_item_writer;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reloco::suit_component;
using reloco::suit_parameters;
using reloco::suit_procedure;
using reloco::suit_section;
using reloco::detail::pk_kind;
using bytes = std::vector<std::byte>;

constexpr string_view example_0 =
    "d86ba2025873825824822f58206658ea560262696dd1f13b782239a064da7c6c5cbaf52fded428a6fc83c7e5af584ad28443a10126a0f6"
    "5840408d0816f9b510749bf6a51b066951e08a4438f849eb092a1ac768eed9de696c1b1dd35d82ef149e6a73a61976ad2cfe78444b8064"
    "293350a122f332cb49f0da035871a50101020003585fa202818141000458568614a40150fa6b4a53d5ad5fdfbe9de663e4d41ffe025014"
    "92af1425695e48bf429b2d51f2ab45035824822f582000112233445566778899aabbccddeeff0123456789abcdeffedcba98765432100e"
    "1987d0010f020f074382030f0943821702";
constexpr string_view example_1 =
    "d86ba2025873825824822f58201f2e7acca0dc2786f2fe4eb947f50873a6a3cfaa98866c5b02e621f42074daf2584ad28443a10126a0f6"
    "584027a3d7986eddcc1bee04e1436746408c308ed3c15ac590a1ca0cf96f85671ccac216cb9a1497fc59e21c15f33c95cf75203e25c287"
    "b31a57d6cd2ef950b27a7a035894a50101020103585fa202818141000458568614a40150fa6b4a53d5ad5fdfbe9de663e4d41ffe025014"
    "92af1425695e48bf429b2d51f2ab45035824822f582000112233445566778899aabbccddeeff0123456789abcdeffedcba98765432100e"
    "1987d0010f020f074382030f1458258614a115781b687474703a2f2f6578616d706c652e636f6d2f66696c652e62696e1502030f";
constexpr string_view example_2 =
    "d86ba4025873825824822f58206a5197ed8f9dccf733d1c89a359441708e070b4c6dcb9a1c2c82c6165f609b90584ad28443a10126a0f6"
    "5840073d8d80ca67d61cdf04d813c748b2de98fe786fc67b764431307c8dbcbe91dc6f762c2c4d7bb998ff9ead4798e03c8ee26b89ef7a"
    "9ad4569f6e187ce89e16c50358d1a80101020203585fa202818141000458568614a40150fa6b4a53d5ad5fdfbe9de663e4d41ffe025014"
    "92af1425695e48bf429b2d51f2ab45035824822f582000112233445566778899aabbccddeeff0123456789abcdeffedcba98765432100e"
    "1987d0010f020f047468747470733a2f2f6769742e696f2f4a4a596f6a074382030f094382170214822f5820cfa90c5c58595e7f5119a7"
    "2f803fd0370b3e6abbec6315cd38f63135281bc49817822f5820302196d452bce5e8bfeaf71e395645ede6d365e63507a081379721eeec"
    "f0000714583c8614a1157832687474703a2f2f6578616d706c652e636f6d2f766572792f6c6f6e672f706174682f746f2f66696c652f66"
    "696c652e62696e1502030f1759020ba165656e2d5553a20179019d2323204578616d706c6520323a2053696d756c74616e656f75732044"
    "6f776e6c6f61642c20496e7374616c6c6174696f6e2c2053656375726520426f6f742c2053657665726564204669656c64730a0a202020"
    "2054686973206578616d706c6520636f766572732074686520666f6c6c6f77696e672074656d706c617465733a0a202020200a20202020"
    "2a20436f6d7061746962696c69747920436865636b20287b7b74656d706c6174652d636f6d7061746962696c6974792d636865636b7d7d"
    "290a202020202a2053656375726520426f6f7420287b7b74656d706c6174652d7365637572652d626f6f747d7d290a202020202a204669"
    "726d7761726520446f776e6c6f616420287b7b6669726d776172652d646f776e6c6f61642d74656d706c6174657d7d290a202020200a20"
    "20202054686973206578616d706c6520616c736f2064656d6f6e7374726174657320736576657261626c6520656c656d656e747320287b"
    "7b6f76722d736576657261626c657d7d292c20616e64207465787420287b7b6d616e69666573742d6469676573742d746578747d7d292e"
    "814100a2036761726d2e636f6d0578525468697320636f6d706f6e656e7420697320612064656d6f6e7374726174696f6e2e2054686520"
    "64696765737420697320612073616d706c65207061747465726e2c206e6f742061207265616c206f6e652e";
constexpr string_view example_3 =
    "d86ba2025873825824822f5820f6d44a62ec906b392500c242e78e908e9cc5057f3f04104a06a8566200da2ee0584ad28443a10126a0f6"
    "58400bbf7058c1a79dff23c7755d36aae5c6cc1aacb818f456e2e03f2664c369b9c6700931a52f1f8d808aa4a8e5220d479c9661d2bce0"
    "a44974004325001e3b1abb0359010fa5010102030358a4a2028181410004589b8814a20150fa6b4a53d5ad5fdfbe9de663e4d41ffe0250"
    "1492af1425695e48bf429b2d51f2ab450f8258348614a10500050514a2035824822f582000112233445566778899aabbccddeeff012345"
    "6789abcdeffedcba98765432100e1987d058368614a10501050514a2035824822f58200123456789abcdeffedcba987654321000112233"
    "445566778899aabbccddeeff0e1a00012c22010f020f074382030f14585b860f8258288614a10500050514a115781c687474703a2f2f65"
    "78616d706c652e636f6d2f66696c65312e62696e58288614a10501050514a115781c687474703a2f2f6578616d706c652e636f6d2f6669"
    "6c65322e62696e1502030f";
constexpr string_view example_4 =
    "d86ba2025873825824822f58205b5f6586b1e6cdf19ee479a5adabf206581000bd584b0832a9bdaf4f72cdbdd6584ad28443a10126a0f6"
    "5840c53c2826b042384e95c646cbcd4308b181f1ed2bfbeb4e70b93cac9fbdc82e382d877e2c2bcfaf975ffcd36941f2f4db89f68d3c77"
    "d6a3506e9b1509a49dec4603590116a801010204035867a20283814100814102814101045858880c0014a40150fa6b4a53d5ad5fdfbe9d"
    "e663e4d41ffe02501492af1425695e48bf429b2d51f2ab45035824822f582000112233445566778899aabbccddeeff0123456789abcdef"
    "fedcba98765432100e1987d0010f020f0745840c00030f085838880c0214a3035824822f58200123456789abcdeffedcba987654321000"
    "112233445566778899aabbccddeeff0e1a00012c2216001602030f0945840c02170210584e880c0114a2035824822f5820001122334455"
    "66778899aabbccddeeff0123456789abcdeffedcba987654321015781b687474703a2f2f6578616d706c652e636f6d2f66696c652e6269"
    "6e1502030f144b880c0014a116011602030f";
constexpr string_view example_5 =
    "d86ba2025873825824822f582015ce60f77657e4531dc329155f8b0ed78f94bdc6d165b2665473693dcc34f470584ad28443a10126a0f6"
    "584053505bf2b1aba7f3c3e142d6c02350daf95331a8942e77d7378c6670285638e0fe460fe7cebcbe242b14e7ac1a4482cf500136a256"
    "8a92a803f614d5f87ef7a703590101a601010205035895a202828141008141010458898c0c0014a40150fa6b4a53d5ad5fdfbe9de663e4"
    "d41ffe02501492af1425695e48bf429b2d51f2ab45035824822f582000112233445566778899aabbccddeeff0123456789abcdeffedcba"
    "98765432100e1987d0010f020f0c0114a2035824822f58200123456789abcdeffedcba987654321000112233445566778899aabbccddee"
    "ff0e1a00012c220749880c00030f0c01030f0945840c00170214584f900c0014a115781c687474703a2f2f6578616d706c652e636f6d2f"
    "66696c65312e62696e1502030f0c0114a115781c687474703a2f2f6578616d706c652e636f6d2f66696c65322e62696e1502030f";

span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes copy(span<const std::byte> v) {
  bytes out;
  for (const std::byte b : v) {
    out.push_back(b);
  }
  return out;
}
unsigned digit(char c) { return static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10); }
bytes unhex(string_view s) {
  bytes out;
  for (std::size_t i = 0; i + 1 < s.size(); i += 2) {
    out.push_back(static_cast<std::byte>(digit(s[i]) << 4U | digit(s[i + 1])));
  }
  return out;
}
bytes written_by(const cbor_item_writer &w) {
  const auto all = w.finish();
  EXPECT_TRUE(all.has_value());
  return all ? copy(*all) : bytes();
}
bytes text(string_view s) { return copy(s.as_bytes()); }

const bytes vendor = unhex("fa6b4a53d5ad5fdfbe9de663e4d41ffe");
const bytes thing = unhex("1492af1425695e48bf429b2d51f2ab45");
const bytes secret = text("a key that both sides know");

std::string plain(string_view s) {
  std::string out;
  for (const char c : s) {
    out.push_back(c);
  }
  return out;
}
void append(bytes &to, span<const std::byte> more) {
  for (const std::byte b : more) {
    to.push_back(b);
  }
}

/** A device in memory. It notes what it was asked to do. */
struct sim : reloco::suit_device {
  std::map<std::string, bytes> web; ///< What can be fetched.
  std::vector<bytes> store{3};      ///< What the components are.
  std::string trace;
  std::size_t components{3};
  std::uint64_t slot{0};
  int hesitate{0}; ///< So many times, a download is not ready.
  bool broken{false};
  std::vector<reloco::suit_section> reported;
  std::size_t failures{0};

  bool has(const suit_component &c) noexcept { return c.index < components; }
  bool is(reloco::suit_identity what, span<const std::byte> id) noexcept {
    const bytes &mine = what == reloco::suit_identity::vendor ? vendor : thing;
    return id.size() == mine.size() && id.starts_with(view(mine));
  }
  result<bool> is_slot(const suit_component &, std::uint64_t which) noexcept { return which == slot; }
  result<std::uint64_t> size(const suit_component &c) noexcept { return store.at(c.index).size(); }
  result<void> read(const suit_component &c, std::uint64_t at, span<std::byte> out) noexcept {
    const auto all = view(store.at(c.index));
    if (broken || at > all.size() || out.size() > all.size() - at) {
      return reloco::unexpected(error::io_error);
    }
    out.copy_from(all.subspan(static_cast<std::size_t>(at), out.size()));
    return {};
  }
  result<void> fetch(const suit_component &to, const suit_parameters &p) noexcept {
    if (hesitate > 0) {
      --hesitate;
      return reloco::unexpected(error::try_again);
    }
    note("fetch", to);
    const std::string uri = plain(p.uri);
    if (web.count(uri) == 0) {
      return reloco::unexpected(error::host_unreachable);
    }
    store.at(to.index) = web.at(uri);
    return {};
  }
  result<void> copy(const suit_component &to, const suit_component &from, const suit_parameters &) noexcept {
    note("copy", to);
    store.at(to.index) = store.at(from.index);
    return {};
  }
  result<void> swap(const suit_component &a, const suit_component &b, const suit_parameters &) noexcept {
    note("swap", a);
    const bytes was = store.at(a.index);
    store.at(a.index) = store.at(b.index);
    store.at(b.index) = was;
    return {};
  }
  result<void> write(const suit_component &to, span<const std::byte> content) noexcept {
    note("write", to);
    store.at(to.index) = suit_tests::copy(content);
    return {};
  }
  result<void> invoke(const suit_component &c, const suit_parameters &) noexcept {
    note("invoke", c);
    return {};
  }
  result<void> custom(const suit_component &c, std::int64_t command, const reloco::cbor_item &) noexcept {
    note(command == -7 ? "blink" : "?", c);
    return command == -7 ? result<void>() : reloco::unexpected(error::unsupported_operation);
  }
  void report(const reloco::suit_record &r) noexcept {
    reported.push_back(r.section);
    failures += r.failure ? 1U : 0U;
  }

private:
  void note(string_view what, const suit_component &c) { trace += plain(what) + std::to_string(c.index) + " "; }
};

// ---- the examples ----

template <pk_kind Kind> void examples() {
  if constexpr (reloco::detail::pk_engine<Kind>::verifies) {
    reloco::detail::pk_public_key<Kind> key{};
    key[0] = std::byte{4};
    key.as_span().subspan(1).copy_from(view(unhex("8496811aae0baaabd26157189eecda26beaa8bf11b6f3fe6e2b5659c85dbc0ad"
                                                  "3b1f2a4b6c098131c0a36dacd1d78bd381dcdfb09c052db33991db7338b4a896")));
    reloco::detail::verifier<Kind> author(key);
    std::uint64_t sequence = 0;
    for (const string_view hex : {example_0, example_1, example_2, example_3, example_4, example_5}) {
      const bytes all = unhex(hex);
      const auto m = reloco::suit_open(view(all), author, sequence);
      ASSERT_TRUE(m.has_value()) << sequence;
      EXPECT_EQ(m->sequence(), sequence);
      EXPECT_EQ(m->component_count(), sequence == 4 || sequence == 5 ? (sequence == 4 ? 3U : 2U) : 1U);
      const auto shared = m->commands(suit_section::shared);
      ASSERT_TRUE(shared.has_value());
      EXPECT_FALSE(shared->empty());
      EXPECT_EQ(reloco::suit_open(view(all), author, sequence + 1).error(), error::permission_denied);
      for (std::size_t i = 0; i < all.size(); ++i) {
        bytes bad = all;
        bad.at(i) ^= std::byte{4};
        const auto b = reloco::suit_open(view(bad), author, 0);
        // Only the key of a section that was cut off may change: then it is just missing.
        EXPECT_TRUE(!b.has_value() || (sequence == 2 && (all.at(i) == std::byte{20} || all.at(i) == std::byte{23})))
            << sequence << " " << i;
      }
      ++sequence;
    }
  } else {
    GTEST_SKIP() << "the library has no ECDSA";
  }
}
TEST(Suit, Examples) { examples<pk_kind::ecdsa_p256>(); }

/** The manifest of an example, signed anew with the secret. */
bytes resealed(string_view hex) {
  const bytes all = unhex(hex);
  reloco::cbor_item_reader r(view(all));
  EXPECT_EQ(r.tag().value_or(0), 107U);
  const auto map = r.map();
  const auto manifest = reloco::cbor_find(map->rest(), 3);
  bytes out(2000);
  const auto sealed = reloco::suit_sign_mac(manifest->content, view(secret), room(out));
  EXPECT_TRUE(sealed.has_value());
  return copy(*sealed);
}

TEST(Suit, ExamplesRun) {
  reloco::array<std::byte, 64> work{};
  // No image has these digests, so the check at the end has to fail.
  struct example {
    string_view what;
    suit_procedure procedure;
    std::string trace;
    std::size_t slot;
  };
  const std::vector<example> cases{{example_0, suit_procedure::boot, "", 0},
                                   {example_1, suit_procedure::update, "fetch0 ", 0},
                                   {example_3, suit_procedure::update, "fetch0 ", 0},
                                   {example_3, suit_procedure::update, "fetch0 ", 1},
                                   {example_5, suit_procedure::update, "fetch0 ", 0}};
  for (const auto &c : cases) {
    const bytes all = resealed(c.what);
    const auto m = reloco::suit_open_mac(view(all), view(secret), 0);
    ASSERT_TRUE(m.has_value());
    sim device;
    device.slot = c.slot;
    const std::string uri = c.what == example_1 ? "http://example.com/file.bin"
                                                : "http://example.com/file" + std::to_string(c.slot + 1) + ".bin";
    device.web[uri] = bytes(80000);
    device.store.at(0).resize(80000);
    reloco::suit_processor<sim, 3> run(*m, work.as_span());
    EXPECT_EQ(run.run(device, c.procedure).error(), error::security_violation);
    EXPECT_EQ(device.trace, c.trace);
    EXPECT_EQ(run.section(), c.procedure == suit_procedure::boot ? suit_section::validate : suit_section::install);
    EXPECT_EQ(run.resume(device).error(), error::invalid_state);
  }
  { // Neither slot is there: no alternative is left.
    const bytes all = resealed(example_3);
    const auto m = reloco::suit_open_mac(view(all), view(secret), 0);
    ASSERT_TRUE(m.has_value());
    sim device;
    device.slot = 2;
    reloco::suit_processor<sim> run(*m, work.as_span());
    EXPECT_EQ(run.run(device, suit_procedure::update).error(), error::not_found);
    EXPECT_EQ(run.section(), suit_section::shared);
  }
}

// ---- made here ----

reloco::suit_update update_of(const bytes &image, string_view uri RELOCO_LIFETIMEBOUND) {
  reloco::suit_update u;
  u.sequence = 5;
  u.vendor = view(vendor);
  u.device_class = view(thing);
  u.component = "app";
  u.digest = reloco::sha256(view(image)).value_or(reloco::sha256_digest{});
  u.size = image.size();
  u.uri = uri;
  return u;
}

TEST(Suit, WritesTheExample) {
  const bytes all = unhex(example_1);
  reloco::suit_update u;
  u.sequence = 1;
  u.vendor = view(vendor);
  u.device_class = view(thing);
  u.component = string_view("\0", 1);
  u.digest.as_span().copy_from(view(unhex("00112233445566778899aabbccddeeff0123456789abcdeffedcba9876543210")));
  u.size = 34768;
  u.uri = "http://example.com/file.bin";
  bytes out(400);
  const auto written = reloco::write_suit_update(u, room(out));
  ASSERT_TRUE(written.has_value());
  EXPECT_EQ(copy(*written), copy(view(all).last(written->size())));
  for (std::size_t size = 0; size < written->size(); ++size) {
    bytes small(size);
    EXPECT_EQ(reloco::write_suit_update(u, room(small)).error(), error::capacity_exceeded);
  }
  u.vendor = {};
  EXPECT_EQ(reloco::write_suit_update(u, room(out)).error(), error::invalid_argument);
  // The names of the example.
  const auto arm = reloco::uuid::from_name(reloco::uuid_namespace::dns, "arm.com");
  ASSERT_TRUE(arm.has_value());
  EXPECT_EQ(copy(arm->bytes().as_span().as_bytes()), vendor);
}

template <pk_kind Kind> void signs_and_updates() {
  if constexpr (reloco::detail::pk_engine<Kind>::signs) {
    const bytes image(3000, std::byte{0x5A});
    bytes manifest(400);
    auto u = update_of(image, "#app");
    u.invoke = true;
    const auto written = reloco::write_suit_update(u, room(manifest));
    ASSERT_TRUE(written.has_value());
    bytes seed(32, std::byte{9});
    reloco::detail::signer<Kind> maker(view(seed));
    bytes out(4000);
    bytes work(reloco::suit_work_size);
    const auto sent = reloco::suit_sign(*written, maker, room(out), room(work), "#app", view(image));
    ASSERT_TRUE(sent.has_value());
    EXPECT_LE(sent->size(), written->size() + image.size() + 180);
    for (std::size_t size = 0; size < sent->size(); size += size < 200 ? 1 : 97) {
      bytes small(size);
      EXPECT_FALSE(reloco::suit_sign(*written, maker, room(small), room(work), "#app", view(image)).has_value());
      EXPECT_FALSE(reloco::suit_open_mac(sent->first(size), view(seed), 0).has_value());
    }

    const auto key = maker.public_key();
    ASSERT_TRUE(key.has_value());
    reloco::detail::verifier<Kind> check(*key);
    const auto m = reloco::suit_open(*sent, check, 5, room(work));
    ASSERT_TRUE(m.has_value());
    const auto app = m->component(0);
    ASSERT_TRUE(app.has_value());
    EXPECT_TRUE(app->is("app"));
    EXPECT_FALSE(app->is("ap"));
    EXPECT_FALSE(app->is("app", "app"));
    EXPECT_TRUE(app->is_bytes(string_view("app").as_bytes()));
    EXPECT_EQ(m->component(1).error(), error::out_of_range);
    const auto payload = m->payload("#app");
    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(copy(*payload), image);
    EXPECT_FALSE(m->payload("#other").has_value());

    sim device;
    device.web["#app"] = copy(*payload);
    reloco::suit_processor<sim> run(*m, room(work));
    EXPECT_TRUE(run.run(device, suit_procedure::update).has_value());
    EXPECT_EQ(device.store.at(0), image);
    EXPECT_TRUE(run.run(device, suit_procedure::boot).has_value());
    EXPECT_EQ(device.trace, "fetch0 invoke0 ");
    EXPECT_EQ(device.failures, 0U);

    bytes others(32, std::byte{8});
    reloco::detail::signer<Kind> other(view(others));
    const auto other_key = other.public_key();
    ASSERT_TRUE(other_key.has_value());
    reloco::detail::verifier<Kind> wrong(*other_key);
    EXPECT_EQ(reloco::suit_open(*sent, wrong, 0, room(work)).error(), error::security_violation);
  } else {
    GTEST_SKIP() << "the library does not sign with this";
  }
}
TEST(Suit, Ed25519) { signs_and_updates<pk_kind::ed25519>(); }
TEST(Suit, EcdsaP256) { signs_and_updates<pk_kind::ecdsa_p256>(); }

/** A manifest from its sections. */
struct draft {
  bytes components = unhex("818141ff"); ///< one, [h'ff']
  bytes shared{};
  std::map<int, bytes> sections{};
  std::uint64_t sequence{1};

  /** The shared commands, after those that say who it is for. */
  static bytes for_us(const bytes &more, std::uint64_t commands, bool index = false) {
    bytes out(600);
    cbor_item_writer w(room(out));
    w.array(6 + (index ? 2U : 0U) + commands * 2);
    if (index) {
      w.integer(12).integer(0);
    }
    w.integer(20).map(2).integer(1).bytes(view(vendor)).integer(2).bytes(view(thing));
    w.integer(1).integer(15).integer(2).integer(15);
    w.raw(view(more));
    return written_by(w);
  }
  [[nodiscard]] bytes seal() const {
    bytes out(3000);
    cbor_item_writer w(room(out));
    w.map(3 + sections.size()).integer(1).integer(1).integer(2).integer(sequence).integer(3);
    const std::size_t from = w.size();
    w.map(2).integer(2).raw(view(components)).integer(4).bytes(view(shared)).wrap(from);
    for (const auto &s : sections) {
      w.integer(s.first).bytes(view(s.second));
    }
    bytes sealed(3300);
    const bytes manifest = written_by(w);
    const auto all = reloco::suit_sign_mac(view(manifest), view(secret), room(sealed));
    EXPECT_TRUE(all.has_value());
    return copy(*all);
  }
};

struct outcome {
  error problem{};
  bool good{false};
  std::string trace;
};
outcome play(const draft &d, sim &device, suit_procedure what = suit_procedure::update) {
  const bytes all = d.seal();
  const auto m = reloco::suit_open_mac(view(all), view(secret), 0);
  if (!m) {
    error why{};
    why = m.error();
    return {why, false, "not opened"};
  }
  reloco::array<std::byte, 16> work{};
  reloco::suit_processor<sim, 3> run(*m, work.as_span());
  const auto r = run.run(device, what);
  return {r ? error{} : r.error(), r.has_value(), device.trace};
}

bytes components(unsigned n) {
  bytes out(20);
  cbor_item_writer w(room(out));
  w.array(n);
  for (unsigned i = 0; i < n; ++i) {
    w.array(1).bytes(string_view("abc").substr(i, 1).as_bytes());
  }
  return written_by(w);
}

TEST(Suit, NothingRunsForOthers) {
  draft d;
  d.sections[20] = unhex("84"
                         "14"
                         "a1"
                         "15"
                         "6161"
                         "15"
                         "02"); // set the uri "a", fetch
  d.shared = draft::for_us({}, 0);
  {
    sim device;
    device.web["a"] = text("x");
    const auto o = play(d, device);
    EXPECT_TRUE(o.good);
    EXPECT_EQ(o.trace, "fetch0 ");
  }
  auto refused = [&](reloco::string_view shared, error why) {
    d.shared = unhex(shared);
    sim device;
    device.web["a"] = text("x");
    const auto o = play(d, device);
    EXPECT_FALSE(o.good);
    EXPECT_EQ(o.problem, why) << shared.to_std();
    EXPECT_EQ(o.trace, "") << shared.to_std();
  };
  const std::string v = "fa6b4a53d5ad5fdfbe9de663e4d41ffe";
  const std::string c = "1492af1425695e48bf429b2d51f2ab45";
  refused("80", error::security_violation);                                             // it asks nothing
  refused(("8414a10150" + v + "010f").c_str(), error::security_violation);              // only the vendor
  refused("82010f", error::no_such_device);                                             // which?
  refused(("8614a20150" + v + "0250" + v + "010f020f").c_str(), error::no_such_device); // another class
  refused(("8614a20150" + v + "0250" + c + "020f1502").c_str(), error::bad_message);    // fetches before it asks
  refused(("8614a20150" + v + "0250" + c + "010f26f6").c_str(), error::bad_message);    // a command of its own
  refused(("8514a20150" + v + "0250" + c + "010f02").c_str(), error::bad_message);      // cut off
  refused("8214a1186300", error::unsupported_operation);                                // an unknown parameter
  refused("8214a10141aa", error::bad_message);                                          // not a UUID
  refused("8214a10df5", error::bad_message);                                            // soft failure, but not inside
  refused("82186300", error::bad_message);
}

TEST(Suit, Alternatives) {
  // Each alternative writes a letter, which shows which ones ran.
  const auto put = [](const std::string &letter) { return std::string("14a11241") + letter + "1202"; }; // 2 pairs
  const auto play_install = [&](const std::string &install) {
    draft d;
    d.shared = draft::for_us({}, 0);
    d.sections[20] = unhex(install.c_str());
    sim device;
    auto o = play(d, device);
    o.trace += "|" + std::string(device.store.at(0).size(), '#');
    if (!device.store.at(0).empty()) {
      o.trace.at(o.trace.size() - 1) = static_cast<char>(device.store.at(0).at(0));
    }
    return o;
  };
  const auto wrapped = [](const std::string &list) { // as bytes
    const std::size_t n = list.size() / 2;
    const string_view digits = "0123456789abcdef";
    std::string head;
    if (n >= 24) {
      head = "58";
    }
    head += digits[(n < 24 ? 0x40 + n : n) / 16];
    head += digits[n % 16];
    return head + list;
  };
  const std::string writes_a = wrapped("84" + put("61"));
  const std::string writes_b = wrapped("84" + put("62"));
  const std::string fails = wrapped("86" + put("63") + "0e00");
  const std::string hard = wrapped("8414a10df40e00");
  const auto attempt = [&](const std::string &list, int n) { return "820f8" + std::to_string(n) + list; };

  EXPECT_EQ(play_install(attempt(writes_a + writes_b, 2)).trace, "write0 |a");
  EXPECT_EQ(play_install(attempt(fails + writes_b, 2)).trace, "write0 write0 |b");
  EXPECT_EQ(play_install(attempt(fails + fails + writes_a + writes_b, 4)).trace, "write0 write0 write0 |a");
  {
    const auto o = play_install(attempt(fails + fails, 2));
    EXPECT_EQ(o.problem, error::operation_canceled);
    EXPECT_EQ(o.trace, "write0 write0 |c");
  }
  EXPECT_TRUE(play_install(attempt(fails + "f6", 2)).good);
  EXPECT_EQ(play_install(attempt("f6" + writes_a, 2)).problem, error::bad_message); // only the last may be nothing
  EXPECT_EQ(play_install(attempt(writes_a, 1)).problem, error::bad_message);
  {
    const auto o = play_install(attempt(hard + writes_a, 2)); // its author wants no other
    EXPECT_FALSE(o.good);
    EXPECT_EQ(o.trace, "|");
  }
  // A directive that fails is no reason to go on with the next.
  EXPECT_EQ(play_install(attempt(wrapped("8414a115617a1502") + writes_a, 2)).problem, error::host_unreachable);

  // A sequence in a sequence.
  EXPECT_EQ(play_install("821820" + writes_a).trace, "write0 |a");
  EXPECT_FALSE(play_install("821820" + fails).good);
  EXPECT_TRUE(play_install("821820" + wrapped("8414a10df50e00")).good);
  EXPECT_EQ(play_install(attempt(wrapped("821820" + fails) + writes_a, 2)).trace, "write0 write0 |a");
  EXPECT_EQ(play_install(attempt(wrapped(attempt(fails + fails, 2)) + writes_a, 2)).trace.substr(0, 7), "write0 ");
  // Not deeper than there is room for.
  std::string deep = writes_a;
  deep = wrapped("821820" + deep);
  EXPECT_TRUE(play_install("821820" + deep).good); // 1 + 2
  deep = wrapped("821820" + deep);
  EXPECT_TRUE(play_install("821820" + deep).good); // all 4
  deep = wrapped("821820" + deep);
  EXPECT_EQ(play_install("821820" + deep).problem, error::capacity_exceeded);
}

TEST(Suit, SeveralComponents) {
  const auto trace = [](reloco::string_view install, error why = error{}, unsigned n = 3) {
    draft d;
    d.components = components(n);
    d.shared = draft::for_us({}, 0, true);
    d.sections[20] = unhex(install);
    sim device;
    device.store = {text("0"), text("1"), text("2")};
    const auto o = play(d, device);
    EXPECT_EQ(o.good, why == error{}) << install.to_std();
    if (!o.good) {
      EXPECT_EQ(o.problem, why) << install.to_std();
    }
    std::string all = o.trace + "|";
    for (const bytes &s : device.store) {
      all += s.empty() ? '-' : static_cast<char>(s.at(0));
    }
    return all;
  };
  EXPECT_EQ(trace("860c0114a11200"
                  "1702",
                  error::bad_message),
            "|012"); // content is a string of bytes
  EXPECT_EQ(trace("860c0114a11241611202"), "write1 |0a2");
  EXPECT_EQ(trace("860cf514a11241611202"), "write0 write1 write2 |aaa");
  EXPECT_EQ(trace("860c82020014a11241611202"), "write2 write0 |a1a");
  EXPECT_EQ(trace("860c0214a116001602"), "copy2 |010");
  EXPECT_EQ(trace("860c0214a11600181f02"), "swap2 |210");
  EXPECT_EQ(trace("860c0214a11603181f02", error::bad_message), "|012");
  EXPECT_EQ(trace("840c021602", error::bad_message), "|012"); // from where?
  EXPECT_EQ(trace("821702", error::bad_message), "|012");     // to what?
  EXPECT_EQ(trace("840c031702", error::bad_message), "|012"); // there are 0, 1 and 2
  EXPECT_EQ(trace("840c8201031702", error::bad_message), "invoke1 |012");
  EXPECT_EQ(trace("840c84000000001702", error::bad_message), "|012"); // more than there are
  EXPECT_EQ(trace("840c811702", error::bad_message), "|012");         // damaged
  EXPECT_EQ(trace("840c810126f6"), "blink1 |012");
  EXPECT_EQ(trace("840c0127f6", error::unsupported_operation), "?1 |012");
  // Sequences run once for each, and what they choose inside does not last.
  EXPECT_EQ(trace("860cf518204584"
                  "0c001702"
                  "1702"),
            "invoke0 invoke0 invoke0 invoke0 invoke1 invoke2 |012");
  EXPECT_EQ(trace("840c8202011820"
                  "43821702"),
            "invoke2 invoke1 |012");
  EXPECT_EQ(trace("840cf50f82"
                  "43820e00"
                  "43821702"),
            "invoke0 invoke1 invoke2 |012");

  draft d; // more than the device or the processor has
  d.components = components(3);
  d.shared = draft::for_us({}, 0, true);
  sim device;
  device.components = 2;
  EXPECT_EQ(play(d, device).problem, error::not_found);
  const bytes all = d.seal();
  const auto m = reloco::suit_open_mac(view(all), view(secret), 0);
  ASSERT_TRUE(m.has_value());
  reloco::suit_processor<sim, 2> small(*m, {});
  EXPECT_EQ(small.run(device, suit_procedure::update).error(), error::capacity_exceeded);
}

TEST(Suit, Checks) {
  const bytes image = text("0123456789 0123456789 0123456789");
  const auto digest = reloco::sha256(view(image));
  ASSERT_TRUE(digest.has_value());
  draft d;
  bytes parameters(100);
  cbor_item_writer w(room(parameters));
  w.integer(20).map(1).integer(3);
  const std::size_t from = w.size();
  w.array(2).integer(-16).bytes(digest->as_span()).wrap(from);
  d.shared = draft::for_us(written_by(w), 1);
  d.sections[7] = unhex("82030f");
  const auto check = [](const draft &what, const bytes &there, bool broken = false) {
    sim device;
    device.store.at(0) = there;
    device.broken = broken;
    const auto o = play(what, device, suit_procedure::boot);
    EXPECT_EQ(device.failures, o.good ? 0U : 1U);
    return o.good ? error{} : o.problem;
  };
  EXPECT_EQ(check(d, image), error{}); // the device knows the size
  EXPECT_EQ(check(d, image, true), error::io_error);
  EXPECT_EQ(check(d, text("0123456789 0123456789 012345678")), error::security_violation);
  EXPECT_EQ(check(d, {}), error::security_violation);
  d.sections[7] = unhex("8414a10e0a030f"); // the manifest says another
  EXPECT_EQ(check(d, image), error::security_violation);
  // Bytes that are compared themselves, more than fit into the work space.
  bytes compare(80);
  cbor_item_writer c(room(compare));
  c.array(4).integer(20).map(1).integer(18).bytes(view(image)).integer(6).integer(15);
  d.sections[7] = written_by(c);
  EXPECT_EQ(check(d, image), error{});
  for (std::size_t i = 0; i < image.size(); ++i) {
    bytes other = image;
    other.at(i) ^= std::byte{1};
    EXPECT_EQ(check(d, other), error::security_violation);
  }
  EXPECT_NE(check(d, text("0123")), error{});
  bytes longer = image;
  longer.push_back(std::byte{0});
  EXPECT_EQ(check(d, longer), error::security_violation);
}

TEST(Suit, WaitsForDownloads) {
  const bytes image(100, std::byte{3});
  bytes manifest(400);
  const auto written = reloco::write_suit_update(update_of(image, "coap://x"), room(manifest));
  bytes out(600);
  const auto sent = reloco::suit_sign_mac(*written, view(secret), room(out));
  const auto m = reloco::suit_open_mac(*sent, view(secret), 0);
  ASSERT_TRUE(m.has_value());
  sim device;
  device.web["coap://x"] = image;
  device.hesitate = 3;
  reloco::array<std::byte, 16> work{};
  reloco::suit_processor<sim> run(*m, work.as_span());
  EXPECT_EQ(run.resume(device).error(), error::invalid_state);
  auto r = run.run(device, suit_procedure::update);
  int waits = 0;
  while (!r && r.error() == error::try_again) {
    ++waits;
    r = run.resume(device);
  }
  EXPECT_TRUE(r.has_value());
  EXPECT_EQ(waits, 3);
  EXPECT_EQ(device.trace, "fetch0 ");
  EXPECT_EQ(device.reported.size(), 7U); // twice who it is for, the download and two checks
  EXPECT_EQ(run.resume(device).error(), error::invalid_state);
}

TEST(Suit, CutOffSections) {
  // The section is in the envelope, and its digest in the manifest.
  const bytes install = unhex("8414a1156161"
                              "1502");
  const reloco::cbor_head head(reloco::cbor_kind::bytes, install.size());
  bytes wrapped = copy(head.as_span());
  append(wrapped, view(install));
  const auto digest = reloco::sha256(view(wrapped));
  ASSERT_TRUE(digest.has_value());
  bytes manifest(600);
  cbor_item_writer w(room(manifest));
  w.map(4).integer(1).integer(1).integer(2).integer(1).integer(3);
  const std::size_t from = w.size();
  w.map(2).integer(2).raw(view(unhex("818141ff"))).integer(4).bytes(view(draft::for_us({}, 0))).wrap(from);
  w.integer(20).array(2).integer(-16).bytes(digest->as_span());
  bytes out(900);
  const bytes unsealed = written_by(w);
  const auto sealed = reloco::suit_sign_mac(view(unsealed), view(secret), room(out));
  ASSERT_TRUE(sealed.has_value());
  sim device;
  device.web["a"] = text("x");
  {
    const auto m = reloco::suit_open_mac(*sealed, view(secret), 0);
    ASSERT_TRUE(m.has_value());
    reloco::suit_processor<sim> run(*m, {});
    EXPECT_EQ(run.run(device, suit_procedure::update).error(), error::not_found); // it was left out
    EXPECT_EQ(run.section(), suit_section::install);
    EXPECT_TRUE(run.run(device, suit_procedure::boot).has_value()); // which does not need it
  }
  bytes with = copy(*sealed);
  with.at(2) = std::byte{0xA3}; // three pairs
  with.push_back(std::byte{20});
  append(with, view(wrapped));
  {
    const auto m = reloco::suit_open_mac(view(with), view(secret), 0);
    ASSERT_TRUE(m.has_value());
    reloco::suit_processor<sim> run(*m, {});
    EXPECT_TRUE(run.run(device, suit_procedure::update).has_value());
    EXPECT_EQ(device.trace, "fetch0 ");
  }
  with.at(with.size() - 1) ^= std::byte{1};
  EXPECT_EQ(reloco::suit_open_mac(view(with), view(secret), 0).error(), error::security_violation);
  // The same key twice.
  bytes twice = copy(*sealed);
  const auto manifest_item = written_by(w);
  twice.at(2) = std::byte{0xA3};
  twice.push_back(std::byte{3});
  const reloco::cbor_head h(reloco::cbor_kind::bytes, manifest_item.size());
  const bytes first = copy(h.as_span());
  append(twice, view(first));
  append(twice, view(manifest_item));
  EXPECT_EQ(reloco::suit_open_mac(view(twice), view(secret), 0).error(), error::bad_message);
}

// ---- into the slots of firmware_update.hpp ----

/** Not a signature at all: the manifest has the one that counts here. */
struct quick_seal {
  using signature_type = reloco::array<std::byte, 64>;
  [[nodiscard]] result<signature_type> sign(span<const std::byte> message) const noexcept {
    signature_type out{};
    const std::uint32_t sum = reloco::crc32::compute(message);
    for (std::size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<std::byte>((sum >> (i % 32U)) & 0xFFU);
    }
    return out;
  }
  [[nodiscard]] result<void> verify(span<const std::byte> message, const signature_type &signature) const noexcept {
    const auto expected = sign(message);
    return expected && *expected == signature ? result<void>()
                                              : result<void>(reloco::unexpected(error::security_violation));
  }
};
using slots = reloco::firmware_slots<flash_sim_driver, quick_seal>;

/** What docs/firmware-update.md shows: the image goes into the slot that is free, its header in front. */
struct RELOCO_POINTER slotted : reloco::suit_device {
  explicit slotted(slots &to RELOCO_LIFETIMEBOUND, span<const std::byte> sent RELOCO_LIFETIMEBOUND) noexcept
      : slots_(to), sent_(sent) {}

  bool has(const suit_component &c) noexcept { return c.is("app"); }
  bool is(reloco::suit_identity what, span<const std::byte> id) noexcept { return sim().is(what, id); }
  result<void> fetch(const suit_component &, const suit_parameters &) noexcept {
    reloco::firmware_header header{};
    header.as_span().copy_from(sent_.first(header.size()));
    const auto from = slots_.begin(0, header);
    if (!from) {
      return reloco::unexpected(from.error());
    }
    return slots_.write(sent_.subspan(header.size()).subspan(*from));
  }
  result<void> read(const suit_component &, std::uint64_t at, span<std::byte> out) noexcept {
    out.copy_from(sent_.subspan(static_cast<std::size_t>(at), out.size()));
    return {};
  }

private:
  slots &slots_;
  span<const std::byte> sent_;
};

TEST(Suit, FirmwareSlots) {
  const flash_memory memory(reloco::flash_geometry{512, 12, 8}, 1U);
  reloco::firmware_layout layout;
  layout.sectors = 6;
  layout.first_sector = {0, 6};
  layout.image_offset = 128;
  layout.product = 7;
  quick_seal seal;
  quick_seal maker;
  slots all(flash_sim_driver(memory), layout, seal);

  bytes payload(1200, std::byte{0x42});
  const auto image = view(payload).subspan(sizeof(reloco::firmware_header));
  const auto digest = reloco::sha256(image).value_or(reloco::sha256_digest{});
  const auto header = reloco::make_firmware_header(
      reloco::firmware_info{7, 2, static_cast<std::uint32_t>(image.size()), digest}, maker);
  ASSERT_TRUE(header.has_value());
  room(payload).first(header->size()).copy_from(header->as_span());

  bytes manifest(400);
  const auto written = reloco::write_suit_update(update_of(payload, "coap://x"), room(manifest));
  bytes out(600);
  const auto sent = reloco::suit_sign_mac(*written, view(secret), room(out));
  const auto m = reloco::suit_open_mac(*sent, view(secret), 0);
  ASSERT_TRUE(m.has_value());
  bytes work(100);
  {
    slotted device(all, view(payload));
    reloco::suit_processor<slotted> run(*m, room(work));
    ASSERT_TRUE(run.run(device, suit_procedure::update).has_value());
  }
  ASSERT_TRUE(all.finish(room(work)).has_value());
  const auto chosen = all.choose(room(work));
  ASSERT_TRUE(chosen.has_value());
  EXPECT_EQ(chosen->slot, 1U);
  EXPECT_EQ(chosen->info.version, 2U);
}

} // namespace suit_tests

#endif
