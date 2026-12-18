// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/crc.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

std::vector<std::uint8_t> sample_bytes(std::size_t n) {
  std::vector<std::uint8_t> out(n);
  std::uint32_t state = 0x1234567u;
  for (auto &b : out) {
    state = state * 1103515245u + 12345u;
    b = static_cast<std::uint8_t>(state >> 16);
  }
  return out;
}

template <typename P> void check_engine() {
  RELOCO_UNSAFE("test code: indexes stay within the sizes the test set up") {
    using bitwise = reloco::crc<P>;
    using table = reloco::crc<P, reloco::crc_mode::table>;
    const auto data = sample_bytes(1000);
    const reloco::span<const std::uint8_t> all(data.data(), data.size());
    const auto expected = bitwise::compute(all);
    EXPECT_EQ(expected, table::compute(all));
    // Incremental, in uneven pieces, equals one-shot.
    bitwise running;
    running.update(all.first(1)).update(all.subspan(1, 99));
    for (std::size_t i = 100; i < 200; ++i)
      running.update_byte(data[i]);
    running.update(all.subspan(200));
    EXPECT_EQ(expected, running.value());
    // Resuming from a published value continues the same computation.
    const auto head = bitwise::compute(all.first(333));
    EXPECT_EQ(expected, bitwise::resume(head).update(all.subspan(333)).value());
    EXPECT_EQ(expected, table::resume(head).update(all.subspan(333)).value());
    // reset() starts over; the empty input has the catalogue's init^xorout form.
    running.reset();
    EXPECT_EQ(bitwise().value(), running.value());
  }
}

} // namespace

TEST(CrcTest, EveryPresetAgreesAcrossModesPiecesAndResume) {
  check_engine<reloco::crc8_params>();
  check_engine<reloco::crc16_ccitt_false_params>();
  check_engine<reloco::crc16_xmodem_params>();
  check_engine<reloco::crc16_modbus_params>();
  check_engine<reloco::crc32_params>();
  check_engine<reloco::crc32c_params>();
  check_engine<reloco::crc32_mpeg2_params>();
  check_engine<reloco::crc64_xz_params>();
  check_engine<reloco::crc64_ecma182_params>();
}

TEST(CrcTest, AcceptsEveryByteLikeInput) {
  RELOCO_UNSAFE("test code: fixed test buffers are indexed within their bounds") {
    const reloco::string_view text("123456789");
    EXPECT_EQ(0xCBF43926u, reloco::crc32::compute(reloco::span<const char>(text)));
    const std::byte bytes[] = {std::byte{'1'}, std::byte{'2'}, std::byte{'3'}, std::byte{'4'}, std::byte{'5'},
                               std::byte{'6'}, std::byte{'7'}, std::byte{'8'}, std::byte{'9'}};
    EXPECT_EQ(0xE3069283u, reloco::crc32c::compute(reloco::span<const std::byte>(bytes)));
  }
}

TEST(CrcTest, UsableInConstantExpressions) {
  constexpr reloco::array<char, 3> abc{'a', 'b', 'c'};
  constexpr std::uint32_t value = reloco::crc32::compute(abc.as_span());
  static_assert(value == 0x352441C2u, "CRC-32 of \"abc\"");
  EXPECT_EQ(0x352441C2u, value);
  static_assert(reloco::crc32().value() == 0, "CRC-32 of nothing");
  static_assert(reloco::crc16_ccitt_false().value() == 0xFFFF, "CRC-16/IBM-3740 of nothing is its init");
}

TEST(CrcTest, ZlibStyleContinuationFromZero) {
  // zlib's crc32(0, ...) starts a computation: resume(0) must be a fresh CRC-32.
  const reloco::string_view text("hello");
  EXPECT_EQ(reloco::crc32::compute(reloco::span<const char>(text)),
            reloco::crc32::resume(0).update(reloco::span<const char>(text)).value());
}
