// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ble_security.hpp: the sample data of the Bluetooth specification (volume 3, part H, appendix D), devices that pair in
// every way, and others that cheat. With the crypto library that RELOCO_CRYPTO_* names; without one, or if it has no
// P-256, with toys that have the same properties, but for being secret.

#include "ble_toy_crypto.hpp"
#include "ble_world.hpp"

#include <reloco/ble_security.hpp>
#include <reloco/random.hpp>

#if !defined(RELOCO_CRYPTO_CNG) && !defined(RELOCO_CRYPTO_COMMONCRYPTO)
#include <reloco/ble_crypto.hpp>
#endif

namespace {

using namespace ble_test;
using ble::io_capability;
using ble::protection;
using ble::security_error;
using reloco::nullopt;

// ---- crypto ----

#if defined(RELOCO_CRYPTO_CNG) || defined(RELOCO_CRYPTO_COMMONCRYPTO)
inline constexpr bool is_real = false;
using crypto = toy_crypto;
#else
inline constexpr bool is_real =
    reloco::detail::block_engine::supported && reloco::detail::pk_engine<reloco::detail::pk_kind::ecdsa_p256>::signs;
template <bool Real> struct chosen {
  using type = toy_crypto;
};
template <> struct chosen<true> {
  using type = ble::library_crypto;
};
using crypto = typename chosen<is_real>::type;
#endif
using tools = ble::detail::toolbox<crypto>;
using key128 = ble::detail::key128;

bytes unhex(string_view s) {
  bytes out;
  unsigned v = 1;
  for (const char c : s) {
    v = v << 4U | static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10);
    if (v >= 256U) {
      out.push_back(static_cast<std::byte>(v & 255U));
      v = 1;
    }
  }
  return out;
}
key128 key_of(string_view s) {
  key128 out{};
  const bytes b = unhex(s);
  out.as_span().copy_from(view(b));
  return out;
}
bytes copy_of(const key128 &k) { return copy(span<const std::byte>(k)); }

// ---- devices with people ----

constexpr array<ble::characteristic, 3> locked{{
    {story, 0x2A3D, ble::read | ble::write | ble::notify, {}, protection::encrypted},
    {control, 0x2A39, ble::read | ble::write | ble::notify, {}, protection::authenticated},
    {place, 0x2A38, ble::read},
}};
constexpr array<ble::service, 1> vault{{{0x180D, locked}}};

/** @brief A device whose user can read and type, or not. */
struct RELOCO_OWNER person : basic_device<ble::secure_application> {
  reloco::splitmix64 numbers{1};
  bool has_random{true};
  bool willing{true};
  std::vector<ble::bond> remembered;
  std::vector<protection> worth;
  std::vector<security_error> troubles;
  optional<std::uint32_t> shown;
  optional<std::uint32_t> compares;
  bool types{false};
  unsigned asked{0};

  bool random(span<std::byte> out) noexcept {
    for (std::byte &b : out) {
      b = static_cast<std::byte>(numbers() & 0xFFU);
    }
    return has_random;
  }
  bool may_pair(ble::link_id) noexcept { return willing; }
  span<const ble::bond> bonds() noexcept RELOCO_LIFETIMEBOUND { return span<const ble::bond>(remembered); }
  void paired(ble::link_id, const ble::bond &b) noexcept {
    for (ble::bond &old : remembered) {
      if (old.peer == b.peer) {
        old = b;
        return;
      }
    }
    remembered.push_back(b);
  }
  void secured(ble::link_id, protection now) noexcept { worth.push_back(now); }
  void not_secured(ble::link_id, security_error why) noexcept { troubles.push_back(why); }
  void asked_to_secure(ble::link_id) noexcept { ++asked; }
  void show_number(ble::link_id, std::uint32_t n) noexcept { shown = n; }
  void enter_number(ble::link_id) noexcept { types = true; }
  void compare_number(ble::link_id, std::uint32_t n) noexcept { compares = n; }
};
using secure_host = ble::host<2, 100, 3, 4, ble::security<crypto>>;

/** @brief A sensor and a phone that are connected. */
struct pair_of : world<secure_host, person> {
  static constexpr std::size_t sensor = 0;
  static constexpr std::size_t phone = 1;
  pair_of(const ble::security_options &a, const ble::security_options &b) {
    (void)add(ble::address::from_random(0x112233445566U), a, span<const ble::service>(vault));
    (void)add({}, b, span<const ble::service>(vault));
    devices.at(phone).numbers = reloco::splitmix64(77);
    run();
    join(sensor, phone);
  }
  void secure(std::size_t who) {
    ASSERT_TRUE(hosts.at(who).secure(link(who)).has_value());
    run();
  }
  void again() {
    ASSERT_TRUE(hosts.at(phone).disconnect(link(phone)).has_value());
    run();
    for (person &p : devices) {
      p.worth.clear();
      p.troubles.clear();
    }
    join(sensor, phone);
  }
  /** @brief What the phone is told when it reads the value with this handle. */
  ble::att_error reads(std::uint16_t handle) {
    devices.at(phone).got.clear();
    EXPECT_TRUE(hosts.at(phone).read(link(phone), handle).has_value());
    run();
    return devices.at(phone).dones.empty() ? ble::att_error::lost : last_of(devices.at(phone).dones);
  }
  ble::att_error answer() {
    run();
    return last_of(devices.at(phone).dones);
  }
  void expect_both(protection p) {
    for (std::size_t i = 0; i < 2; ++i) {
      EXPECT_EQ(devices.at(i).worth, std::vector<protection>{p}) << i;
      EXPECT_TRUE(devices.at(i).troubles.empty()) << i;
      EXPECT_EQ(hosts.at(i).protection_of(link(i)), p);
    }
  }
  void expect_troubles(security_error sensors, security_error phones) {
    EXPECT_EQ(devices.at(sensor).troubles, std::vector<security_error>{sensors});
    EXPECT_EQ(devices.at(phone).troubles, std::vector<security_error>{phones});
    for (std::size_t i = 0; i < 2; ++i) {
      EXPECT_TRUE(devices.at(i).worth.empty());
      EXPECT_TRUE(devices.at(i).remembered.empty());
      EXPECT_EQ(hosts.at(i).protection_of(link(i)), protection::none);
    }
  }
};
constexpr std::uint16_t story_handle = 9;
constexpr std::uint16_t story_configuration = 10;
constexpr std::uint16_t control_handle = 12;
constexpr std::uint16_t place_handle = 15;

// ---- the functions ----

constexpr string_view u_text = "20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6";
constexpr string_view v_text = "55188b3d32f6bb9a900afcfbeed4e72a59cb9ac2f19d7cfb6b4fdd49f47fc5fd";
constexpr string_view n1_text = "d5cb8454d177733effffb2ec712baeab";
constexpr string_view n2_text = "a6e8e7cc25a75f6e216583f7ff3dc4cf";

ble::address address_of(string_view text, bool random = false) {
  const auto a = ble::address::parse(text, random);
  EXPECT_TRUE(a.has_value());
  return a ? *a : ble::address{};
}

TEST(BleSecurity, TheFunctionsOfTheSpecification) {
  if (!is_real) {
    GTEST_SKIP() << "no AES";
  }
  const bytes u = unhex(u_text);
  const bytes v = unhex(v_text);
  const key128 n1 = key_of(n1_text);
  const key128 n2 = key_of(n2_text);
  const auto f4 = tools::confirm(view(u), view(v), n1, std::byte{0});
  ASSERT_TRUE(f4.has_value());
  EXPECT_EQ(copy_of(*f4), unhex("f2c916f107a9bd1cf1eda1bea974872d"));

  const bytes w = unhex("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698");
  const ble::address a1 = address_of("56:12:37:37:BF:CE");
  const ble::address a2 = address_of("A7:13:70:2D:CF:C1");
  const auto f5 = tools::keys(view(w), n1, n2, a1, a2);
  ASSERT_TRUE(f5.has_value());
  EXPECT_EQ(copy_of(f5->check), unhex("2965f176a1084a02fd3f6a20ce636e20"));
  EXPECT_EQ(copy_of(f5->connection), unhex("6986791169d7cd23980522b594750a38"));

  const array<std::byte, 3> io{{std::byte{1}, std::byte{1}, std::byte{2}}};
  const auto f6 = tools::check(f5->check, n1, n2, key_of("12a3343bb453bb5408da42d20c2d0fc8"), io, a1, a2);
  ASSERT_TRUE(f6.has_value());
  EXPECT_EQ(copy_of(*f6), unhex("e3c473989cd0e8c5d26c0b09da958f61"));

  EXPECT_EQ(tools::number(view(u), view(v), n1, n2), 0x2F9ED5BAU % 1'000'000U);

  ble::bond b;
  b.peer = a1;
  const key128 irk = key_of("ec0234a357c8ad05341010a60a397d9b");
  b.address_key = ble::detail::reversed(span<const std::byte>(irk));
  EXPECT_TRUE(ble::is_from<crypto>(b, address_of("70:81:94:0D:FB:AA", true)));
  EXPECT_TRUE(ble::is_from<crypto>(b, a1));
  EXPECT_FALSE(ble::is_from<crypto>(b, address_of("70:81:94:0D:FB:AB", true)));
  EXPECT_FALSE(ble::is_from<crypto>(b, address_of("70:81:94:0D:FB:AA")));
  b.address_key = {};
  EXPECT_FALSE(ble::is_from<crypto>(b, address_of("70:81:94:0D:FB:AA", true)));
}

TEST(BleSecurity, TheExchangeOfTheSpecification) {
  if (!is_real) {
    GTEST_SKIP() << "no P-256";
  }
  const bytes a = unhex("3f49f6d4a3c55f3874c9b3e3d2103f504aff607beb40b7995899b8a6cd3c1abd");
  bytes key(64);
  ASSERT_TRUE(crypto::public_key(view(a), span<std::byte>(key)));
  EXPECT_EQ(key, unhex("20b003d2f297be2c5e2c83a7e9f9a5b9eff49111acf4fddbcc0301480e359de6"
                       "dc809c49652aeb6d63329abf5a52155c766345c28fed3024741c8ed01589d28b"));
  bytes theirs = unhex("1ea1f0f01faf1d9609592284f19e4c0047b58afd8615a69f559077b22faaa190"
                       "4c55f33e429dad377356703a9ab85160472d1130e28e36765f89aff915b1214a");
  bytes shared(32);
  ASSERT_TRUE(crypto::agree(view(a), view(theirs), span<std::byte>(shared)));
  EXPECT_EQ(shared, unhex("ec0234a357c8ad05341010a60a397d9b99796b13b4f866f1868d34f373bfa698"));
  theirs.at(63) ^= std::byte{1};
  EXPECT_FALSE(crypto::agree(view(a), view(theirs), span<std::byte>(shared)));
}

TEST(BleSecurity, TwoDevicesFindTheSameMethod) {
  using ble::detail::pairing_method;
  const std::vector<io_capability> all{io_capability::display, io_capability::display_yes_no, io_capability::keyboard,
                                       io_capability::none, io_capability::keyboard_display};
  unsigned typed = 0;
  for (const io_capability a : all) {
    for (const io_capability b : all) {
      const pairing_method one = ble::detail::method_of(a, b);
      const pairing_method two = ble::detail::method_of(b, a);
      if (one == pairing_method::show) {
        EXPECT_EQ(two, pairing_method::enter);
        EXPECT_NE(a, io_capability::keyboard);
      } else if (one == pairing_method::enter) {
        ++typed;
        EXPECT_TRUE(two == pairing_method::show || (a == b && a == io_capability::keyboard));
        EXPECT_NE(a, io_capability::display);
        EXPECT_NE(a, io_capability::display_yes_no);
      } else {
        EXPECT_EQ(one, two);
      }
    }
  }
  EXPECT_EQ(typed, 5U);
}

// ---- pairing ----

TEST(BleSecurity, WithoutDisplayOrKeys) {
  pair_of w({}, {});
  EXPECT_EQ(w.reads(story_handle), ble::att_error::insufficient_authentication);
  EXPECT_EQ(w.reads(place_handle), ble::att_error::none);
  w.secure(w.phone);
  w.expect_both(protection::encrypted);
  EXPECT_EQ(w.reads(story_handle), ble::att_error::none);
  EXPECT_EQ(w.reads(control_handle), ble::att_error::insufficient_authentication);
  for (const person &p : w.devices) {
    ASSERT_EQ(p.remembered.size(), 1U);
    EXPECT_FALSE(p.remembered.at(0).authenticated);
  }
  EXPECT_EQ(w.devices.at(0).remembered.at(0).key, w.devices.at(1).remembered.at(0).key);
  EXPECT_EQ(copy_of(w.devices.at(0).remembered.at(0).key), w.air.last_key);
  EXPECT_EQ(w.devices.at(w.phone).remembered.at(0).peer, *w.hosts.at(w.sensor).own_address());

  // The next time, the key is there.
  w.again();
  const unsigned before = w.air.packets;
  w.secure(w.phone);
  EXPECT_EQ(w.air.packets, before);
  EXPECT_EQ(w.air.encryptions, 2U);
  w.expect_both(protection::encrypted);

  // The sensor asks, and the phone has the key.
  w.again();
  w.secure(w.sensor);
  w.expect_both(protection::encrypted);
  EXPECT_EQ(w.devices.at(w.phone).asked, 0U);

  // The sensor has forgotten it.
  w.again();
  w.devices.at(w.sensor).remembered.clear();
  w.secure(w.phone);
  EXPECT_EQ(w.devices.at(w.phone).troubles, std::vector<security_error>{security_error::key_missing});
  EXPECT_EQ(w.hosts.at(w.phone).protection_of(w.link(w.phone)), protection::none);
  w.devices.at(w.phone).remembered.clear();
  w.devices.at(w.phone).troubles.clear();
  w.secure(w.phone);
  w.expect_both(protection::encrypted);
}

TEST(BleSecurity, TheSensorAsks) {
  pair_of w({}, {});
  w.secure(w.sensor);
  EXPECT_EQ(w.devices.at(w.phone).asked, 1U);
  EXPECT_TRUE(w.devices.at(w.phone).worth.empty());
  w.secure(w.phone);
  w.expect_both(protection::encrypted);
}

TEST(BleSecurity, PeopleCompareNumbers) {
  for (const unsigned first : {0U, 1U}) { // who says yes first
    pair_of w({io_capability::display_yes_no, true}, {io_capability::keyboard_display});
    w.secure(w.phone);
    ASSERT_TRUE(w.devices.at(0).compares.has_value());
    EXPECT_EQ(w.devices.at(0).compares, w.devices.at(1).compares);
    EXPECT_TRUE(w.devices.at(first).worth.empty());
    for (const unsigned who : {first, 1U - first}) {
      EXPECT_EQ(w.hosts.at(who).enter_number(w.link(who), 1).error(), error::invalid_state);
      EXPECT_TRUE(w.hosts.at(who).same_number(w.link(who), true).has_value());
      w.run();
      EXPECT_EQ(w.hosts.at(who).same_number(w.link(who), true).error(), error::invalid_state);
    }
    w.expect_both(protection::authenticated);
    EXPECT_EQ(w.reads(control_handle), ble::att_error::unlikely); // the application's own answer
    w.again();
    w.secure(w.phone);
    w.expect_both(protection::authenticated);
  }
}

TEST(BleSecurity, PeopleSeeDifferentNumbers) {
  for (const unsigned who : {0U, 1U}) {
    pair_of w({io_capability::display_yes_no}, {io_capability::display_yes_no});
    w.secure(w.phone);
    ASSERT_TRUE(w.hosts.at(1U - who).same_number(w.link(1U - who), true).has_value());
    w.run();
    ASSERT_TRUE(w.hosts.at(who).same_number(w.link(who), false).has_value());
    w.run();
    w.expect_troubles(security_error::different_numbers, security_error::different_numbers);
  }
}

TEST(BleSecurity, PeopleTypeANumber) {
  struct way {
    io_capability sensor;
    io_capability phone;
  };
  for (const way &io : {way{io_capability::display, io_capability::keyboard_display},
                        way{io_capability::keyboard, io_capability::keyboard_display},
                        way{io_capability::display_yes_no, io_capability::keyboard},
                        way{io_capability::keyboard, io_capability::keyboard}}) {
    for (const int mistake : {0, 1, 1 << 19, -1}) { // in the first bit, in the last one, or none is typed
      pair_of w({io.sensor}, {io.phone});
      w.secure(w.phone);
      const optional<std::uint32_t> seen =
          w.devices.at(0).shown ? w.devices.at(0).shown : w.devices.at(1).shown; // none has a display: they choose one
      const std::uint32_t number = seen.value_or(123456U);
      unsigned typing = 0;
      for (const unsigned who : {0U, 1U}) {
        if (!w.devices.at(who).types) {
          continue;
        }
        ++typing;
        EXPECT_EQ(w.hosts.at(who).enter_number(w.link(who), 1'000'000U).error(), error::invalid_argument);
        EXPECT_EQ(w.hosts.at(who).same_number(w.link(who), true).error(), error::invalid_state);
        const auto wrong = static_cast<std::uint32_t>(mistake) ^ number;
        const optional<std::uint32_t> typed = mistake == -1                     ? optional<std::uint32_t>(nullopt)
                                              : typing == 1 && wrong < 1000000U ? optional<std::uint32_t>(wrong)
                                                                                : optional<std::uint32_t>(number);
        if (mistake > 0 && typing == 1 && wrong >= 1000000U) {
          continue; // not six digits
        }
        if (typing == 2 && mistake == -1) {
          continue; // the first one gave up already
        }
        EXPECT_TRUE(w.hosts.at(who).enter_number(w.link(who), typed).has_value());
        w.run();
      }
      EXPECT_GE(typing, 1U);
      if (mistake == 0) {
        w.expect_both(protection::authenticated);
      } else if (mistake == -1) {
        w.expect_troubles(security_error::entry_failed, security_error::entry_failed);
      } else if (!w.devices.at(0).troubles.empty()) {
        w.expect_troubles(security_error::wrong_confirmation, security_error::wrong_confirmation);
      } else {
        EXPECT_TRUE(w.devices.at(0).worth.empty());
      }
    }
  }
}

TEST(BleSecurity, WhoDoesNotWantTo) {
  {
    pair_of w({}, {});
    w.devices.at(w.sensor).willing = false;
    w.secure(w.phone);
    w.expect_troubles(security_error::not_allowed, security_error::not_allowed);
  }
  {
    pair_of w({io_capability::display, true}, {}); // the phone has no keys
    w.secure(w.phone);
    w.expect_troubles(security_error::not_good_enough, security_error::not_good_enough);
  }
  {
    pair_of w({}, {io_capability::keyboard, true});
    w.secure(w.phone);
    w.expect_troubles(security_error::not_good_enough, security_error::not_good_enough);
  }
  for (const unsigned who : {0U, 1U}) {
    pair_of w({}, {});
    w.devices.at(who).has_random = false;
    w.secure(w.phone);
    EXPECT_EQ(w.devices.at(who).troubles, std::vector<security_error>{security_error::no_random});
    EXPECT_EQ(w.devices.at(1U - who).troubles, std::vector<security_error>{security_error::unspecified});
  }
  {
    pair_of w({io_capability::none, false, false}, {}); // it does not remember
    w.secure(w.phone);
    w.expect_both(protection::encrypted);
    EXPECT_TRUE(w.devices.at(0).remembered.empty());
    EXPECT_TRUE(w.devices.at(1).remembered.empty());
  }
}

TEST(BleSecurity, ItIsOverAfterAWhile) {
  pair_of w({io_capability::display_yes_no}, {io_capability::display_yes_no});
  w.secure(w.phone);
  w.now = w.now + duration::from_secs(29);
  w.run();
  EXPECT_TRUE(w.devices.at(0).troubles.empty());
  ASSERT_TRUE(w.hosts.at(0).wake_at().has_value());
  w.now = *w.hosts.at(0).wake_at();
  w.run();
  w.expect_troubles(security_error::timed_out, security_error::timed_out);
  w.secure(w.phone); // not on this connection
  EXPECT_EQ(w.devices.at(0).troubles.size(), 1U);
  EXPECT_EQ(w.hosts.at(0).same_number(w.link(0), true).error(), error::invalid_state);
}

TEST(BleSecurity, ProtectedValuesAreNotToldOrWritten) {
  pair_of w({}, {});
  const bytes some = text("x");
  ASSERT_TRUE(w.hosts.at(w.phone).subscribe(w.link(w.phone), story_configuration, 1).has_value());
  EXPECT_EQ(w.answer(), ble::att_error::insufficient_authentication);
  ASSERT_TRUE(w.hosts.at(w.phone).write(w.link(w.phone), story_handle, view(some)).has_value());
  EXPECT_EQ(w.answer(), ble::att_error::insufficient_authentication);
  EXPECT_EQ(w.devices.at(w.sensor).story_value, text("once"));
  w.secure(w.phone);
  ASSERT_TRUE(w.hosts.at(w.phone).write(w.link(w.phone), story_handle, view(some)).has_value());
  EXPECT_EQ(w.answer(), ble::att_error::none);
  EXPECT_EQ(w.devices.at(w.sensor).story_value, some);

  // A value that is written in parts.
  array<std::byte, 64> room{};
  ble::gatt_server server(ble::gatt_table(vault), {}, room.as_span(), 50);
  ble::gatt_peer<4> peer;
  device app;
  array<std::byte, 50> out{};
  const bytes part = of({0x16, story_handle, 0, 0, 0, 1, 2, 3});
  EXPECT_EQ(server.answer(peer, view(part), out.as_span(), app), 5U);
  EXPECT_EQ(out[4], std::byte{5});
  peer.has = protection::encrypted;
  EXPECT_EQ(server.answer(peer, view(part), out.as_span(), app), part.size());
}

// ---- one side alone ----

using engine = ble::detail::pairing<crypto>;
const ble::address left = ble::address::from_random(1);
const ble::address right = ble::address::from_random(2);

/** @brief The two sides of a pairing, whose messages can be looked at and changed. */
struct two_sides {
  engine central;
  engine other;
  person phone;
  person sensor;
  two_sides(const ble::security_options &c, const ble::security_options &p) {
    central.begin(true, left, right, c);
    other.begin(false, right, left, p);
    phone.numbers = reloco::splitmix64(5);
  }
  static std::vector<bytes> take(engine &from) {
    std::vector<bytes> out;
    for (;;) {
      bytes m(engine::longest);
      const std::size_t n = from.next(span<std::byte>(m));
      if (n == 0) {
        return out;
      }
      m.resize(n);
      out.push_back(m);
    }
  }
  /** @brief Takes the messages to and fro; @p f may change one, and says whether it is to be delivered. */
  template <typename F> void run(F f) {
    for (bool some = true; some;) {
      some = false;
      for (bytes &m : take(central)) {
        some = true;
        if (f(true, m)) {
          other.received(1, view(m), sensor);
        }
      }
      for (bytes &m : take(other)) {
        some = true;
        if (f(false, m)) {
          central.received(1, view(m), phone);
        }
      }
    }
  }
};

TEST(BleSecurity, AnyOtherMessageEndsIt) {
  // Each message is changed in each of its bytes: nobody gets a key that the other one does not have.
  std::size_t total = 0;
  {
    two_sides t({}, {});
    t.central.start();
    t.run([&total](bool, bytes &m) {
      total += m.size();
      return true;
    });
    ASSERT_TRUE(t.central.has_key());
    ASSERT_TRUE(t.other.has_key());
    EXPECT_EQ(t.central.key(), t.other.key());
  }
  for (std::size_t which = 0; which < total; ++which) {
    two_sides t({}, {});
    t.central.start();
    std::size_t at = 0;
    unsigned code = 0;
    t.run([&at, &code, which](bool, bytes &m) {
      if (which >= at && which - at < m.size()) {
        code = std::to_integer<unsigned>(m.at(0));
        m.at(which - at) ^= std::byte{0x04};
      }
      at += m.size();
      return true;
    });
    if (t.central.has_key()) { // it is the last one to know
      ASSERT_TRUE(t.other.has_key()) << which;
      EXPECT_EQ(t.central.key(), t.other.key());
      EXPECT_LE(code, 2U) << "only what was said about remembering may be different: " << which;
    }
  }
}

TEST(BleSecurity, WhoCheatsIsRefused) {
  const auto tell = [](std::initializer_list<unsigned> request) {
    two_sides t({}, {});
    const bytes m = of(request);
    t.other.received(1, view(m), t.sensor);
    EXPECT_FALSE(t.other.is_busy());
    EXPECT_EQ(t.sensor.troubles.size(), 1U);
    const auto said = two_sides::take(t.other);
    EXPECT_EQ(said.size(), 1U);
    EXPECT_EQ(said.at(0).at(0), std::byte{5});
    return static_cast<security_error>(said.at(0).at(1));
  };
  EXPECT_EQ(tell({1, 3, 0, 0x01, 16, 0, 0}), security_error::not_good_enough); // the older way
  EXPECT_EQ(tell({1, 3, 0, 0x09, 7, 0, 0}), security_error::short_key);
  EXPECT_EQ(tell({1, 3, 0, 0x09, 15, 0, 0}), security_error::short_key);
  EXPECT_EQ(tell({1, 3, 1, 0x09, 16, 0, 0}), security_error::no_outside_data);
  EXPECT_EQ(tell({1, 5, 0, 0x09, 16, 0, 0}), security_error::bad_parameters);
  EXPECT_EQ(tell({1, 3, 0, 0x09, 17, 0, 0}), security_error::bad_parameters);
  EXPECT_EQ(tell({1, 3, 0, 0x09, 16, 0}), security_error::bad_parameters);

  // The same public key back (CVE-2020-26558), and one that is not on the curve (CVE-2018-5383).
  for (const bool reflect : {true, false}) {
    two_sides t({io_capability::keyboard}, {io_capability::display});
    t.central.start();
    bytes key;
    t.run([&key, reflect](bool central, bytes &m) {
      if (m.at(0) == std::byte{0x0C}) {
        if (central) {
          key = m;
        } else if (reflect) {
          m = key;
        } else {
          for (std::size_t i = 33; i < m.size(); ++i) {
            m.at(i) = std::byte{0};
          }
        }
      }
      return true;
    });
    EXPECT_EQ(t.phone.troubles, std::vector<security_error>{security_error::wrong_check});
    EXPECT_FALSE(t.phone.types);
  }
  // While the keys are there and the connection is not yet encrypted, nothing may come.
  for (unsigned code = 0; code < 0x12U; ++code) {
    for (const std::size_t size : {1U, 2U, 7U, 8U, 17U, 65U}) {
      two_sides t({}, {});
      t.central.start();
      t.run([](bool, bytes &) { return true; });
      ASSERT_TRUE(t.other.has_key());
      bytes m(size);
      m.at(0) = static_cast<std::byte>(code);
      t.other.received(1, view(m), t.sensor);
      EXPECT_EQ(t.other.has_key(), code == 0x0BU || code == 0x0EU) << code;
    }
  }
  // Nothing may come before its turn, or twice.
  for (const unsigned code : {0x01U, 0x02U, 0x03U, 0x04U, 0x08U, 0x09U, 0x0CU, 0x0DU, 0x20U}) {
    two_sides t({}, {});
    t.central.start();
    (void)two_sides::take(t.central);
    bytes m(code == 0x0C ? 65U : code == 0x02 ? 6U : code == 0x01 ? 7U : code == 0x09 ? 8U : 17U);
    m.at(0) = static_cast<std::byte>(code);
    t.central.received(1, view(m), t.phone);
    EXPECT_FALSE(t.central.is_busy()) << code;
    EXPECT_EQ(t.phone.troubles.size(), 1U) << code;
  }
}

TEST(BleSecurity, APhoneThatChangesItsAddress) {
  two_sides t({}, {});
  t.central.start();
  t.run([](bool central, bytes &m) {
    if (central && m.at(0) == std::byte{1}) {
      m.at(5) = std::byte{3}; // it has a key for its addresses
    }
    return true;
  });
  ASSERT_TRUE(t.other.has_key());
  t.other.encrypted(1, t.sensor);
  EXPECT_TRUE(t.sensor.remembered.empty());
  bytes m = of({0x08});
  const bytes secret = text("sixteen letters!");
  radio::add(m, view(secret));
  t.other.received(1, view(m), t.sensor);
  const ble::address own = address_of("00:11:22:33:44:55");
  m = of({0x09, 0});
  radio::put(m, own);
  t.other.received(1, view(m), t.sensor);
  ASSERT_EQ(t.sensor.remembered.size(), 1U);
  const ble::bond b = t.sensor.remembered.at(0);
  EXPECT_EQ(b.peer, own);
  EXPECT_EQ(copy_of(b.address_key), secret);
  EXPECT_FALSE(t.other.is_busy());

  // An address that is made with this key.
  typename crypto::blocks blocks{};
  key128 block{};
  block[13] = std::byte{0x41};
  block[15] = std::byte{9};
  const key128 k = ble::detail::reversed(span<const std::byte>(b.address_key));
  ASSERT_TRUE(blocks.begin(k.as_span()) && blocks.encrypt(block.as_span()));
  ble::address now{{0x41, 0, 9}, true};
  for (std::size_t i = 0; i < 3; ++i) {
    now.bytes[3 + i] = std::to_integer<std::uint8_t>(block[13 + i]);
  }
  EXPECT_TRUE(ble::is_from<crypto>(b, now));
  now.bytes[2] = 8;
  EXPECT_FALSE(ble::is_from<crypto>(b, now));
}

TEST(BleSecurity, ADeviceWithoutAKeyForItsAddress) {
  // Some send zeros as the key, and an address that they never use: they come back with the one that they have now.
  const ble::address other = address_of("00:11:22:33:44:55");
  ble::address keeps = left;
  keeps.random = true;
  keeps.bytes[0] = 0xC1;
  ble::address changes = keeps;
  changes.bytes[0] = 0x41;
  for (const ble::address &now : {keeps, changes}) {
    two_sides t({}, {});
    t.central.begin(true, now, right, {});
    t.other.begin(false, right, now, {});
    t.central.start();
    t.run([](bool central, bytes &m) {
      if (central && m.at(0) == std::byte{1}) {
        m.at(5) = std::byte{3};
      }
      return true;
    });
    ASSERT_TRUE(t.other.has_key());
    t.other.encrypted(1, t.sensor);
    bytes m(17);
    m.at(0) = std::byte{8};
    t.other.received(1, view(m), t.sensor);
    m = of({0x09, 0});
    radio::put(m, other);
    t.other.received(1, view(m), t.sensor);
    ASSERT_EQ(t.sensor.remembered.size(), 1U);
    EXPECT_EQ(t.sensor.remembered.at(0).peer, now == keeps ? keeps : other);
  }
}

} // namespace
