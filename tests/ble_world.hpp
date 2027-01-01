// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// Bluetooth devices for the tests of ble_host.hpp: a host, an application that notes what it is told, a controller that
// is as strict as a real one, and a radio between them.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/ble_host.hpp>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace ble_test {

namespace ble = reloco::ble;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::optional;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

inline bytes of(std::initializer_list<unsigned> values) {
  bytes b;
  for (const unsigned v : values) {
    b.push_back(static_cast<std::byte>(v));
  }
  return b;
}
inline bytes copy(span<const std::byte> s) {
  bytes b;
  for (const std::byte v : s) {
    b.push_back(v);
  }
  return b;
}
inline span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
inline bytes text(string_view s) {
  bytes b;
  for (const char c : s) {
    b.push_back(static_cast<std::byte>(c));
  }
  return b;
}
/** @brief The first of those that wait, of which there is one. */
template <typename T> T take_front(std::deque<T> &waiting) {
  T first = waiting.at(0);
  RELOCO_UNSAFE("`at` has found one") { waiting.pop_front(); }
  return first;
}
template <typename T> T last_of(const std::vector<T> &all) { return all.at(all.size() - 1U); }
inline std::string str(string_view s) {
  std::string out;
  for (const char c : s) {
    out.push_back(c);
  }
  return out;
}

// ---- the services of the devices here ----

enum : std::uint16_t { rate = 1, place, control, secret, story };
constexpr ble::uuid own_service(reloco::uuid::literal("6e400001-b5a3-f393-e0a9-e50e24dcca9e"));
constexpr ble::uuid own_value(reloco::uuid::literal("6e400002-b5a3-f393-e0a9-e50e24dcca9e"));
constexpr array<ble::characteristic, 3> pulse{{
    {rate, 0x2A37, ble::notify | ble::indicate},
    {place, 0x2A38, ble::read, "where"},
    {control, 0x2A39, ble::write | ble::write_without_response},
}};
constexpr array<ble::characteristic, 2> own{{
    {story, own_value, ble::read | ble::write},
    {secret, 0x2A3D, ble::write},
}};
constexpr array<ble::service, 2> services{{{0x180D, pulse}, {own_service, own}}};

/** @brief Notes what it is told, and has values. */
template <typename Base> struct basic_device : Base {
  bool is_ready{false};
  std::vector<std::pair<unsigned, unsigned>> failures;
  std::vector<ble::address> heard;
  std::string heard_name;
  std::map<unsigned, ble::link_info> links;
  std::vector<unsigned> gone;
  unsigned writables{0};
  unsigned confirmations{0};
  bytes story_value{text("once")};
  bytes control_value;
  unsigned wants{0};
  std::vector<std::pair<unsigned, unsigned>> services_found;
  std::vector<std::pair<ble::uuid, unsigned>> values_found;
  std::vector<std::pair<ble::uuid, unsigned>> descriptors_found;
  bytes got;
  std::vector<ble::att_error> dones;
  std::vector<bytes> notes;

  void ready() noexcept { is_ready = true; }
  void failed(std::uint16_t command, std::uint8_t status) noexcept { failures.emplace_back(command, status); }
  void advertised(const ble::report &r) noexcept {
    heard.push_back(r.from);
    if (const auto n = ble::name_of(r.data)) {
      heard_name = str(*n);
    }
  }
  void connected(ble::link_id link, const ble::link_info &info) noexcept { links[link] = info; }
  void disconnected(ble::link_id link, std::uint8_t reason) noexcept {
    links.erase(link);
    gone.push_back(reason);
  }
  void writable(ble::link_id) noexcept { ++writables; }
  ble::read_result read(ble::link_id link, std::uint16_t id, std::size_t offset, span<std::byte> out) noexcept {
    EXPECT_EQ(links.count(link), 1U) << "asked before it knew";
    if (id == place) {
      return ble::give(view(of({2})), offset, out);
    }
    return id == story ? ble::give(view(story_value), offset, out) : ble::refuse(ble::att_error::unlikely);
  }
  ble::att_error write(ble::link_id, std::uint16_t id, span<const std::byte> value) noexcept {
    if (id == story) {
      story_value = copy(value);
      return ble::att_error::none;
    }
    if (id == control) {
      control_value = copy(value);
      return ble::att_error::none;
    }
    return static_cast<ble::att_error>(0x80);
  }
  void subscribed(ble::link_id, std::uint16_t id, unsigned how) noexcept {
    EXPECT_EQ(id, rate);
    wants = how;
  }
  void confirmed(ble::link_id, std::uint16_t) noexcept { ++confirmations; }
  void found_service(ble::link_id, const ble::uuid &, std::uint16_t first, std::uint16_t last) noexcept {
    services_found.emplace_back(first, last);
  }
  void found_characteristic(ble::link_id, const ble::uuid &type, ble::property, std::uint16_t handle) noexcept {
    values_found.emplace_back(type, handle);
  }
  void found_descriptor(ble::link_id, const ble::uuid &type, std::uint16_t handle) noexcept {
    descriptors_found.emplace_back(type, handle);
  }
  void value(ble::link_id, std::uint16_t, std::size_t offset, span<const std::byte> part) noexcept {
    EXPECT_EQ(offset, got.size());
    for (const std::byte b : part) {
      got.push_back(b);
    }
  }
  void done(ble::link_id, ble::att_error why) noexcept { dones.push_back(why); }
  void notified(ble::link_id, std::uint16_t, span<const std::byte> v) noexcept { notes.push_back(copy(v)); }
};
using device = basic_device<ble::application>;

// ---- a radio ----

/** @brief A controller, as strict as a real one. */
struct controller {
  ble::address address{};
  unsigned part = 27;         // the longest packet that it takes
  unsigned buffers = 4;       // and how many
  bool shared = false;        // it has only the buffers of classic Bluetooth
  std::deque<bytes> events{}; // for the host; the first byte says what it is
  bool advertising = false;
  bool connectable = true;
  bool scanning = false;
  bool parameters_set = false;
  optional<ble::address> wanted{}; // it is connecting
  bytes ad{};
  bytes answer{};
  unsigned held = 0; // packets that are not yet sent
  unsigned resets = 0;
  unsigned silent = 0;                                       // so many commands get no answer
  std::map<unsigned, std::pair<unsigned, unsigned>> links{}; // handle: the other controller, and its handle
};

class radio {
public:
  std::vector<controller> all;
  bool stuck = false; // no packet gets through

  static void done(controller &c, unsigned opcode, const bytes &answer) {
    bytes e = of({4, 0x0E, 3U + static_cast<unsigned>(answer.size()), 1, opcode & 255U, opcode >> 8U});
    add(e, view(answer));
    c.events.push_back(e);
  }
  static void begun(controller &c, unsigned opcode, unsigned status) {
    c.events.push_back(of({4, 0x0F, 4, status, 1, opcode & 255U, opcode >> 8U}));
  }
  static void put(bytes &b, const ble::address &a) {
    for (std::size_t i = 6; i-- > 0;) {
      b.push_back(static_cast<std::byte>(a.bytes[i]));
    }
  }
  static void add(bytes &b, span<const std::byte> more) {
    for (const std::byte v : more) {
      b.push_back(v);
    }
  }
  static unsigned at16(const bytes &b, std::size_t at) {
    return std::to_integer<unsigned>(b.at(at)) | std::to_integer<unsigned>(b.at(at + 1)) << 8U;
  }
  void command(std::size_t who, const bytes &p) {
    controller &c = all.at(who);
    const unsigned opcode = at16(p, 0);
    ASSERT_EQ(std::to_integer<std::size_t>(p.at(2)) + 3U, p.size());
    if (c.silent != 0) {
      --c.silent;
      return;
    }
    const auto no = of({0x0C}); // not now
    switch (opcode) {
    case 0x0C03:
      c.advertising = c.scanning = c.parameters_set = false;
      c.held = 0;
      ++c.resets;
      done(c, opcode, of({0}));
      break;
    case 0x2002:
      done(c, opcode, c.shared ? of({0, 0, 0, 0}) : of({0, c.part, 0, c.buffers}));
      break;
    case 0x1005:
      done(c, opcode, of({0, c.part, 0, 64, c.buffers, 0, 0, 0}));
      break;
    case 0x1009: {
      bytes a = of({0});
      put(a, c.address);
      done(c, opcode, a);
      break;
    }
    case 0x2005:
      EXPECT_EQ(p.size(), 9U);
      c.address = ble::address::from(view(p).subspan(3, 6), true);
      done(c, opcode, of({0}));
      break;
    case 0x0C01:
    case 0x2001:
      EXPECT_EQ(p.size(), 11U);
      done(c, opcode, of({0}));
      break;
    case 0x2006:
      EXPECT_EQ(p.size(), 18U);
      c.connectable = p.at(7) == std::byte{0};
      c.parameters_set = !c.advertising;
      done(c, opcode, c.advertising ? no : of({0}));
      break;
    case 0x2008:
    case 0x2009:
      EXPECT_EQ(p.size(), 35U);
      (opcode == 0x2008 ? c.ad : c.answer) = copy(view(p).subspan(4, std::to_integer<std::size_t>(p.at(3))));
      done(c, opcode, of({0}));
      break;
    case 0x200A:
      EXPECT_EQ(p.size(), 4U);
      EXPECT_NE(c.advertising, p.at(3) == std::byte{1});
      EXPECT_TRUE(c.parameters_set);
      c.advertising = p.at(3) == std::byte{1};
      done(c, opcode, of({0}));
      break;
    case 0x200B:
      EXPECT_EQ(p.size(), 10U);
      done(c, opcode, c.scanning ? no : of({0}));
      EXPECT_FALSE(c.scanning);
      break;
    case 0x200C:
      EXPECT_EQ(p.size(), 5U);
      EXPECT_NE(c.scanning, p.at(3) == std::byte{1});
      c.scanning = p.at(3) == std::byte{1};
      done(c, opcode, of({0}));
      break;
    case 0x200D:
      EXPECT_EQ(p.size(), 28U);
      EXPECT_FALSE(c.wanted.has_value());
      c.wanted = ble::address::from(view(p).subspan(9, 6), p.at(8) == std::byte{1});
      begun(c, opcode, 0);
      break;
    case 0x200E:
      done(c, opcode, c.wanted ? of({0}) : no);
      if (c.wanted) {
        bytes e = of({4, 0x3E, 19, 1, 2});
        e.resize(22);
        c.events.push_back(e);
        c.wanted = reloco::nullopt;
      }
      break;
    case 0x2019: { // encrypt with this key
      EXPECT_EQ(p.size(), 31U);
      begun(c, opcode, 0);
      const unsigned handle = at16(p, 3);
      const auto other = c.links.at(handle);
      keys[{static_cast<unsigned>(who), handle}] = copy(view(p).subspan(15));
      bytes e = of({4, 0x3E, 13, 5, other.second & 255U, other.second >> 8U});
      e.resize(16);
      all.at(other.first).events.push_back(e);
      break;
    }
    case 0x201A: // the other side has this one
    case 0x201B: {
      EXPECT_EQ(p.size(), opcode == 0x201A ? 21U : 5U);
      const unsigned handle = at16(p, 3);
      done(c, opcode, of({0, handle & 255U, handle >> 8U}));
      const auto other = c.links.at(handle);
      const bytes theirs = keys[{other.first, other.second}];
      const bool good = opcode == 0x201A && copy(view(p).subspan(5)) == theirs;
      const unsigned status = good ? 0U : opcode == 0x201A ? 0x3DU : 6U;
      last_key = good ? theirs : bytes();
      if (good) {
        c.events.push_back(of({4, 8, 4, 0, handle & 255U, handle >> 8U, 1}));
      }
      encryptions += good ? 1U : 0U;
      all.at(other.first)
          .events.push_back(of({4, 8, 4, status, other.second & 255U, other.second >> 8U, good ? 1U : 0U}));
      break;
    }
    case 0x2022:
      begun(c, opcode, 1); // it is an old one
      break;
    case 0x2013:
      begun(c, opcode, 0);
      updates.push_back(at16(p, 5));
      break;
    case 0x0406:
      begun(c, opcode, c.links.count(at16(p, 3)) != 0 ? 0 : 2);
      if (c.links.count(at16(p, 3)) != 0) {
        cut(who, at16(p, 3), 0x16, 0x13);
      }
      break;
    default:
      ADD_FAILURE() << "command " << std::hex << opcode;
    }
  }
  /** @brief Ends a connection, which both see. */
  void cut(std::size_t who, unsigned handle, unsigned here, unsigned there) {
    const auto other = all.at(who).links.at(handle);
    all.at(who).links.erase(handle);
    all.at(other.first).links.erase(other.second);
    all.at(who).held = all.at(other.first).held = 0;
    all.at(who).events.push_back(of({4, 5, 4, 0, handle & 255U, handle >> 8U, here}));
    all.at(other.first).events.push_back(of({4, 5, 4, 0, other.second & 255U, other.second >> 8U, there}));
  }
  void data(std::size_t who, const bytes &p) {
    controller &c = all.at(who);
    const unsigned handle = at16(p, 0) & 0xFFFU;
    ASSERT_EQ(at16(p, 2) + 4U, p.size());
    EXPECT_LE(at16(p, 2), c.part);
    EXPECT_LT(c.held, c.buffers);
    if (c.links.count(handle) == 0) {
      return;
    }
    ++c.held;
    ++packets;
    waiting.push_back({who, handle, p});
  }
  /** @brief Sends what waits, and lets devices meet. */
  void step() {
    while (!stuck && !waiting.empty()) {
      const packet w = take_front(waiting);
      controller &c = all.at(w.who);
      if (c.links.count(w.handle) == 0) {
        continue;
      }
      --c.held;
      c.events.push_back(of({4, 0x13, 5, 1, w.handle & 255U, w.handle >> 8U, 1, 0}));
      const auto other = c.links.at(w.handle);
      bytes p = of({2});
      add(p, view(w.bytes));
      const unsigned first = (at16(w.bytes, 0) & 0x1000U) != 0 ? 0x1000U : 0x2000U; // as controllers say it
      p.at(1) = static_cast<std::byte>(other.second & 255U);
      p.at(2) = static_cast<std::byte>((other.second | first) >> 8U);
      all.at(other.first).events.push_back(p);
    }
    for (std::size_t a = 0; a < all.size(); ++a) {
      for (std::size_t b = 0; b < all.size(); ++b) {
        meet(a, b);
      }
    }
  }
  unsigned packets = 0;
  unsigned encryptions = 0;
  bytes last_key;
  std::map<std::pair<unsigned, unsigned>, bytes> keys; // what a central wants to encrypt with
  std::vector<unsigned> updates;

private:
  struct packet {
    std::size_t who;
    unsigned handle;
    std::vector<std::byte> bytes;
  };
  void meet(std::size_t from, std::size_t to) {
    if (from == to || !all.at(from).advertising) {
      return;
    }
    if (all.at(to).scanning) {
      for (const bool second : {false, true}) {
        const bytes d = second ? all.at(from).answer : all.at(from).ad;
        const unsigned kind = second ? 4U : all.at(from).connectable ? 0U : 2U;
        bytes e =
            of({4, 0x3E, 12U + static_cast<unsigned>(d.size()), 2, 1, kind, all.at(from).address.random ? 1U : 0U});
        put(e, all.at(from).address);
        e.push_back(static_cast<std::byte>(d.size()));
        add(e, view(d));
        e.push_back(std::byte{0xC4}); // -60 dBm
        all.at(to).events.push_back(e);
      }
    }
    if (all.at(to).wanted == all.at(from).address && all.at(from).connectable) {
      const unsigned ha = next_++;
      const unsigned hb = next_++;
      all.at(from).links[ha] = {static_cast<unsigned>(to), hb};
      all.at(to).links[hb] = {static_cast<unsigned>(from), ha};
      all.at(from).advertising = false;
      all.at(to).wanted = reloco::nullopt;
      for (const bool central : {false, true}) {
        const unsigned h = central ? hb : ha;
        const ble::address peer = central ? all.at(from).address : all.at(to).address;
        bytes e = of({4, 0x3E, 19, 1, 0, h & 255U, h >> 8U, central ? 0U : 1U, peer.random ? 1U : 0U});
        put(e, peer);
        e.resize(22);
        all.at(central ? to : from).events.push_back(e);
      }
    }
  }
  std::deque<packet> waiting;
  unsigned next_ = 0x40;
};

/** @brief Devices, each with its host and its controller, and a clock for all. */
template <typename Host = ble::host<2, 100, 3, 4>, typename Device = device> struct world {
  radio air;
  std::deque<Host> hosts;
  std::deque<Device> devices;
  std::deque<ble::h4_reader<>> readers;
  instant now;
  array<std::byte, 600> long_write{};

  std::size_t
  add(optional<ble::address> own_address = {}, const ble::security_options &pairing = {},
      span<const ble::service> served RELOCO_LIFETIME_CAPTURE_BY_THIS = span<const ble::service>(services)) {
    controller c;
    c.address.bytes[5] = static_cast<std::uint8_t>(hosts.size() + 1U);
    c.address.bytes[0] = 0x10;
    air.all.push_back(c);
    ble::options o;
    o.random_address = own_address;
    o.long_write = long_write.as_span();
    o.me.name = "Pulse of somebody";
    o.pairing = pairing;
    hosts.emplace_back(o, served);
    devices.emplace_back();
    readers.emplace_back();
    return hosts.size() - 1U;
  }
  /** @brief Until nobody has anything to do; advertisements do not count. */
  void run() {
    for (unsigned quiet = 0, turns = 0; quiet < 3; ++turns) {
      ASSERT_LT(turns, 5000U) << "they never come to rest";
      ++quiet;
      for (std::size_t i = 0; i < hosts.size(); ++i) {
        while (const auto p = hosts.at(i).poll(devices.at(i), now)) {
          quiet = 0;
          p->type == ble::hci_type::command ? air.command(i, copy(p->bytes)) : air.data(i, copy(p->bytes));
        }
        while (!air.all.at(i).events.empty()) {
          const bytes e = take_front(air.all.at(i).events);
          quiet = e.at(1) == std::byte{0x3E} && e.at(3) == std::byte{2} ? quiet : 0;
          // In two pieces, as a serial line does.
          const std::size_t half = e.size() / 2U;
          for (auto part : {view(e).first(half), view(e).subspan(half)}) {
            while (const auto p = readers.at(i).take(part)) {
              hosts.at(i).received(*p, devices.at(i));
            }
          }
        }
      }
      air.step();
    }
  }
  [[nodiscard]] ble::link_id link(std::size_t i) const {
    for (const auto &[id, info] : devices.at(i).links) {
      return static_cast<ble::link_id>(id);
    }
    return 0;
  }
  /** @brief The first one is found by the second one, which connects. */
  void join(std::size_t a, std::size_t b) {
    ASSERT_TRUE(hosts.at(a).advertise(ble::advertisement().flags().service(0x180D)).has_value());
    run();
    ASSERT_TRUE(hosts.at(b).connect(*hosts.at(a).own_address()).has_value());
    run();
    ASSERT_EQ(devices.at(a).links.size(), 1U);
    ASSERT_GE(devices.at(b).links.size(), 1U);
  }
};

} // namespace ble_test
