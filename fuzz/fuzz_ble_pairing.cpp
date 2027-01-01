// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ble_security.hpp: two devices pair, and somebody between them changes, drops, repeats and makes up messages, while
// the users say and type what they like.
//
// Checked: who knows a key shares it with the other one, or has none; the central only after the other one; only digits
// that are the same are worth more than none; a pairing always ends.

#include "../tests/ble_toy_crypto.hpp"
#include "fuzz_common.hpp"

#include <reloco/ble_security.hpp>

#include <cstdint>

namespace ble = reloco::ble;
using reloco::array;
using reloco::duration;
using reloco::instant;
using reloco::nullopt;
using reloco::optional;
using reloco::span;

namespace {

using engine = ble::detail::pairing<ble_test::toy_crypto>;

struct user : ble::secure_application {
  std::uint64_t numbers{0};
  optional<std::uint32_t> shown{};
  optional<std::uint32_t> compares{};
  bool types{false};
  unsigned ends{0};
  optional<ble::bond> remembered{};

  bool random(span<std::byte> out) noexcept {
    for (std::byte &b : out) {
      numbers = numbers * 6364136223846793005U + 1442695040888963407U;
      b = static_cast<std::byte>(numbers >> 56U);
    }
    return true;
  }
  bool may_pair(ble::link_id) noexcept { return true; }
  void paired(ble::link_id, const ble::bond &b) noexcept { remembered = b; }
  void not_secured(ble::link_id, ble::security_error) noexcept { ++ends; }
  void show_number(ble::link_id, std::uint32_t n) noexcept { shown = n; }
  void enter_number(ble::link_id) noexcept { types = true; }
  void compare_number(ble::link_id, std::uint32_t n) noexcept { compares = n; }
};
struct side {
  engine pair;
  user person;
  array<std::byte, engine::longest> out{};
  std::size_t size{0};
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  array<side, 2> sides{}; // the first one is the central
  const array<ble::address, 2> names{{ble::address::from_random(1), ble::address::from_random(2)}};
  for (std::size_t i = 0; i < 2; ++i) {
    const std::uint8_t how = in.take_byte();
    ble::security_options o;
    o.io = static_cast<ble::io_capability>(how % 5U);
    o.authenticated = (how & 0x40U) != 0;
    o.remember = (how & 0x80U) == 0;
    sides[i].pair.begin(i == 0, names[i], names[1U - i], o);
    sides[i].person.numbers = i + 1U;
  }
  sides[0].pair.start();
  instant now;
  bool touched = false; // somebody was between them
  for (unsigned turns = 0; turns < 400U && (in.size() > 0 || turns < 200U); ++turns) {
    const std::uint8_t what = in.take_byte(); // 0 when there is no more: all goes as it should
    const std::size_t me = turns % 2U;
    side &s = sides[me];
    side &other = sides[1U - me];
    s.size = s.pair.next(s.out.as_span());
    if (s.size != 0) {
      const auto m = s.out.as_span().first(s.size);
      if ((what & 7U) == 1U) {
        m[in.take_byte() % s.size] ^= static_cast<std::byte>(in.take_byte());
        touched = true;
      } else if ((what & 7U) == 2U) {
        for (std::byte &b : m) {
          b = static_cast<std::byte>(in.take_byte());
        }
        touched = true;
      }
      if ((what & 7U) != 3U) {
        other.pair.received(1, m, other.person);
      }
      if ((what & 7U) == 4U) {
        touched = true;
        other.pair.received(1, m, other.person);
      }
    }
    if ((what & 8U) == 0) { // the user does what they should
      if (s.person.types) {
        s.person.types = false;
        const auto digits = other.person.shown.value_or(4711U);
        s.pair.typed(1, (what & 0x10U) != 0 ? optional<std::uint32_t>(digits ^ 1U) : optional<std::uint32_t>(digits),
                     s.person);
      }
      if (s.person.compares && other.person.compares) {
        (void)s.pair.same_number(s.person.compares == other.person.compares);
      }
    }
    if ((what & 0x20U) != 0) {
      now = now + duration::from_secs(16);
    }
    for (side &x : sides) {
      x.pair.tick(1, now, x.person);
    }
    engine &central = sides[0].pair;
    engine &peripheral = sides[1].pair;
    if (central.has_key()) {
      RELOCO_FUZZ_CHECK(peripheral.has_key() || sides[1].person.ends != 0 || touched);
      if (peripheral.has_key()) {
        RELOCO_FUZZ_CHECK(central.key() == peripheral.key());
        RELOCO_FUZZ_CHECK(touched || central.is_authenticated() == peripheral.is_authenticated());
      }
    }
    if (central.take_encrypt() && peripheral.has_key() && (what & 0x40U) == 0) {
      peripheral.encrypted(1, sides[1].person);
      central.encrypted(1, sides[0].person);
    }
  }
  // Nobody waits for ever.
  for (unsigned i = 0; i < 2; ++i) {
    now = now + duration::from_secs(31);
    for (side &x : sides) {
      x.pair.tick(1, now, x.person);
    }
  }
  RELOCO_FUZZ_CHECK(!sides[0].pair.is_busy() && !sides[1].pair.is_busy());
  if (sides[0].person.remembered && sides[1].person.remembered) {
    RELOCO_FUZZ_CHECK(sides[0].person.remembered->key == sides[1].person.remembered->key);
  }
  return 0;
}
