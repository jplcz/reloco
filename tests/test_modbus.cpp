// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>

#include <reloco/modbus.hpp>

#include <vector>

namespace modbus_tests {

namespace modbus = reloco::modbus;
using modbus::exception;
using modbus::table;
using reloco::error;
using reloco::span;
using bytes = std::vector<unsigned>;

bytes list(span<const std::byte> v) {
  bytes out;
  for (const std::byte b : v) {
    out.push_back(std::to_integer<unsigned>(b));
  }
  return out;
}
struct wire {
  explicit wire(const bytes &v) : size(v.size()) {
    for (std::size_t i = 0; i < v.size(); ++i) {
      data[i] = static_cast<std::byte>(v.at(i));
    }
  }
  [[nodiscard]] span<const std::byte> get() const RELOCO_LIFETIMEBOUND { return data.as_span().first(size); }
  reloco::array<std::byte, 300> data{};
  std::size_t size;
};

struct pump {
  reloco::array<std::uint16_t, 200> registers{};
  reloco::array<bool, 200> coils{};
  int writes{0};

  [[nodiscard]] exception check(table t, std::uint16_t first, std::uint16_t count, bool write) const noexcept {
    if (write && (t == table::discrete_inputs || t == table::input_registers)) {
      return exception::device_failure; // serve never does that
    }
    return first + unsigned{count} > 200 ? exception::illegal_address : exception::none;
  }
  [[nodiscard]] std::uint16_t read(table t, std::uint16_t address) const noexcept {
    switch (t) {
    case table::coils:
      return coils[address] ? 1 : 0;
    case table::discrete_inputs:
      return address % 3 == 0 ? 1 : 0;
    case table::holding_registers:
      return registers[address];
    default:
      return static_cast<std::uint16_t>(address * 100U);
    }
  }
  void write(table t, std::uint16_t address, std::uint16_t value) noexcept {
    ++writes;
    if (t == table::coils) {
      coils[address] = value != 0;
    } else {
      registers[address] = value;
    }
  }
};

struct reply {
  reloco::array<std::byte, modbus::max_pdu> room{};
  std::size_t size{0};
  [[nodiscard]] span<const std::byte> get() const RELOCO_LIFETIMEBOUND { return room.as_span().first(size); }
};
reply ask(pump &p, span<const std::byte> request) {
  reply out;
  const auto r = modbus::serve(request, p, out.room.as_span());
  EXPECT_TRUE(r);
  out.size = r ? r->size() : 0;
  return out;
}

TEST(Modbus, FramesOfTheSpecification) {
  reloco::array<std::byte, modbus::max_frame> out{};
  const auto request = modbus::read_holding_registers(0x6B, 3);
  EXPECT_EQ(list(request.bytes()), (bytes{3, 0, 0x6B, 0, 3}));
  const auto serial = modbus::rtu::write(out.as_span(), 0x11, request.bytes());
  ASSERT_TRUE(serial);
  EXPECT_EQ(list(*serial), (bytes{0x11, 3, 0, 0x6B, 0, 3, 0x76, 0x87}));
  const auto tcp = modbus::tcp::write(out.as_span(), 0x11, request.bytes(), 0x1234);
  ASSERT_TRUE(tcp);
  EXPECT_EQ(list(*tcp), (bytes{0x12, 0x34, 0, 0, 0, 6, 0x11, 3, 0, 0x6B, 0, 3}));
}

TEST(Modbus, ReadsFramesInPieces) {
  reloco::array<std::byte, modbus::max_frame> out{};
  const wire answer({3, 4, 0, 1, 0x80, 2});
  const auto serial = modbus::rtu::write(out.as_span(), 9, answer.get());
  ASSERT_TRUE(serial);
  for (std::size_t n = 0; n < serial->size(); ++n) {
    const auto part = modbus::rtu::read(serial->first(n));
    ASSERT_TRUE(part) << n;
    EXPECT_FALSE(part->has_value()) << n;
  }
  const auto all = modbus::rtu::read(*serial);
  ASSERT_TRUE(all && all->has_value());
  EXPECT_EQ((*all)->unit, 9);
  EXPECT_EQ((*all)->consumed, serial->size());
  const auto registers = modbus::registers_in((*all)->pdu, 2);
  ASSERT_TRUE(registers);
  EXPECT_EQ(registers->at(1), 0x8002);
  EXPECT_EQ(registers->at_u32(0), 0x18002U);
  EXPECT_EQ(modbus::registers_in((*all)->pdu, 3).error(), error::bad_message);
  out[4] ^= std::byte{1};
  EXPECT_EQ(modbus::rtu::read(span<const std::byte>(out.as_span())).error(), error::bad_message);
  EXPECT_EQ(modbus::rtu::read(wire({9, 0x50, 0}).get()).error(), error::invalid_argument);

  // each function has its own way to say how long it is, as a request and as an answer
  pump p;
  const reloco::array<std::uint16_t, 3> values{1, 2, 3};
  const reloco::array<bool, 9> bits{true, false, true, false, false, false, false, false, true};
  const std::vector<modbus::pdu> requests{modbus::read_coils(0, 9),
                                          modbus::read_discrete_inputs(1, 20),
                                          modbus::read_holding_registers(0, 125),
                                          modbus::read_input_registers(3, 1),
                                          modbus::write_coil(4, true),
                                          modbus::write_register(5, 77),
                                          modbus::write_registers(6, values.as_span()),
                                          modbus::write_coils(7, bits.as_span()),
                                          modbus::mask_register(5, 0xF0, 0x0F),
                                          modbus::read_input_registers(199, 2)};
  for (const modbus::pdu &r : requests) {
    ASSERT_FALSE(r.empty());
    const reply a = ask(p, r.bytes());
    const auto checked = modbus::check_answer(r.bytes(), a.get());
    EXPECT_EQ(checked.has_value(), modbus::exception_in(a.get()) == exception::none);
    for (const bool is_answer : {false, true}) {
      const auto f = modbus::rtu::write(out.as_span(), 1, is_answer ? a.get() : r.bytes());
      ASSERT_TRUE(f);
      const auto back = modbus::rtu::read(*f, is_answer);
      ASSERT_TRUE(back && back->has_value());
      EXPECT_EQ((*back)->consumed, f->size());
      EXPECT_FALSE(modbus::rtu::read(f->first(f->size() - 1), is_answer).value_or(modbus::frame{}).has_value());
    }
  }
}

TEST(Modbus, ServesADevice) {
  pump p;
  p.registers[10] = 0x12;
  EXPECT_EQ(list(ask(p, modbus::read_holding_registers(9, 2).bytes()).get()), (bytes{3, 4, 0, 0, 0, 0x12}));
  EXPECT_EQ(list(ask(p, modbus::read_input_registers(3, 1).bytes()).get()), (bytes{4, 2, 1, 44}));
  EXPECT_EQ(list(ask(p, modbus::read_discrete_inputs(0, 10).bytes()).get()), (bytes{2, 2, 0x49, 2}));
  EXPECT_EQ(list(ask(p, modbus::write_coil(3, true).bytes()).get()), (bytes{5, 0, 3, 0xFF, 0}));
  EXPECT_TRUE(p.coils[3]);
  const reply coils = ask(p, modbus::read_coils(1, 3).bytes());
  const auto seen = modbus::bits_in(coils.get(), 3);
  ASSERT_TRUE(seen);
  EXPECT_FALSE(seen->at(0));
  EXPECT_TRUE(seen->at(2));
  (void)ask(p, modbus::mask_register(10, 0xF2, 0x25).bytes()); // the example of the specification
  EXPECT_EQ(p.registers[10], 0x17);
  EXPECT_EQ(list(ask(p, wire({23, 0, 20, 0, 2, 0, 20, 0, 1, 2, 0, 5}).get()).get()), (bytes{23, 4, 0, 5, 0, 0}));
}

TEST(Modbus, RefusesAsAWhole) {
  pump p;
  auto why = [&p](const bytes &request) { return modbus::exception_in(ask(p, wire(request).get()).get()); };
  EXPECT_EQ(why({3, 0, 199, 0, 2}), exception::illegal_address);
  EXPECT_EQ(why({3, 0xFF, 0xFF, 0, 2}), exception::illegal_address);
  EXPECT_EQ(why({3, 0, 0, 0, 0}), exception::illegal_value);
  EXPECT_EQ(why({3, 0, 0, 0, 126}), exception::illegal_value);
  EXPECT_EQ(why({3, 0, 0, 0}), exception::illegal_value);
  EXPECT_EQ(why({5, 0, 0, 0x12, 0}), exception::illegal_value);
  EXPECT_EQ(why({16, 0, 199, 0, 2, 4, 0, 1, 0, 2}), exception::illegal_address);
  EXPECT_EQ(why({16, 0, 0, 0, 2, 3, 0, 1, 0}), exception::illegal_value);
  EXPECT_EQ(why({15, 0, 0, 0, 9, 1, 0}), exception::illegal_value);
  EXPECT_EQ(why({23, 0, 199, 0, 5, 0, 0, 0, 1, 2, 0, 1}), exception::illegal_address);
  EXPECT_EQ(why({22, 0, 0, 0}), exception::illegal_value);
  EXPECT_EQ(why({99}), exception::illegal_function);
  EXPECT_EQ(p.writes, 0);
  const wire refused({0x83, 2});
  EXPECT_EQ(modbus::check_answer(modbus::read_holding_registers(0, 1).bytes(), refused.get()).error(),
            error::permission_denied);
  EXPECT_TRUE(modbus::read_coils(0, 2001).empty());
  EXPECT_TRUE(modbus::read_holding_registers(0, 126).empty());
}

} // namespace modbus_tests
