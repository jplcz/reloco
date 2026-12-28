// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// canopen.hpp: a device, and a client that knows it by its frames only.

#include <gtest/gtest.h>

#include <reloco/array.hpp>
#include <reloco/canopen.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

namespace co = reloco::canopen;
using reloco::can_frame;
using reloco::duration;
using reloco::error;
using reloco::instant;
using reloco::optional;
using reloco::result;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;
using kind = co::event::kind;

span<const std::byte> view(const bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
span<std::byte> room(bytes &v RELOCO_LIFETIMEBOUND) { return {v.data(), v.size()}; }
bytes some(std::size_t n) {
  bytes out;
  for (std::size_t i = 0; i < n; ++i) {
    out.push_back(static_cast<std::byte>(i * 3 + 1));
  }
  return out;
}
can_frame frame(std::uint32_t id, const std::vector<unsigned> &data) {
  can_frame f;
  f.id = id;
  for (const unsigned b : data) {
    f.data[f.size] = static_cast<std::byte>(b);
    ++f.size;
  }
  return f;
}
/** As candump shows it. */
std::string shown(const optional<can_frame> &f) {
  if (!f.has_value()) {
    return "none";
  }
  const string_view digits = "0123456789ABCDEF";
  std::string out;
  for (unsigned shift = 12; shift != 0;) {
    shift -= 4;
    out += digits[f->id >> shift & 0xFU];
  }
  out += '#';
  for (const std::byte b : f->bytes()) {
    out += digits[std::to_integer<unsigned>(b) >> 4U];
    out += digits[std::to_integer<unsigned>(b) & 0xFU];
  }
  return out;
}

/** Objects of any size, up to a limit. */
struct memory {
  bytes data{};
  std::size_t largest{1000};
  result<std::size_t> read(std::uint16_t index, std::uint8_t, span<std::byte> out) noexcept {
    if (index != 0x3000) {
      return reloco::unexpected(error::not_found);
    }
    if (data.size() > out.size()) {
      return reloco::unexpected(error::message_too_large);
    }
    out.first(data.size()).copy_from(view(data));
    return data.size();
  }
  result<void> write(std::uint16_t, std::uint8_t, span<const std::byte> in) noexcept {
    if (in.size() > largest) {
      return reloco::unexpected(error::invalid_argument);
    }
    data.clear();
    for (const std::byte b : in) {
      data.push_back(b);
    }
    return {};
  }
};

struct RELOCO_POINTER device_objects {
  co::value<std::uint16_t> temperature{215};
  co::value<std::int32_t> limit{-2};
  co::value<std::uint8_t> secret{};
  reloco::array<std::byte, 4> type{std::byte{0x91}, std::byte{1}, std::byte{2}, std::byte{0}};
  reloco::array<co::object, 6> all{
      co::object::constant(0x1000, 0, type.as_span()),
      co::object::constant(0x1008, 0, string_view("Thermometer").as_bytes()),
      co::object::variable(0x2000, 1, temperature, co::access::read_only),
      co::object::variable(0x2000, 2, limit),
      co::object::variable(0x2001, 0, secret, co::access::write_only),
      co::object::constant(0x2002, 0, {}),
  };
};
using table_node = co::node<co::object_table>;

/** What the device answers to one SDO frame. */
template <typename Node> std::string ask(Node &n, const std::vector<unsigned> &data, instant now = {}) {
  (void)n.receive(frame(0x605, data), now);
  return shown(n.transmit(now));
}

TEST(CanOpen, AnswersAsTheStandardSays) {
  const device_objects o;
  co::object_table table(o.all.as_span());
  co::node_options options;
  options.id = 5;
  table_node n(table, options);
  EXPECT_FALSE(n.transmit({}).has_value());
  n.start({});
  EXPECT_EQ(shown(n.transmit({})), "705#00");
  EXPECT_EQ(shown(n.transmit({})), "none");
  EXPECT_EQ(n.state(), co::state::pre_operational);

  EXPECT_EQ(ask(n, {0x40, 0x00, 0x10, 0, 0, 0, 0, 0}), "585#4300100091010200");
  EXPECT_EQ(ask(n, {0x40, 0x00, 0x20, 1, 0, 0, 0, 0}), "585#4B002001D7000000");
  EXPECT_EQ(ask(n, {0x40, 0x17, 0x10, 0, 0, 0, 0, 0}), "585#4B171000E8030000");
  EXPECT_EQ(ask(n, {0x40, 0x01, 0x10, 0, 0, 0, 0, 0}), "585#4F01100000000000");
  EXPECT_EQ(ask(n, {0x40, 0x08, 0x10, 0, 0, 0, 0, 0}), "585#410810000B000000"); // the name, in segments
  EXPECT_EQ(ask(n, {0x60, 0, 0, 0, 0, 0, 0, 0}), "585#00546865726D6F6D");
  EXPECT_EQ(ask(n, {0x70, 0, 0, 0, 0, 0, 0, 0}), "585#1765746572000000");
  EXPECT_EQ(ask(n, {0x60, 0, 0, 0, 0, 0, 0, 0}), "585#8008100001000405"); // nothing more
  EXPECT_EQ(ask(n, {0x40, 0x02, 0x20, 0, 0, 0, 0, 0}), "585#4102200000000000");
  EXPECT_EQ(ask(n, {0x60, 0, 0, 0, 0, 0, 0, 0}), "585#0F00000000000000");

  EXPECT_EQ(ask(n, {0x23, 0x00, 0x20, 2, 0x44, 0x33, 0x22, 0x11}), "585#6000200200000000");
  EXPECT_EQ(o.limit.get(), 0x11223344);
  EXPECT_EQ(ask(n, {0x2F, 0x01, 0x20, 0, 9, 0, 0, 0}), "585#6001200000000000");
  EXPECT_EQ(o.secret.get(), 9);
  EXPECT_EQ(ask(n, {0x2B, 0x17, 0x10, 0, 0, 0, 0, 0}), "585#6017100000000000"); // no heartbeats any more
  EXPECT_FALSE(n.next_timeout().has_value());

  EXPECT_EQ(ask(n, {0x40, 0x01, 0x20, 0, 0, 0, 0, 0}), "585#8001200001000106");
  EXPECT_EQ(ask(n, {0x2B, 0x00, 0x20, 1, 0, 0, 0, 0}), "585#8000200102000106");
  EXPECT_EQ(ask(n, {0x40, 0x00, 0x21, 0, 0, 0, 0, 0}), "585#8000210000000206");
  EXPECT_EQ(ask(n, {0x40, 0x00, 0x20, 3, 0, 0, 0, 0}), "585#8000200311000906");
  EXPECT_EQ(ask(n, {0x2B, 0x00, 0x20, 2, 0, 0, 0, 0}), "585#8000200210000706");
  EXPECT_EQ(ask(n, {0xA4, 0x00, 0x20, 2, 0, 0, 0, 0}), "585#8000200201000405"); // a block transfer
  EXPECT_EQ(ask(n, {0x80, 0x00, 0x20, 2, 0, 0, 0, 0}), "none");
  EXPECT_EQ(ask(n, {0x40, 0x00}), "none");
  EXPECT_EQ(ask(n, {0x40, 0x08, 0x10, 0, 0, 0, 0, 0}), "585#410810000B000000");
  EXPECT_EQ(ask(n, {0x70, 0, 0, 0, 0, 0, 0, 0}), "585#8008100000000305"); // the wrong toggle bit
}

bool ends_with(const co::sdo_client &c, error e) {
  const auto r = c.status();
  return !r && r.error() == e;
}
/** A device and a client until the transfer is done. */
template <typename Node> void talk(Node &n, co::sdo_client &c, instant &now, int &frames, int lost = 0) {
  while (ends_with(c, error::busy)) {
    bool any = false;
    while (const auto f = c.transmit(now)) {
      any = true;
      ++frames;
      if (frames != lost) {
        (void)n.receive(*f, now);
      }
    }
    while (const auto f = n.transmit(now)) {
      any = true;
      ++frames;
      if (frames != lost) {
        c.receive(*f, now);
      }
    }
    if (!any) {
      const auto t = c.next_timeout();
      ASSERT_TRUE(t.has_value());
      now = *t;
    }
  }
}

TEST(CanOpen, ReadsAndWritesAnySize) {
  for (const std::size_t size : {0U, 1U, 3U, 4U, 5U, 7U, 8U, 14U, 15U, 200U}) {
    memory m;
    co::node_options options;
    options.id = 127;
    options.heartbeat = {};
    co::node<memory, 200> n(m, options);
    n.start({});
    instant now;
    int frames = 0;
    const bytes data = some(size);
    bytes back(200);
    {
      co::sdo_client c;
      ASSERT_TRUE(c.write(127, 0x3000, 0, view(data)));
      EXPECT_EQ(c.write(127, 0x3000, 0, view(data)).error(), error::busy);
      talk(n, c, now, frames);
      EXPECT_EQ(c.status().value_or(999), size);
      ASSERT_TRUE(c.read(127, 0x3000, 0, room(back)));
      talk(n, c, now, frames);
      EXPECT_EQ(c.status().value_or(999), size);
    }
    back.resize(size);
    EXPECT_EQ(back, data);
    if (size != 0) {
      co::sdo_client c;
      ASSERT_TRUE(c.read(127, 0x3000, 0, room(back).first(size - 1)));
      talk(n, c, now, frames);
      EXPECT_EQ(c.status().error(), error::message_too_large);
      EXPECT_EQ(c.abort_code(), co::abort_code::too_long);
      EXPECT_TRUE(c.transmit(now).has_value()); // which tells the device
    }
  }
}
TEST(CanOpen, ClientSaysWhatIsWrong) {
  memory m;
  m.largest = 20;
  co::node_options options;
  options.id = 3;
  options.heartbeat = {};
  co::node<memory> n(m, options);
  n.start({});
  instant now;
  int frames = 0;
  co::sdo_client c;
  const bytes data = some(100);
  bytes back(100);
  EXPECT_EQ(co::sdo_client().read(0, 1, 0, room(back)).error(), error::invalid_argument);
  EXPECT_EQ(co::sdo_client().read(128, 1, 0, room(back)).error(), error::invalid_argument);
  ASSERT_TRUE(c.read(3, 0x3001, 0, room(back)));
  talk(n, c, now, frames);
  EXPECT_EQ(c.status().error(), error::not_found);
  ASSERT_TRUE(c.write(3, 0x3000, 0, view(data)));
  talk(n, c, now, frames);
  EXPECT_EQ(c.status().error(), error::message_too_large);
  ASSERT_TRUE(c.write(3, 0x3000, 0, view(data).first(21)));
  talk(n, c, now, frames);
  EXPECT_EQ(c.status().error(), error::invalid_argument);
  ASSERT_TRUE(c.write(4, 0x3000, 0, view(data).first(21)));
  talk(n, c, now, frames);
  EXPECT_EQ(c.status().error(), error::timed_out);
  EXPECT_EQ(now.duration_since({}).as_millis(), 500U);
}
TEST(CanOpen, AnyFrameMayBeLost) {
  for (const bool writing : {false, true}) {
    for (int lost = 1; lost <= 12; ++lost) {
      const bytes data = some(30);
      memory m{writing ? bytes() : data};
      co::node_options options;
      options.id = 3;
      options.heartbeat = {};
      co::node<memory> n(m, options);
      n.start({});
      instant now;
      int frames = 0;
      EXPECT_TRUE(n.transmit(now).has_value());
      bytes back(30);
      co::sdo_client c;
      const auto go = [&back, &data, writing](co::sdo_client &by) {
        return writing ? by.write(3, 0x3000, 0, view(data)) : by.read(3, 0x3000, 0, room(back));
      };
      ASSERT_TRUE(go(c));
      talk(n, c, now, frames, lost);
      EXPECT_TRUE(ends_with(c, error::timed_out)) << lost;
      ASSERT_TRUE(go(c)); // and again
      frames = 100;
      talk(n, c, now, frames);
      EXPECT_EQ(c.status().value_or(0), 30U);
    }
  }
}

TEST(CanOpen, States) {
  const device_objects o;
  co::object_table table(o.all.as_span());
  const reloco::array<co::mapped, 2> parts{co::mapped{0x2000, 1, 2}, co::mapped{0x2000, 2, 4}};
  const reloco::array<co::mapped, 1> wrong{co::mapped{0x7000, 0, 1}};
  reloco::array<co::pdo, 4> out{};
  out[0].parts = parts.as_span();
  out[1].parts = parts.as_span().first(1);
  out[1].on_sync = 2;
  out[2].parts = parts.as_span().first(1);
  out[2].period = duration::from_millis(300);
  out[2].id = 0x222;
  out[3].parts = wrong.as_span();
  reloco::array<co::pdo, 2> in{};
  in[1].parts = parts.as_span().subspan(1);
  co::node_options options;
  options.id = 0x11;
  options.send = out.as_span();
  options.receive = in.as_span();
  table_node n(table, options);
  instant now;
  const auto take = [](table_node &by, const can_frame &f, instant at) {
    const auto e = by.receive(f, at);
    return e.has_value() ? static_cast<int>(e->what) : -1;
  };
  n.start(now);
  EXPECT_EQ(shown(n.transmit(now)), "711#00");
  ASSERT_TRUE(n.send_pdo(0));
  EXPECT_EQ(n.send_pdo(4).error(), error::out_of_bounds);
  EXPECT_EQ(shown(n.transmit(now)), "none"); // not yet
  EXPECT_EQ(take(n, co::make_nmt(co::nmt_command::start, 0x12), now), -1);
  EXPECT_EQ(take(n, co::make_nmt(co::nmt_command::start, 0x11), now), static_cast<int>(kind::state_changed));
  EXPECT_EQ(n.state(), co::state::operational);
  EXPECT_EQ(take(n, co::make_nmt(co::nmt_command::start), now), -1);

  EXPECT_EQ(shown(n.transmit(now)), "none"); // what was asked for before is forgotten
  ASSERT_TRUE(n.send_pdo(0));
  ASSERT_TRUE(n.send_pdo(3)); // there is no such object
  EXPECT_EQ(shown(n.transmit(now)), "191#D700FEFFFFFF");
  EXPECT_EQ(shown(n.transmit(now)), "none");
  EXPECT_EQ(take(n, co::make_sync(), now), static_cast<int>(kind::sync));
  EXPECT_EQ(shown(n.transmit(now)), "none");
  EXPECT_EQ(take(n, co::make_sync(), now), static_cast<int>(kind::sync));
  EXPECT_EQ(shown(n.transmit(now)), "291#D700");
  o.temperature.set(0x102);
  now = n.next_timeout().value_or(now);
  EXPECT_EQ(now.duration_since({}).as_millis(), 300U);
  EXPECT_EQ(shown(n.transmit(now)), "222#0201");

  EXPECT_EQ(take(n, frame(0x311, {1, 2, 3, 4}), now), static_cast<int>(kind::pdo_received));
  EXPECT_EQ(o.limit.get(), 0x04030201);
  EXPECT_EQ(take(n, frame(0x311, {1, 2, 3}), now), -1);
  const auto e = n.transmit(now);
  EXPECT_EQ(shown(e), "091#1082110000000000");
  EXPECT_EQ(co::read_emergency(*e).value_or(co::emergency{}).code, 0x8210);

  EXPECT_EQ(take(n, co::make_nmt(co::nmt_command::stop), now), static_cast<int>(kind::state_changed));
  EXPECT_EQ(take(n, frame(0x611, {0x40, 0, 0x10, 0, 0, 0, 0, 0}), now), -1);
  EXPECT_EQ(shown(n.transmit(now)), "none");
  now = n.next_timeout().value_or(now);
  EXPECT_EQ(now.duration_since({}).as_millis(), 1000U);
  const auto beat = n.transmit(now);
  EXPECT_EQ(shown(beat), "711#04");
  EXPECT_EQ(co::read_heartbeat(*beat).value_or(co::heartbeat{}).state, co::state::stopped);
  EXPECT_FALSE(co::read_heartbeat(*e).has_value());
  EXPECT_FALSE(co::read_emergency(*beat).has_value());

  EXPECT_EQ(take(n, co::make_nmt(co::nmt_command::reset_node), now), static_cast<int>(kind::reset_node));
  EXPECT_EQ(take(n, co::make_nmt(co::nmt_command::reset_communication), now),
            static_cast<int>(kind::reset_communication));
  n.start(now);
  EXPECT_EQ(shown(n.transmit(now)), "711#00");
  EXPECT_EQ(n.state(), co::state::pre_operational);
}

} // namespace
