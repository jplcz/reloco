// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// delta.hpp: any bytes as a patch, and as two versions.
//
// Checked: a patch never writes more than the size it names, and reads only the old version; the patch between two
// versions gives the second one, however it is cut into pieces, also from the middle on.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/delta.hpp>

#include <algorithm>
#include <cstdint>

namespace {

using reloco::result;
using reloco::span;

struct sink {
  reloco::array<std::byte, 4200> all{};
  std::size_t size{0};
  bool keep{true};
  result<void> write(span<const std::byte> more) noexcept {
    RELOCO_FUZZ_CHECK(!more.empty());
    if (keep) {
      RELOCO_FUZZ_CHECK(more.size() <= all.size() - size);
      all.as_span().subspan(size, more.size()).copy_from(more);
    }
    size += more.size();
    return size > (std::size_t{1} << 20U) ? result<void>(reloco::unexpected(reloco::error::no_space)) : result<void>();
  }
};

void put_number(span<std::byte> out, std::size_t &at, std::uint32_t v) {
  while (v > 0x7FU) {
    out[at++] = static_cast<std::byte>(v & 0x7FU) | std::byte{0x80};
    v >>= 7U;
  }
  out[at++] = static_cast<std::byte>(v);
}

/** With a head that is right, so that what follows is used. */
void any_patch(span<const std::byte> in) {
  if (in.size() < 3) {
    return;
  }
  const std::size_t cut = std::to_integer<std::size_t>(in[0]) * (in.size() - 3) / 256;
  const span<const std::byte> old = in.subspan(3, cut);
  static reloco::array<std::byte, 32> head;
  std::size_t n = 0;
  for (const char c : {'R', 'L', 'D', '1'}) {
    head[n++] = static_cast<std::byte>(c);
  }
  const std::uint32_t size = std::to_integer<std::uint32_t>(in[1]) * std::to_integer<std::uint32_t>(in[2]) * 4U;
  put_number(head.as_span(), n, static_cast<std::uint32_t>(old.size()));
  put_number(head.as_span(), n, size);
  const std::uint32_t sum = reloco::crc32::compute(old);
  for (unsigned i = 0; i < 64; i += 8) {
    head[n++] = i < 32 ? static_cast<std::byte>(sum >> i & 0xFFU) : std::byte{0};
  }
  reloco::array<std::byte, 48> work{};
  reloco::delta_memory from(old);
  sink to;
  to.keep = false;
  reloco::delta_patcher p(work.as_span());
  RELOCO_FUZZ_CHECK(p.write(from, to, head.as_span().first(n)).has_value());
  const bool good = p.write(from, to, in.subspan(3 + cut)).has_value();
  RELOCO_FUZZ_CHECK(to.size <= p.made() && p.made() <= size && (!good || to.size + work.size() > p.made()));
  RELOCO_FUZZ_CHECK(!p.finish().has_value() || to.size == size);
}

void two_versions(span<const std::byte> in) {
  if (in.size() < 3) {
    return;
  }
  const std::size_t cut = std::to_integer<std::size_t>(in[0]) * (in.size() - 3) / 256;
  const span<const std::byte> old = in.subspan(3, cut);
  const span<const std::byte> wanted = in.subspan(3 + cut);
  const auto patch = reloco::make_delta(old, wanted);
  RELOCO_FUZZ_CHECK(patch.has_value());
  const std::size_t already = std::to_integer<std::size_t>(in[1]) * wanted.size() / 255;
  reloco::array<std::byte, 256> work{};
  reloco::delta_memory from(old);
  static sink to;
  to.size = 0;
  reloco::delta_patcher p(work.as_span().first(1 + std::to_integer<std::size_t>(in[2])), already);
  for (span<const std::byte> rest = *patch; !rest.empty();) {
    const std::size_t n = std::min<std::size_t>(rest.size(), 1 + std::to_integer<std::size_t>(in[1]));
    RELOCO_FUZZ_CHECK(p.write(from, to, rest.first(n)).has_value());
    rest = rest.subspan(n);
  }
  RELOCO_FUZZ_CHECK(p.finish().has_value() && to.size == wanted.size() - already);
  RELOCO_FUZZ_CHECK(std::equal(wanted.begin() + static_cast<std::ptrdiff_t>(already), wanted.end(), to.all.begin()));
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const span<const std::byte> all(reinterpret_cast<const std::byte *>(data), size < 4096 ? size : 4096);
  any_patch(all);
  two_versions(all);
  return 0;
}
