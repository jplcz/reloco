// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// io/coap.hpp and io/modbus.hpp. Built as C++17 and as C++20.

#include "run_ready.hpp"
#include "test_cell.hpp"

#include <gtest/gtest.h>

#include <reloco/io/coap.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/memory_stream.hpp>
#include <reloco/io/modbus.hpp>
#include <reloco/io/platform.hpp>
#include <reloco/io/sockets.hpp>

#include <atomic>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#if RELOCO_IO_HAS_SOCKETS && RELOCO_IO_HAS_DEFAULT_PLATFORM

namespace io_field_tests {

namespace coap = reloco::coap;
namespace io = reloco::io;
namespace modbus = reloco::modbus;
namespace net = reloco::net;
using reloco::duration;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using reactor = io::reactor;

std::string text(span<const std::byte> s) {
  std::string t;
  for (const std::byte b : s) {
    t += static_cast<char>(b);
  }
  return t;
}

// ---- CoAP ---------------------------------------------------------------------------------------------------------

using packet = reloco::array<std::byte, 256>;
io::coap_options fast(unsigned retransmissions = 4) {
  io::coap_options o;
  o.acknowledge = duration::from_millis(4);
  o.retransmissions = retransmissions;
  o.answer = duration::from_millis(100);
  return o;
}
struct outcome {
  int ends{0};
  error end{};
  coap::code code{};
  std::string payload{};
};

class IoCoap : public ::testing::Test {
protected:
  void SetUp() override { ASSERT_TRUE(r.open()); }
  static net::udp_socket socket() {
    auto s = io::udp_bind({net::ipv4_address::loopback(), 0});
    EXPECT_TRUE(s);
    return std::move(*s);
  }
  static net::socket_address address(const net::udp_socket &s) {
    const auto a = s.local_address();
    EXPECT_TRUE(a);
    return a ? *a : net::socket_address(net::ipv4_address::any(), 0);
  }
  static span<const std::byte> get(const test_cell<packet> &room, string_view path, std::uint16_t id = 1,
                                   coap::type t = coap::type::confirmable) {
    coap::message_writer w(room->as_span());
    w.begin(t, coap::code::get, id, coap::token::of(0x1000U + id));
    w.uri_path(path);
    const auto n = w.finish();
    EXPECT_TRUE(n);
    return room->as_span().first(n ? n->size() : 0);
  }
  static auto into(const test_cell<outcome> &o RELOCO_LIFETIMEBOUND) {
    return [&o](result<coap::message> m) noexcept {
      ++o->ends;
      o->end = m ? error{} : m.error();
      if (m) {
        o->code = m->code();
        o->payload = text(m->payload());
      }
    };
  }
  /** What has come to @p s, waiting for it. */
  std::pair<std::vector<std::byte>, net::socket_address> next(const net::udp_socket &s) const {
    std::vector<std::byte> room(300);
    for (int i = 0; i < 2000; ++i) {
      if (const auto d = s.receive_from({room.data(), room.size()}); d) {
        room.resize(d->size);
        return {room, d->sender};
      }
      EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
    }
    ADD_FAILURE() << "nothing came";
    return {{}, {net::ipv4_address::any(), 0}};
  }
  static void send(const net::udp_socket &s, const net::socket_address &to, span<const std::byte> what) {
    EXPECT_TRUE(s.send_to(what, to));
  }
  reactor r;
};

TEST_F(IoCoap, ServerAndClient) {
  const auto theirs = socket();
  const auto ours = socket();
  const reactor::cancel_signal stop(r);
  const test_cell<int> served(0);
  const test_cell<outcome> end{};
  io::coap_server<reactor> server(r);
  server.start(
      theirs,
      [&served](io::coap_call &c) noexcept {
        ++*served;
        if (c.request().path_is("nothing")) {
          return;
        }
        if (!c.request().path_is("a/b")) {
          c.respond(coap::code::not_found);
          return;
        }
        auto &w = c.begin(coap::code::content);
        w.content(coap::content_format::text);
        const string_view said = "hello";
        w.payload_room().first(said.size()).copy_from(said.as_bytes());
        c.finish(said.size());
      },
      [&end](result<void> e) noexcept {
        ++end->ends;
        end->end = e ? error{} : e.error();
      },
      stop);

  io::coap_exchange<reactor> exchange(r, fast());
  const test_cell<packet> request{};
  const test_cell<packet> in{};
  auto ask = [&](string_view path, std::uint16_t id, coap::type t) {
    const test_cell<outcome> o{};
    exchange.start(ours, address(theirs), get(request, path, id, t), in->as_span(), into(o));
    for (int i = 0; i < 2000 && exchange.busy(); ++i) {
      EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
    }
    EXPECT_EQ(o->ends, 1);
    return *o;
  };
  outcome o = ask("a/b", 1, coap::type::confirmable);
  EXPECT_EQ(o.code, coap::code::content);
  EXPECT_EQ(o.payload, "hello");
  EXPECT_EQ(ask("a/c", 2, coap::type::confirmable).code, coap::code::not_found);
  EXPECT_EQ(ask("nothing", 3, coap::type::confirmable).code, coap::code::internal_server_error);
  EXPECT_EQ(ask("a/b", 4, coap::type::non_confirmable).payload, "hello");
  EXPECT_EQ(*served, 4);
  EXPECT_EQ(ask("a/b", 4, coap::type::non_confirmable).payload, "hello"); // the same again
  EXPECT_EQ(*served, 4) << "a request that comes twice is served once";
  EXPECT_EQ(ask("a/b", 5, coap::type::confirmable).payload, "hello");

  (void)stop.emit();
  ASSERT_TRUE(r.run());
  EXPECT_EQ(end->ends, 1);
  EXPECT_EQ(end->end, error{});
}

TEST_F(IoCoap, SendsAgain) {
  const auto theirs = socket();
  const auto ours = socket();
  const test_cell<packet> request{};
  const test_cell<packet> in{};
  const test_cell<outcome> o{};
  io::coap_exchange<reactor> exchange(r, fast());
  exchange.start(ours, address(theirs), get(request, "x"), in->as_span(), into(o));
  const auto first = next(theirs);
  const auto second = next(theirs);
  EXPECT_EQ(first.first, second.first);
  // Something else, and somebody else, first: neither counts.
  send(theirs, first.second, coap::empty_message(coap::type::reset, 77).as_span());
  const auto other = socket();
  send(other, first.second, coap::empty_message(coap::type::reset, 1).as_span());
  // It has been heard; the answer comes on its own, and wants to be acknowledged.
  send(theirs, first.second, coap::empty_message(coap::type::acknowledgement, 1).as_span());
  ASSERT_TRUE(r.run_for(duration::from_millis(30)));
  EXPECT_EQ(o->ends, 0);
  packet room{};
  coap::message_writer w(room.as_span());
  w.begin(coap::type::confirmable, coap::code::content, 900, coap::token::of(0x1001));
  const auto answer = w.finish(string_view("late").as_bytes());
  ASSERT_TRUE(answer);
  send(theirs, first.second, *answer);
  ASSERT_TRUE(r.run());
  EXPECT_EQ(o->ends, 1);
  EXPECT_EQ(o->payload, "late");
  std::vector<std::byte> last;
  for (auto got = next(theirs); !got.first.empty() && got.first != last; got = next(theirs)) { // skips the repeats
    last = got.first;
    if (got.first.size() == 4) {
      break;
    }
  }
  EXPECT_EQ(text({last.data(), last.size()}), std::string("\x60\0\x03\x84", 4));
}

TEST_F(IoCoap, Ends) {
  const auto theirs = socket();
  const auto ours = socket();
  const test_cell<packet> request{};
  const test_cell<packet> in{};
  {
    const test_cell<outcome> o{};
    io::coap_exchange<reactor> exchange(r, fast(2));
    exchange.start(ours, address(theirs), get(request, "x"), in->as_span(), into(o));
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::timed_out);
    int sent = 0;
    std::vector<std::byte> room(300);
    while (theirs.receive_from({room.data(), room.size()})) {
      ++sent;
    }
    EXPECT_EQ(sent, 3);
  }
  {
    const test_cell<outcome> o{};
    io::coap_exchange<reactor> exchange(r, fast());
    exchange.start(ours, address(theirs), get(request, "x"), in->as_span(), into(o));
    const auto got = next(theirs);
    send(theirs, got.second, coap::empty_message(coap::type::reset, 1).as_span());
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::connection_reset);
  }
  {
    const test_cell<outcome> o{};
    const reactor::cancel_signal stop(r);
    io::coap_exchange<reactor> exchange(r);
    exchange.start(ours, address(theirs), get(request, "x"), in->as_span(), into(o), stop);
    ASSERT_TRUE(run_ready(r, duration::from_millis(3)));
    (void)stop.emit();
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::operation_canceled);
    exchange.start(ours, address(theirs), span<const std::byte>(), in->as_span(), into(o));
    ASSERT_TRUE(r.run());
    EXPECT_EQ(o->end, error::invalid_argument);
  }
}

// ---- Modbus -------------------------------------------------------------------------------------------------------

struct tank {
  RELOCO_UNSAFE("atomics, which change only through their own operations")
  mutable reloco::array<std::atomic<std::uint16_t>, 10> values{};

  [[nodiscard]] modbus::exception check(modbus::table t, std::uint16_t first, std::uint16_t count,
                                        bool /*write*/) const noexcept {
    return t != modbus::table::holding_registers || first + count > 10 ? modbus::exception::illegal_address
                                                                       : modbus::exception::none;
  }
  [[nodiscard]] std::uint16_t read(modbus::table, std::uint16_t address) const noexcept {
    return values[address].load(std::memory_order_relaxed);
  }
  void write(modbus::table, std::uint16_t address, std::uint16_t value) const noexcept {
    values[address].store(value, std::memory_order_relaxed);
  }
};

using memory = io::memory_stream<reactor>;
template <typename Framing> class IoModbus : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_TRUE(r.open());
    ASSERT_TRUE(wire->open(1024));
  }
  struct reply {
    int ends{0};
    error end{};
    modbus::pdu pdu{};
  };
  reply ask(const io::modbus_client<Framing> &client, std::uint8_t unit, const modbus::pdu &request) const {
    const test_cell<reply> out{};
    const auto s = wire->first();
    io::modbus_call<memory, Framing> call(r, client);
    call.start(s, unit, request, [&out](result<modbus::pdu> a) noexcept {
      ++out->ends;
      out->end = a ? error{} : a.error();
      out->pdu = a ? *a : modbus::pdu();
    });
    for (int i = 0; i < 2000 && call.busy(); ++i) {
      EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
    }
    EXPECT_EQ(out->ends, 1);
    return *out;
  }
  /** Sends bytes from the device's side. */
  void put(span<const std::byte> bytes) const {
    const auto s = wire->second();
    const reactor::cancel_signal never(r);
    typename memory::write_operation w(r);
    s.start_write(w, bytes, [](result<std::size_t> n) noexcept { EXPECT_TRUE(n); }, never);
    EXPECT_TRUE(run_ready(r, duration::from_millis(1)));
  }
  reactor r;
  const test_cell<io::memory_stream_pair<reactor>> wire{r};
};
using framings = ::testing::Types<modbus::rtu, modbus::tcp>;
TYPED_TEST_SUITE(IoModbus, framings, );

TYPED_TEST(IoModbus, AsksAndAnswers) {
  const tank t{};
  io::modbus_server_options o;
  o.unit = std::uint8_t{7};
  const test_cell<int> ended(0);
  const auto far_end = this->wire->second();
  const reactor::cancel_signal stop(this->r);
  io::modbus_server<memory, TypeParam, tank> server(this->r, o);
  server.start(
      far_end, t,
      [&ended](result<void> e) noexcept {
        EXPECT_TRUE(e);
        ++*ended;
      },
      stop);
  const io::modbus_client<TypeParam> client(duration::from_millis(20));
  const reloco::array<std::uint16_t, 2> values{11, 22};
  EXPECT_EQ(this->ask(client, 7, modbus::write_registers(3, values.as_span())).end, error{});
  const auto got = this->ask(client, 7, modbus::read_holding_registers(3, 2));
  const auto registers = modbus::registers_in(got.pdu.bytes(), 2);
  ASSERT_TRUE(registers);
  EXPECT_EQ(registers->at(1), 22);
  EXPECT_EQ(modbus::exception_in(this->ask(client, 7, modbus::read_coils(0, 1)).pdu.bytes()),
            modbus::exception::illegal_address);
  EXPECT_EQ(this->ask(client, 8, modbus::read_coils(0, 1)).end, error::timed_out); // nobody is that
  EXPECT_EQ(this->ask(client, 7, modbus::pdu()).end, error::invalid_argument);
  if (std::is_same_v<TypeParam, modbus::rtu>) {
    EXPECT_EQ(this->ask(client, 0, modbus::write_register(1, 99)).end, error{}); // to all, who say nothing
  } else {
    EXPECT_EQ(this->ask(client, 7, modbus::write_register(1, 99)).end, error{});
  }
  EXPECT_EQ(this->ask(client, 7, modbus::read_holding_registers(1, 1)).pdu.bytes()[3], std::byte{99});
  (void)stop.emit();
  ASSERT_TRUE(run_ready(this->r, duration::from_millis(2)));
  EXPECT_EQ(*ended, 1);
}

using IoModbusTcp = IoModbus<modbus::tcp>;
TEST_F(IoModbusTcp, DropsLateAnswers) {
  const io::modbus_client<modbus::tcp> client(duration::from_millis(5));
  const auto request = modbus::read_holding_registers(0, 1);
  EXPECT_EQ(ask(client, 1, request).end, error::timed_out);
  reloco::array<std::byte, 40> room{};
  const reloco::array<std::byte, 4> old{std::byte{3}, std::byte{2}, std::byte{0}, std::byte{1}};
  const reloco::array<std::byte, 4> right{std::byte{3}, std::byte{2}, std::byte{0}, std::byte{2}};
  const auto a = modbus::tcp::write(room.as_span(), 1, old.as_span(), 1);
  ASSERT_TRUE(a);
  const std::size_t size = a->size();
  ASSERT_TRUE(modbus::tcp::write(room.as_span().subspan(size), 1, right.as_span(), 2));
  put(room.as_span().first(2 * size));
  const auto got = ask(client, 1, request);
  EXPECT_EQ(got.end, error{});
  EXPECT_EQ(got.pdu.bytes()[3], std::byte{2});
}

using IoModbusRtu = IoModbus<modbus::rtu>;
TEST_F(IoModbusRtu, NoiseAndSilence) {
  const tank t{};
  io::modbus_server_options o;
  o.silence = duration::from_millis(5);
  const auto near_end = wire->first();
  const test_cell<int> ended(0);
  io::modbus_server<memory, modbus::rtu, tank> server(r, o);
  // The server is at the near end here, and the test at the far one.
  server.start(near_end, t, [&ended](result<void>) noexcept { ++*ended; });
  reloco::array<std::byte, 40> room{};
  const auto request = modbus::read_holding_registers(0, 1);
  const auto whole = modbus::rtu::write(room.as_span(), 1, request.bytes());
  ASSERT_TRUE(whole);
  put(whole->first(5));
  ASSERT_TRUE(r.run_for(duration::from_millis(12))); // the rest never comes
  const reloco::array<std::byte, 3> noise{std::byte{0x55}, std::byte{0xAA}, std::byte{0x55}};
  put(noise.as_span());
  put(*whole);
  const auto far_end = wire->second();
  const test_cell<reloco::array<std::byte, 40>> in{};
  const test_cell<std::size_t> size(0U);
  const reactor::cancel_signal stop(r);
  memory::read_operation read(r);
  far_end.start_read(read, in->as_span(), [&size](result<std::size_t> n) noexcept { *size = n ? *n : 0; }, stop);
  ASSERT_TRUE(run_ready(r, duration::from_millis(3)));
  EXPECT_EQ(*size, 7U);
  server.cancel();
  ASSERT_TRUE(run_ready(r, duration::from_millis(3)));
  EXPECT_EQ(*ended, 1);
}

#if RELOCO_HAS_COROUTINES
reloco::task<void> converse(const reactor &r, const net::udp_socket &ours, net::socket_address server,
                            span<const std::byte> request, span<std::byte> in, const memory &s, outcome &o,
                            int &value) {
  const auto m = co_await io::coap_request(r, ours, server, request, in);
  o.end = m ? error{} : m.error();
  o.payload = m ? text(m->payload()) : "";
  const io::modbus_client<modbus::tcp> client;
  const auto a = co_await io::modbus_request(r, client, s, 1, modbus::read_holding_registers(4, 1));
  if (a) {
    const auto v = modbus::registers_in(a->bytes(), 1);
    value = v ? v->at(0) : -1;
  }
}
TEST_F(IoCoap, Coroutines) {
  const auto theirs = socket();
  const auto ours = socket();
  io::coap_server<reactor> server(r);
  server.start(
      theirs, [](io::coap_call &c) noexcept { c.respond(coap::code::content, string_view("yes").as_bytes()); },
      [](result<void>) noexcept {});
  const test_cell<io::memory_stream_pair<reactor>> wire(r);
  ASSERT_TRUE(wire->open(1024));
  const tank t{};
  t.write(modbus::table::holding_registers, 4, 1234);
  const auto far_end = wire->second();
  io::modbus_server<memory, modbus::tcp, tank> device(r);
  const auto near_end = wire->first();
  device.start(far_end, t, [](result<void>) noexcept {});
  const test_cell<packet> request{};
  packet in{};
  outcome o;
  int value = 0;
  ASSERT_TRUE(io::spawn(r, converse(r, ours, address(theirs), get(request, "x"), in.as_span(), near_end, o, value)));
  for (int i = 0; i < 2000 && value == 0; ++i) {
    ASSERT_TRUE(run_ready(r, duration::from_millis(1)));
  }
  EXPECT_EQ(o.payload, "yes");
  EXPECT_EQ(value, 1234);
}
#endif

} // namespace io_field_tests

#endif
