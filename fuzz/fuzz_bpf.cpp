// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// bpf.hpp.
//
// Input: [flags] [size of the memory] then a program; with flags % 2, codes are made valid more often.
// Checked: whatever a program is, it is refused or ends; it writes nothing but what it may; and it gives the same
// twice, whatever its machine did before.

#include "fuzz_common.hpp"

#include <reloco/bpf.hpp>

#include <memory>
#include <vector>

namespace {
using reloco::span;
using bytes = std::vector<std::byte>;

reloco::bpf_verifier<256> work;
reloco::bpf_machine<3> machine;
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  const unsigned flags = in.take_byte();
  const std::size_t room = in.take_byte() % 65U;
  const auto rest = in.bytes();
  bytes code(rest.begin(), rest.end()); // of exactly that size, for the sanitizer
  if (flags % 2 != 0) {
    code.resize(code.size() / 8 * 8);
    for (std::size_t i = 0; i < code.size(); i += 8) {
      const auto registers = std::to_integer<unsigned>(code[i + 1]);
      code[i + 1] = static_cast<std::byte>((registers & 15U) % 10U | (registers >> 4U) % 11U << 4U);
      code[i + 3] = (code[i + 2] & std::byte{0x80}) != std::byte{0} ? std::byte{0xFF} : std::byte{0};
    }
  }
  const auto p = work.verify(code);
  if (!p) {
    RELOCO_FUZZ_CHECK(p.error().at <= code.size() / 8 && !p.error().what.empty());
    return 0;
  }
  bytes a(room, std::byte{0x5A});
  bytes b = a;
  const bytes constant(16, std::byte{3});
  const auto run = [&](bytes &memory, reloco::bpf_machine<3> &m) {
    const reloco::array<reloco::bpf_region, 2> all{
        {reloco::bpf_region::writable(memory), reloco::bpf_region::read_only(constant)}};
    auto calls = [](std::uint32_t n, const reloco::bpf_arguments &x,
                    const reloco::bpf_memory &of) noexcept -> reloco::result<std::uint64_t> {
      const auto part = of.write(x[0], x[1]);
      if (!part) {
        return n % 2 == 0 ? reloco::result<std::uint64_t>(reloco::unexpected(part.error()))
                          : reloco::result<std::uint64_t>(reloco::bpf_address(1, n));
      }
      for (std::byte &v : *part) {
        v ^= static_cast<std::byte>(n);
      }
      return part->size();
    };
    return m.run(*p, all, 2000, calls);
  };
  const auto fresh = std::make_unique<reloco::bpf_machine<3>>();
  const auto x = run(a, machine);
  const auto y = run(b, *fresh);
  RELOCO_FUZZ_CHECK(x.has_value() == y.has_value() && a == b);
  RELOCO_FUZZ_CHECK(x ? *x == *y : x.error() == y.error());
  RELOCO_FUZZ_CHECK(constant == bytes(16, std::byte{3}));
  return 0;
}
