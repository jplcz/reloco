// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// executable_memory.hpp: code that the test makes itself, and runs.

#include <gtest/gtest.h>

#include <reloco/error.hpp>
#include <reloco/executable_memory.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#if RELOCO_HAS_CODE_SYSTEM

namespace {

using reloco::error;
constexpr std::size_t entry = 64; // a sanitizer may look at the bytes in front of a function

[[maybe_unused]] void put(std::vector<std::byte> &code, std::uint32_t word) {
  for (unsigned i = 0; i < 4; ++i) {
    code.push_back(static_cast<std::byte>(word >> (8U * i) & 0xFFU));
  }
}
// A function that returns a number below 256.
std::vector<std::byte> returns(unsigned value) {
  std::vector<std::byte> code;
#if defined(__x86_64__) || defined(__i386__) || defined(_M_X64) || defined(_M_IX86)
  code.push_back(std::byte{0xB8}); // mov eax, value
  put(code, value);
  code.push_back(std::byte{0xC3}); // ret
#elif defined(__aarch64__) || defined(_M_ARM64)
  put(code, 0x52800000U | value << 5U); // mov w0, #value
  put(code, 0xD65F03C0U);               // ret
#elif defined(__arm__)
  put(code, 0xE3A00000U | value); // mov r0, #value
  put(code, 0xE12FFF1EU);         // bx lr
#elif defined(__riscv)
  put(code, 0x00000513U | value << 20U); // li a0, value
  put(code, 0x00008067U);                // ret
#endif
  return code;
}

TEST(ExecutableMemory, WriteThenRunAndAgain) {
  const std::vector<std::byte> first = returns(42);
  if (first.empty()) {
    GTEST_SKIP() << "no code for this machine";
  }
  auto draft = reloco::writable_code::try_create(100);
  ASSERT_TRUE(draft);
  EXPECT_EQ(draft->size() % reloco::default_code_system::page_size(), 0U);
  draft->bytes().subspan(entry, first.size()).copy_from(first);
  auto ready = std::move(*draft).try_seal();
  ASSERT_TRUE(ready);
  EXPECT_TRUE(ready->bytes().subspan(entry, first.size()).equals(first));
  RELOCO_UNSAFE("returns() made a function of this type, and `ready` lives longer") {
    EXPECT_EQ(ready->function<int()>(entry)(), 42);
    auto again = std::move(*ready).try_unseal();
    ASSERT_TRUE(again);
    const std::vector<std::byte> second = returns(7);
    again->bytes().subspan(entry, second.size()).copy_from(second);
    const auto done = std::move(*again).try_seal();
    ASSERT_TRUE(done);
    EXPECT_EQ(done->function<int()>(entry)(), 7);
  }
}
TEST(ExecutableMemory, WritingWhileItRuns) {
  const std::vector<std::byte> one = returns(1);
  if (one.empty()) {
    GTEST_SKIP() << "no code for this machine";
  }
  auto live = reloco::live_code::try_create(1);
  if (!live && live.error() == error::unsupported_operation) {
    GTEST_SKIP() << "no pages at two addresses here";
  }
  ASSERT_TRUE(live);
  RELOCO_UNSAFE("nothing runs yet where something is written, and `live` lives longer than the calls") {
    for (unsigned i = 1; i <= 20; ++i) {
      const std::vector<std::byte> code = returns(i);
      ASSERT_TRUE(live->try_write(i * entry, code));
      for (unsigned j = 1; j <= i; ++j) {
        ASSERT_EQ(live->function<int()>(j * entry)(), static_cast<int>(j));
      }
    }
    EXPECT_EQ(live->address(entry) - live->address(0), entry);
    EXPECT_EQ(live->try_write(live->size() - 1, one).error(), error::out_of_bounds);
    auto moved = std::move(*live);
    EXPECT_EQ(moved.function<int()>(entry)(), 1);
  }
}
TEST(ExecutableMemory, SizesThatCannotBe) {
  EXPECT_EQ(reloco::writable_code::try_create(0).error(), error::invalid_argument);
  EXPECT_EQ(reloco::writable_code::try_create(SIZE_MAX).error(), error::allocation_failed);
  EXPECT_FALSE(reloco::writable_code::try_create(SIZE_MAX - 0x100000U).has_value());
}

} // namespace

#endif
