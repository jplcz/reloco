// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// ble.hpp, ble_gatt.hpp, ble_host.hpp: packets as the specification has them, and hosts that meet over a radio of
// simulated controllers, which notice when a host breaks their rules.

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

namespace {

namespace ble = reloco::ble;
using reloco::array;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::optional;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

bytes of(std::initializer_list<unsigned> values) {
  bytes b;
  for (const unsigned v : values) {
    b.push_back(static_cast<std::byte>(v));
  }
  return b;
}
bytes copy(span<const std::byte> s) {
  bytes b;
  for (const std::byte v : s) {
    b.push_back(v);
  }
  return b;
}
span<const std::byte> view(const bytes &b RELOCO_LIFETIMEBOUND) { return span<const std::byte>(b); }
bytes text(string_view s) {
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
std::string str(string_view s) {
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
struct device : ble::application {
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
template <typename Host = ble::host<2, 100, 3, 4>> struct world {
  radio air;
  std::deque<Host> hosts;
  std::deque<device> devices;
  std::deque<ble::h4_reader<>> readers;
  instant now;
  array<std::byte, 600> long_write{};

  std::size_t add(optional<ble::address> own_address = {}) {
    controller c;
    c.address.bytes[5] = static_cast<std::uint8_t>(hosts.size() + 1U);
    c.address.bytes[0] = 0x10;
    air.all.push_back(c);
    ble::options o;
    o.random_address = own_address;
    o.long_write = long_write.as_span();
    o.me.name = "Pulse of somebody";
    hosts.emplace_back(o, span<const ble::service>(services));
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

// ---- the small parts ----

TEST(Ble, AUuidIsShortIfTheSigGaveIt) {
  const ble::uuid heart(0x180D);
  EXPECT_EQ(copy(heart.bytes()), of({0x0D, 0x18}));
  EXPECT_EQ(heart.full(), reloco::uuid::literal("0000180d-0000-1000-8000-00805f9b34fb"));
  EXPECT_EQ(ble::uuid(heart.full()), heart);
  EXPECT_EQ(ble::uuid(heart.full()).assigned().value_or(0), 0x180D);
  EXPECT_FALSE(own_service.is_short());
  EXPECT_EQ(own_service.bytes().size(), 16U);
  EXPECT_EQ(own_service.bytes()[0], std::byte{0x9E});
  EXPECT_EQ(ble::uuid::from(own_service.bytes()), own_service);
  EXPECT_FALSE(ble::uuid::from(view(of({1, 2, 3}))).has_value());
}

TEST(Ble, AnAddressIsReadAndWritten) {
  const auto a = ble::address::parse("C0:1a:22:33:44:5F", true);
  ASSERT_TRUE(a.has_value());
  EXPECT_EQ(a->bytes[0], 0xC0);
  EXPECT_EQ(a->bytes[5], 0x5F);
  const auto t = a->text();
  EXPECT_EQ(std::string(t.begin(), t.end()), "C0:1A:22:33:44:5F");
  for (const char *bad : {"", "C0:1a:22:33:44", "C0:1a:22:33:44:5G", "C0.1a:22:33:44:5F", "C0:1a:22:33:44:5F0"}) {
    EXPECT_FALSE(ble::address::parse(bad).has_value()) << bad;
  }
  const auto r = ble::address::from_random(0x123456789ABCDEFULL);
  EXPECT_TRUE(r.random);
  EXPECT_EQ(r.bytes[0] & 0xC0U, 0xC0U);
}

TEST(Ble, AnAdvertisementHasTheBytesOfTheSpecification) {
  ble::advertisement ad;
  ad.flags().name("Pulse").service(0x180D);
  EXPECT_TRUE(ad.complete());
  EXPECT_EQ(copy(ad.bytes()), of({2, 1, 6, 6, 9, 'P', 'u', 'l', 's', 'e', 3, 2, 0x0D, 0x18}));
  EXPECT_TRUE(ble::has_service(ad.bytes(), 0x180D));
  EXPECT_FALSE(ble::has_service(ad.bytes(), 0x180F));
  EXPECT_EQ(str(ble::name_of(ad.bytes()).value_or("?")), "Pulse");

  ble::advertisement more;
  more.service(own_service).name("a name that is too long for it");
  EXPECT_TRUE(more.complete()); // shortened
  EXPECT_EQ(more.bytes().size(), 31U);
  EXPECT_TRUE(ble::has_service(more.bytes(), own_service));
  EXPECT_EQ(str(ble::name_of(more.bytes()).value_or("?")), "a name that");
  more.manufacturer(0x1234, view(of({1})));
  EXPECT_FALSE(more.complete());
  EXPECT_EQ(more.bytes().size(), 31U);

  ble::advertisement split; // not within a character
  split.part(ble::ad_type::manufacturer, view(bytes(24))).name("ab\xC3\xA9");
  EXPECT_EQ(str(ble::name_of(split.bytes()).value_or("?")), "ab");
}

TEST(Ble, ABrokenAdvertisementEndsEarly) {
  for (const auto &[b, parts] : std::initializer_list<std::pair<bytes, unsigned>>{{{}, 0},
                                                                                  {of({0}), 0},
                                                                                  {of({1}), 0},
                                                                                  {of({5, 9, 'a'}), 0},
                                                                                  {of({1, 9}), 1},
                                                                                  {of({2, 1, 6, 9, 9}), 1},
                                                                                  {of({2, 1, 6, 0, 0, 0}), 1}}) {
    unsigned n = 0;
    for (const ble::ad_part p : ble::ad_parts(view(b))) {
      n += p.data.size() < 31U ? 1U : 100U;
    }
    EXPECT_EQ(n, parts);
  }
}

TEST(Ble, TheSerialLineIsReadByteByByte) {
  ble::h4_reader<> reader;
  const bytes in = of({4, 0x0E, 1, 7, 2, 0x40, 0x20, 2, 0, 8, 9, 4, 0x10, 0});
  std::vector<bytes> got;
  for (const std::byte b : in) {
    auto one = span<const std::byte>(&b, 1);
    while (const auto p = reader.take(one)) {
      got.push_back(copy(p->bytes));
    }
  }
  ASSERT_EQ(got.size(), 3U);
  EXPECT_EQ(got.at(0), of({0x0E, 1, 7}));
  EXPECT_EQ(got.at(1), of({0x40, 0x20, 2, 0, 8, 9}));
  EXPECT_EQ(got.at(2), of({0x10, 0}));

  bytes long_one = of({2, 0x40, 0x20, 0x2C, 1}); // 300 bytes
  long_one.resize(305);
  long_one.push_back(std::byte{4});
  long_one.push_back(std::byte{0x10});
  long_one.push_back(std::byte{0});
  auto rest = view(long_one);
  EXPECT_EQ(reader.take(rest).error(), error::capacity_exceeded);
  const auto next = reader.take(rest);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->bytes.size(), 2U);
  auto wrong = view(in).subspan(1);
  EXPECT_EQ(reader.take(wrong).error(), error::bad_message);
}

// ---- GATT, message by message ----

struct server_test {
  device app;
  array<std::byte, 64> room{};
  ble::gatt_server server{ble::gatt_table(services), {"Pulse", 0x0340}, room.as_span(), 100};
  ble::gatt_peer<4> peer{};
  server_test() { app.links[0] = {}; }
  ~server_test() = default;
  server_test(const server_test &) = delete; // it borrows its own room
  server_test &operator=(const server_test &) = delete;
  bytes ask(std::initializer_list<unsigned> message) { return ask(of(message)); }
  bytes ask(const bytes &message) {
    array<std::byte, 100> out{};
    const std::size_t n = server.answer(peer, view(message), out.as_span(), app);
    return copy(span<const std::byte>(out).first(n));
  }
};

TEST(BleGatt, TheTableHasHandles) {
  // 1-5: Generic Access with two values; 6: Generic Attribute; 7: heart rate; 16: one's own.
  const ble::gatt_table t{services};
  EXPECT_EQ(t.configurations(), 1U);
  EXPECT_EQ(t.find(6)->in->type, ble::uuid(0x1801));
  EXPECT_EQ(t.find(7)->last, 15U);
  EXPECT_EQ(t.find(10)->what, ble::attribute::kind::configuration);
  EXPECT_EQ(t.find(13)->what, ble::attribute::kind::description);
  EXPECT_EQ(t.find_id(control)->value.handle, 15U);
  EXPECT_FALSE(t.find(0).has_value());
  EXPECT_TRUE(t.find(20).has_value());
  EXPECT_FALSE(t.find(21).has_value());
  EXPECT_FALSE(t.find_id(99).has_value());
}

TEST(BleGatt, ItAnswersAsTheSpecificationHasIt) {
  server_test s;
  // All services: those with short types first, then the one with a long type.
  EXPECT_EQ(s.ask({0x10, 1, 0, 0xFF, 0xFF, 0, 0x28}),
            of({0x11, 6, 1, 0, 5, 0, 0, 0x18, 6, 0, 6, 0, 1, 0x18, 7, 0, 15, 0, 0x0D, 0x18}));
  const bytes last = s.ask({0x10, 16, 0, 0xFF, 0xFF, 0, 0x28});
  ASSERT_EQ(last.size(), 22U);
  EXPECT_EQ(last.at(1), std::byte{20});
  EXPECT_EQ(last.at(4), std::byte{20});
  EXPECT_EQ(s.ask({0x10, 21, 0, 0xFF, 0xFF, 0, 0x28}), of({1, 0x10, 21, 0, 0x0A}));
  EXPECT_EQ(s.ask({0x10, 1, 0, 0xFF, 0xFF, 1, 0x28}), of({1, 0x10, 1, 0, 0x10}));
  EXPECT_EQ(s.ask({0x10, 5, 0, 4, 0, 0, 0x28}), of({1, 0x10, 5, 0, 1}));
  // By type.
  EXPECT_EQ(s.ask({0x06, 1, 0, 0xFF, 0xFF, 0, 0x28, 0x0D, 0x18}), of({0x07, 7, 0, 15, 0}));
  EXPECT_EQ(s.ask({0x06, 1, 0, 0xFF, 0xFF, 0, 0x28, 0x0E, 0x18}), of({1, 6, 1, 0, 0x0A}));
  // Characteristics: what may be done, the handle, the type; as many as fit into 23 bytes.
  EXPECT_EQ(s.ask({0x08, 7, 0, 15, 0, 3, 0x28}), of({0x09, 7, 8,    0,    0x30, 9, 0,    0x37, 0x2A, 11,   0,   0x02,
                                                     12,   0, 0x38, 0x2A, 14,   0, 0x0C, 15,   0,    0x39, 0x2A}));
  // A value by its type: the name, cut.
  EXPECT_EQ(s.ask({0x08, 1, 0, 0xFF, 0xFF, 0, 0x2A}), of({0x09, 7, 3, 0, 'P', 'u', 'l', 's', 'e'}));
  EXPECT_EQ(s.ask({0x08, 1, 0, 0xFF, 0xFF, 0x37, 0x2A}), of({1, 8, 9, 0, 2}));
  // Descriptors.
  EXPECT_EQ(s.ask({0x04, 10, 0, 10, 0}), of({0x05, 1, 10, 0, 2, 0x29}));
  EXPECT_EQ(s.ask({0x04, 18, 0, 18, 0}).size(), 20U);
  EXPECT_EQ(s.ask({0x04, 21, 0, 30, 0}), of({1, 4, 21, 0, 0x0A}));
  // Reading.
  EXPECT_EQ(s.ask({0x0A, 5, 0}), of({0x0B, 0x40, 3}));
  EXPECT_EQ(s.ask({0x0A, 12, 0}), of({0x0B, 2}));
  EXPECT_EQ(s.ask({0x0A, 13, 0}), of({0x0B, 'w', 'h', 'e', 'r', 'e'}));
  EXPECT_EQ(s.ask({0x0A, 9, 0}), of({1, 0x0A, 9, 0, 2}));
  EXPECT_EQ(s.ask({0x0A, 99, 0}), of({1, 0x0A, 99, 0, 1}));
  EXPECT_EQ(s.ask({0x0C, 3, 0, 3, 0}), of({0x0D, 's', 'e'}));
  EXPECT_EQ(s.ask({0x0C, 3, 0, 5, 0}), of({0x0D}));
  EXPECT_EQ(s.ask({0x0C, 3, 0, 6, 0}), of({1, 0x0C, 3, 0, 7}));
  EXPECT_EQ(s.ask({0x0E, 5, 0, 12, 0}), of({0x0F, 0x40, 3, 2}));
  // Messages that are none.
  EXPECT_EQ(s.ask({0x0A, 5}), of({1, 0x0A, 0, 0, 4}));
  EXPECT_EQ(s.ask({0x20, 5}), of({1, 0x20, 0, 0, 6}));
  EXPECT_TRUE(s.ask({0xD2, 5}).empty());
  EXPECT_TRUE(s.ask(bytes()).empty());
  // How long messages may be.
  EXPECT_EQ(s.ask({0x02, 0x40, 0}), of({0x03, 100, 0}));
  EXPECT_EQ(s.peer.mtu, 64);
  EXPECT_EQ(s.ask({0x02, 1, 0}), of({0x03, 100, 0}));
  EXPECT_EQ(s.peer.mtu, 23);
}

TEST(BleGatt, ItIsWritten) {
  server_test s;
  EXPECT_EQ(s.ask({0x12, 15, 0, 7, 8}), of({0x13}));
  EXPECT_EQ(s.app.control_value, of({7, 8}));
  EXPECT_TRUE(s.ask({0x52, 15, 0, 9}).empty());
  EXPECT_EQ(s.app.control_value, of({9}));
  EXPECT_EQ(s.ask({0x12, 12, 0, 7}), of({1, 0x12, 12, 0, 3}));
  EXPECT_EQ(s.ask({0x12, 20, 0, 7}), of({1, 0x12, 20, 0, 0x80})); // what the application said
  EXPECT_TRUE(s.ask({0x52, 18, 0, 9}).empty());                   // not without a response
  EXPECT_EQ(s.app.story_value, text("once"));
  // It wants to be told.
  EXPECT_EQ(s.ask({0x12, 10, 0, 1, 0}), of({0x13}));
  EXPECT_EQ(s.app.wants, 1U);
  EXPECT_EQ(s.ask({0x0A, 10, 0}), of({0x0B, 1, 0}));
  EXPECT_EQ(s.ask({0x12, 10, 0, 1}), of({1, 0x12, 10, 0, 0x0D}));
  // In parts.
  EXPECT_EQ(s.ask({0x16, 18, 0, 0, 0, 'a', 'b'}), of({0x17, 18, 0, 0, 0, 'a', 'b'}));
  EXPECT_EQ(s.ask({0x16, 18, 0, 2, 0, 'c'}), of({0x17, 18, 0, 2, 0, 'c'}));
  ble::gatt_peer<4> other;
  other.link = 7;
  array<std::byte, 23> out{};
  EXPECT_EQ(s.server.answer(other, view(of({0x16, 18, 0, 0, 0, 'x'})), out.as_span(), s.app), 5U);
  EXPECT_EQ(out[4], std::byte{9}); // somebody else is writing
  EXPECT_EQ(s.ask({0x18, 1}), of({0x19}));
  EXPECT_EQ(s.app.story_value, text("abc"));
  (void)s.ask({0x16, 18, 0, 0, 0, 'z'});
  EXPECT_EQ(s.ask({0x18, 0}), of({0x19})); // never mind
  EXPECT_EQ(s.app.story_value, text("abc"));
  (void)s.ask({0x16, 18, 0, 1, 0, 'z'});
  EXPECT_EQ(s.ask({0x18, 1}), of({1, 0x18, 18, 0, 7}));
  EXPECT_EQ(s.ask({0x16, 18, 0, 63, 0, 'z', 'z'}), of({1, 0x16, 18, 0, 9}));
  s.server.forget(0);
  EXPECT_EQ(s.ask({0x18, 1}), of({0x19})); // nothing was there
}

TEST(BleGatt, ALyingServerDoesNotKeepAClientBusy) {
  device app;
  array<std::byte, 23> out{};
  for (const bytes &answer : {of({0x11, 6, 5, 0, 4, 0, 0, 0x18}), of({0x11, 0}), of({0x11, 6, 1}), of({0x0B}), of({1}),
                              of({1, 0x10, 0, 0, 0x0E}), of({0x11, 6, 1, 0, 0xFF, 0xFF, 0, 0x18})}) {
    ble::gatt_client c;
    ASSERT_TRUE(c.find_services(out.as_span()).has_value());
    EXPECT_EQ(c.find_services(out.as_span()).error(), error::busy);
    unsigned turns = 0;
    while (c.received(1, view(answer), out.as_span(), app) != 0) {
      ASSERT_LT(++turns, 3U);
    }
    EXPECT_FALSE(c.is_busy());
  }
  EXPECT_EQ(last_of(app.dones), ble::att_error::none);
  EXPECT_EQ(app.dones.at(5), ble::att_error::unlikely);
}

// ---- hosts ----

TEST(BleHost, ItFindsAnotherOneAndReadsItsValues) {
  world<> w;
  const std::size_t sensor = w.add();
  const std::size_t phone = w.add();
  ASSERT_TRUE(w.hosts.at(sensor)
                  .advertise(ble::advertisement().flags().service(0x180D), ble::advertisement().name("Pulse"))
                  .has_value()); // before the controller works
  ASSERT_TRUE(w.hosts.at(phone).scan().has_value());
  w.run();
  EXPECT_TRUE(w.devices.at(sensor).is_ready);
  ASSERT_FALSE(w.devices.at(phone).heard.empty());
  EXPECT_EQ(w.devices.at(phone).heard_name, "Pulse");
  EXPECT_EQ(w.devices.at(phone).heard.at(0), *w.hosts.at(sensor).own_address());
  ASSERT_TRUE(w.hosts.at(phone).connect(w.devices.at(phone).heard.at(0)).has_value());
  EXPECT_EQ(w.hosts.at(phone).connect(w.devices.at(phone).heard.at(0)).error(), error::busy);
  w.run();
  ASSERT_EQ(w.devices.at(phone).links.size(), 1U);
  ASSERT_EQ(w.devices.at(sensor).links.size(), 1U);
  EXPECT_FALSE(w.hosts.at(sensor).is_advertising());
  const ble::link_id up = w.link(phone);
  EXPECT_TRUE(w.devices.at(phone).links[up].central);
  EXPECT_EQ(w.hosts.at(phone).mtu(up).value_or(0), 100);
  EXPECT_EQ(w.hosts.at(sensor).mtu(w.link(sensor)).value_or(0), 100);

  ASSERT_TRUE(w.hosts.at(phone).find_services(up).has_value());
  EXPECT_EQ(w.hosts.at(phone).find_services(up).error(), error::busy);
  w.run();
  EXPECT_EQ(w.devices.at(phone).services_found,
            (std::vector<std::pair<unsigned, unsigned>>{{1, 5}, {6, 6}, {7, 15}, {16, 20}}));
  w.devices.at(phone).services_found.clear();
  ASSERT_TRUE(w.hosts.at(phone).find_services(up, own_service).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(phone).services_found, (std::vector<std::pair<unsigned, unsigned>>{{16, 20}}));
  ASSERT_TRUE(w.hosts.at(phone).find_characteristics(up, 16, 20).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(phone).values_found,
            (std::vector<std::pair<ble::uuid, unsigned>>{{own_value, 18}, {0x2A3D, 20}}));
  ASSERT_TRUE(w.hosts.at(phone).find_descriptors(up, 10, 10).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(phone).descriptors_found, (std::vector<std::pair<ble::uuid, unsigned>>{{0x2902, 10}}));

  for (const std::size_t size : {0U, 1U, 98U, 99U, 100U, 198U, 500U}) {
    w.devices.at(sensor).story_value = bytes(size, std::byte{0x5A});
    w.devices.at(phone).got.clear();
    ASSERT_TRUE(w.hosts.at(phone).read(up, 18).has_value());
    w.run();
    EXPECT_EQ(w.devices.at(phone).got, w.devices.at(sensor).story_value) << size;
  }
  ASSERT_TRUE(w.hosts.at(phone).write(up, 18, view(text("again"))).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(sensor).story_value, text("again"));
  EXPECT_EQ(w.hosts.at(phone).write(up, 18, view(bytes(98))).error(), error::message_too_large);
  for (const ble::att_error e : w.devices.at(phone).dones) {
    EXPECT_EQ(e, ble::att_error::none);
  }
  ASSERT_TRUE(w.hosts.at(phone).read(up, 9).has_value());
  w.run();
  EXPECT_EQ(last_of(w.devices.at(phone).dones), ble::att_error::read_not_permitted);
  ASSERT_TRUE(w.hosts.at(phone).disconnect(up).has_value());
  w.run();
  EXPECT_TRUE(w.devices.at(phone).links.empty());
  EXPECT_EQ(w.devices.at(phone).gone, std::vector<unsigned>{0x16});
  EXPECT_EQ(w.devices.at(sensor).gone, std::vector<unsigned>{0x13});
  EXPECT_EQ(w.hosts.at(phone).read(up, 18).error(), error::not_connected);
}

TEST(BleHost, ItTellsOfChanges) {
  world<> w;
  const std::size_t sensor = w.add();
  const std::size_t phone = w.add();
  w.join(sensor, phone);
  const ble::link_id down = w.link(sensor);
  EXPECT_EQ(w.hosts.at(sensor).notify(down, rate, view(of({1}))), false); // nobody wants to know
  EXPECT_EQ(w.hosts.at(sensor).notify(down, place, view(of({1}))).error(), error::not_found);
  ASSERT_TRUE(w.hosts.at(phone).subscribe(w.link(phone), 10, 1).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(sensor).wants, 1U);
  EXPECT_EQ(w.hosts.at(sensor).indicate(down, rate, view(of({1}))), false);
  EXPECT_EQ(w.hosts.at(sensor).notify(down, rate, view(bytes(98))).error(), error::message_too_large);

  // More than there is room for, in order, and long ones in several packets.
  std::vector<bytes> sent;
  for (unsigned i = 0; sent.size() < 40; ++i) {
    bytes v(1U + i % 97U, static_cast<std::byte>(i));
    const auto r = w.hosts.at(sensor).notify(down, rate, view(v));
    if (r) {
      EXPECT_TRUE(*r);
      sent.push_back(v);
    } else {
      EXPECT_EQ(r.error(), error::try_again);
      const unsigned before = w.devices.at(sensor).writables;
      w.run();
      EXPECT_EQ(w.devices.at(sensor).writables, before + 1U);
    }
  }
  w.run();
  EXPECT_EQ(w.devices.at(phone).notes, sent);

  ASSERT_TRUE(w.hosts.at(phone).subscribe(w.link(phone), 10, 2).has_value());
  w.run();
  EXPECT_EQ(w.hosts.at(sensor).indicate(down, rate, view(of({5}))), true);
  EXPECT_EQ(w.hosts.at(sensor).indicate(down, rate, view(of({6}))).error(), error::busy);
  w.run();
  EXPECT_EQ(w.devices.at(sensor).confirmations, 1U);
  EXPECT_EQ(last_of(w.devices.at(phone).notes), of({5}));
  EXPECT_EQ(w.hosts.at(sensor).indicate(down, rate, view(of({6}))), true);
  w.run();
  ASSERT_TRUE(w.hosts.at(phone).write_without_response(w.link(phone), 15, view(of({3, 4}))).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(sensor).control_value, of({3, 4}));
}

TEST(BleHost, AdvertisingAndScanningChangeAtAnyMoment) {
  // The controller complains (in `command`) if it is told something that does not fit what it does.
  for (unsigned seed = 0; seed < 300; ++seed) {
    world<> w;
    const std::size_t a = w.add();
    unsigned x = seed * 7919U + 1U;
    bool ad = false;
    bool scan = false;
    unsigned last = 0;
    for (unsigned i = 0; i < 40; ++i) {
      x = x * 1103515245U + 12345U;
      switch (x >> 16U & 7U) {
      case 0:
      case 1:
        last = i;
        ad = true;
        ASSERT_TRUE(w.hosts.at(a).advertise(ble::advertisement().service(static_cast<std::uint16_t>(i))).has_value());
        break;
      case 2:
        ad = false;
        w.hosts.at(a).stop_advertising();
        break;
      case 3:
        scan = true;
        ASSERT_TRUE(w.hosts.at(a).scan().has_value());
        break;
      case 4:
        scan = false;
        w.hosts.at(a).stop_scanning();
        break;
      default: { // one packet, and perhaps its answer
        if (const auto p = w.hosts.at(a).poll(w.devices.at(a), w.now)) {
          w.air.command(a, copy(p->bytes));
        }
        if ((x >> 20U & 3U) != 0 && !w.air.all.at(a).events.empty()) {
          const bytes e = take_front(w.air.all.at(a).events);
          w.hosts.at(a).received({ble::hci_type::event, view(e).subspan(1)}, w.devices.at(a));
        }
      }
      }
    }
    w.run();
    EXPECT_EQ(w.air.all.at(a).advertising, ad) << seed;
    EXPECT_EQ(w.air.all.at(a).scanning, scan) << seed;
    EXPECT_TRUE(w.devices.at(a).failures.empty()) << seed;
    if (ad) {
      EXPECT_TRUE(ble::has_service(view(w.air.all.at(a).ad), static_cast<std::uint16_t>(last))) << seed;
    }
  }
}

TEST(BleHost, SeveralConnectionsAndNoRoomForMore) {
  world<> w;
  const std::size_t hub = w.add();
  const std::size_t one = w.add();
  const std::size_t two = w.add();
  const std::size_t three = w.add();
  w.join(one, hub);
  w.join(two, hub);
  EXPECT_EQ(w.devices.at(hub).links.size(), 2U);
  EXPECT_EQ(w.hosts.at(hub).connect(*w.hosts.at(one).own_address()).error(), error::capacity_exceeded);
  EXPECT_EQ(w.hosts.at(hub).advertise({}).error(), error::capacity_exceeded);
  for (const auto &[link, info] : w.devices.at(hub).links) {
    ASSERT_TRUE(w.hosts.at(hub).read(static_cast<ble::link_id>(link), 18).has_value());
  }
  w.devices.at(one).story_value = w.devices.at(two).story_value = {};
  w.run();
  EXPECT_EQ(w.devices.at(hub).dones.size(), 2U);

  // It looks for one and lets others find it, and gets more than it has room for.
  ASSERT_TRUE(w.hosts.at(hub).disconnect(w.link(hub)).has_value());
  w.run();
  w.devices.at(hub).gone.clear();
  ASSERT_TRUE(w.hosts.at(hub).advertise(ble::advertisement().flags()).has_value());
  ASSERT_TRUE(w.hosts.at(hub).connect(*w.hosts.at(three).own_address()).has_value());
  w.run();
  ASSERT_TRUE(w.hosts.at(one).connect(*w.hosts.at(hub).own_address()).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(hub).links.size(), 2U);
  ASSERT_TRUE(w.hosts.at(three).advertise(ble::advertisement().flags()).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(hub).links.size(), 2U);
  EXPECT_EQ(w.air.all.at(hub).links.size(), 2U); // the third was sent away
  EXPECT_TRUE(w.devices.at(hub).gone.empty());
}

TEST(BleHost, AConnectionThatIsNotWantedAnyMore) {
  world<> w;
  const std::size_t a = w.add();
  const std::size_t b = w.add();
  w.run();
  ASSERT_TRUE(w.hosts.at(a).connect(*w.hosts.at(b).own_address()).has_value());
  w.run();
  EXPECT_TRUE(w.air.all.at(a).wanted.has_value());
  w.hosts.at(a).cancel_connect();
  w.run();
  EXPECT_FALSE(w.air.all.at(a).wanted.has_value());
  EXPECT_TRUE(w.devices.at(a).failures.empty());
  ASSERT_TRUE(w.hosts.at(a).connect(*w.hosts.at(b).own_address()).has_value());
  w.run();
  EXPECT_TRUE(w.air.all.at(a).wanted.has_value());
}

TEST(BleHost, AControllerThatIsSilentOrHasFailed) {
  world<> w;
  const std::size_t a = w.add();
  const std::size_t b = w.add();
  w.air.all.at(a).silent = 2;
  ASSERT_TRUE(w.hosts.at(a).advertise(ble::advertisement().flags()).has_value());
  w.run();
  EXPECT_FALSE(w.devices.at(a).is_ready);
  for (unsigned i = 0; i < 2; ++i) {
    ASSERT_TRUE(w.hosts.at(a).wake_at().has_value());
    w.now = *w.hosts.at(a).wake_at();
    w.run();
  }
  EXPECT_TRUE(w.devices.at(a).is_ready);
  EXPECT_EQ(w.devices.at(a).failures.size(), 2U);
  EXPECT_TRUE(w.air.all.at(a).advertising); // it has not forgotten
  EXPECT_FALSE(w.hosts.at(a).wake_at().has_value());

  ASSERT_TRUE(w.hosts.at(b).connect(*w.hosts.at(a).own_address()).has_value());
  w.run();
  ASSERT_EQ(w.devices.at(a).links.size(), 1U);
  ASSERT_TRUE(w.hosts.at(a).scan().has_value());
  w.run();
  w.air.all.at(a).events.push_back(of({4, 0x10, 1, 0x42}));
  w.run();
  EXPECT_EQ(w.devices.at(a).gone, std::vector<unsigned>{0x1F});
  EXPECT_EQ(w.air.all.at(a).resets, 2U);
  EXPECT_TRUE(w.air.all.at(a).scanning);
  w.hosts.at(a).restart(w.devices.at(a)); // the serial line has lost something
  w.run();
  EXPECT_EQ(w.air.all.at(a).resets, 3U);
  EXPECT_TRUE(w.air.all.at(a).scanning);
}

TEST(BleHost, SomebodyWhoDoesNotAnswerIsLeft) {
  world<> w;
  const std::size_t a = w.add();
  const std::size_t b = w.add();
  w.join(a, b);
  w.air.stuck = true;
  ASSERT_TRUE(w.hosts.at(b).read(w.link(b), 18).has_value());
  w.run();
  const auto at = w.hosts.at(b).wake_at();
  ASSERT_TRUE(at.has_value());
  EXPECT_EQ(at->duration_since(w.now), duration::from_secs(30));
  w.now = *at;
  w.run();
  EXPECT_TRUE(w.devices.at(b).links.empty());
  EXPECT_TRUE(w.devices.at(a).links.empty());
}

TEST(BleHost, AnOldControllerAndOnesOwnAddress) {
  world<> w;
  const auto own_address = ble::address::from_random(0x1234567890ULL);
  const std::size_t a = w.add(own_address);
  const std::size_t b = w.add();
  w.air.all.at(a).shared = true;
  w.air.all.at(a).buffers = 1;
  w.join(a, b);
  EXPECT_EQ(w.hosts.at(a).own_address(), own_address);
  EXPECT_EQ(w.devices.at(b).links.at(w.link(b)).peer, own_address);
  w.devices.at(a).story_value = bytes(300, std::byte{7});
  ASSERT_TRUE(w.hosts.at(b).read(w.link(b), 18).has_value());
  w.run();
  EXPECT_EQ(w.devices.at(b).got, w.devices.at(a).story_value);

  // The peripheral wants to meet less often; the central agrees.
  ble::connection_parameters slow;
  slow.least_interval = 400;
  slow.most_interval = 800;
  slow.timeout = 600;
  ASSERT_TRUE(w.hosts.at(a).set_parameters(w.link(a), slow).has_value());
  w.run();
  EXPECT_EQ(w.air.updates, std::vector<unsigned>{400});
  slow.timeout = 100; // it would end before they meet
  EXPECT_EQ(w.hosts.at(a).set_parameters(w.link(a), slow).error(), error::invalid_argument);
}

/** @brief A host whose other side is written by hand. */
struct by_hand {
  world<ble::host<1, 50, 1, 4>> w;
  by_hand() {
    w.add();
    w.run();
  }
  void event(std::initializer_list<unsigned> e) { w.air.all.at(0).events.push_back(of(e)); }
  void connect(bool central) {
    w.air.all.at(0).links[1] = {0, 1};
    event({4, 0x3E, 19, 1, 0, 1, 0, central ? 0U : 1U, 0, 1, 2, 3, 4, 5, 6, 24, 0, 0, 0, 0x90, 1, 0});
  }
  /** @brief Gives it a packet, and returns what it says. */
  std::vector<bytes> say(std::initializer_list<unsigned> packet) {
    bytes p = of({2, 1, 0x20, static_cast<unsigned>(packet.size()), 0});
    for (const std::byte b : of(packet)) {
      p.push_back(b);
    }
    w.hosts.at(0).received({ble::hci_type::acl, view(p).subspan(1)}, w.devices.at(0));
    return heard();
  }
  std::vector<bytes> heard() {
    std::vector<bytes> out;
    take_events();
    while (const auto p = w.hosts.at(0).poll(w.devices.at(0), w.now)) {
      if (p->type == ble::hci_type::acl) {
        out.push_back(copy(p->bytes.subspan(4)));
        event({4, 0x13, 5, 1, 1, 0, 1, 0});
      } else {
        w.air.command(0, copy(p->bytes));
      }
      take_events();
    }
    return out;
  }
  void take_events() {
    while (!w.air.all.at(0).events.empty()) {
      const bytes e = take_front(w.air.all.at(0).events);
      w.hosts.at(0).received({ble::hci_type::event, view(e).subspan(1)}, w.devices.at(0));
    }
  }
};

TEST(BleHost, WhatIsNotHereIsRefusedPolitely) {
  by_hand h;
  ASSERT_TRUE(h.w.hosts.at(0).advertise({}).has_value());
  h.w.run();
  h.connect(false);
  h.w.run();
  EXPECT_EQ(h.say({7, 0, 6, 0, 1, 3, 0, 1, 16, 7, 7}), (std::vector<bytes>{of({2, 0, 6, 0, 5, 5})})); // pairing
  EXPECT_EQ(h.say({14, 0, 5, 0, 0x14, 9, 10, 0, 0x80, 0, 0x40, 0, 64, 0, 64, 0, 1, 0}),               // a channel
            (std::vector<bytes>{of({14, 0, 5, 0, 0x15, 9, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0})}));
  EXPECT_EQ(h.say({4, 0, 5, 0, 0x0A, 3, 0, 0}), (std::vector<bytes>{of({6, 0, 5, 0, 1, 3, 2, 0, 0, 0})}));
  EXPECT_TRUE(h.say({2, 0, 9, 0, 1, 1}).empty()); // a channel that nobody knows
  // Too long: skipped, and the next one is understood.
  EXPECT_TRUE(h.say({60, 0, 4, 0, 0x0A, 5, 0}).empty());
  EXPECT_EQ(h.say({3, 0, 4, 0, 0x0A, 5, 0}), (std::vector<bytes>{of({3, 0, 4, 0, 0x0B, 0, 0})}));
  EXPECT_TRUE(h.say({3, 0}).empty()); // the beginning of one that never comes
  EXPECT_EQ(h.say({3, 0, 4, 0, 0x0A, 12, 0}), (std::vector<bytes>{of({2, 0, 4, 0, 0x0B, 2})}));
}

TEST(BleHost, AQuestionBeforeTheConnectionIsReady) {
  by_hand h;
  ASSERT_TRUE(h.w.hosts.at(0).connect({}).has_value());
  h.w.run();
  h.connect(true);
  const auto first = h.heard();
  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first.at(0), of({3, 0, 4, 0, 2, 50, 0}));
  EXPECT_TRUE(h.w.devices.at(0).links.empty());
  EXPECT_TRUE(h.say({3, 0, 4, 0, 0x0A, 12, 0}).empty());   // kept
  EXPECT_TRUE(h.say({4, 0, 4, 0, 0x1B, 9, 0, 1}).empty()); // nobody asked to be told
  EXPECT_EQ(h.say({4, 0, 4, 0, 0x1D, 9, 0, 1}),
            (std::vector<bytes>{of({1, 0, 4, 0, 0x1E})})); // but it may wait for this
  EXPECT_TRUE(h.w.devices.at(0).links.empty());
  EXPECT_EQ(h.say({3, 0, 4, 0, 3, 40, 0}), (std::vector<bytes>{of({2, 0, 4, 0, 0x0B, 2})}));
  EXPECT_EQ(h.w.devices.at(0).links.size(), 1U);
  EXPECT_EQ(h.w.hosts.at(0).mtu(1).value_or(0), 40);
  EXPECT_TRUE(h.w.devices.at(0).dones.empty()); // it did not ask that
  EXPECT_TRUE(h.w.devices.at(0).notes.empty());
  EXPECT_TRUE(h.w.hosts.at(0).read(1, 3).has_value());
}

} // namespace
