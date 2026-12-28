// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// dfu.hpp.
//
// Input: [mode] then requests of [request] [block] [size], or for mode bit 7 a DFU file.
// Checked: whatever the host asks for, the target gets the pieces of a download in order and without gaps, `finish`
// once with the size of all of them, and answers fit into the request; a file that is taken has a good suffix.

#include "fuzz_common.hpp"

#include <reloco/dfu.hpp>

#include <algorithm>
#include <vector>

namespace {

using reloco::result;
using reloco::span;

struct target {
  std::size_t size{0};
  std::size_t largest{0};
  bool open{false};
  std::vector<std::byte> image{std::vector<std::byte>(1000)};

  result<void> write(std::size_t offset, span<const std::byte> piece) noexcept {
    RELOCO_FUZZ_CHECK(!piece.empty() && (offset == 0 || (open && offset == size)));
    open = true;
    size = offset + piece.size();
    if (size > largest) {
      open = false;
      return reloco::unexpected(reloco::error::capacity_exceeded);
    }
    return {};
  }
  result<void> finish(std::size_t all) noexcept {
    RELOCO_FUZZ_CHECK(open && all == size);
    open = false;
    return all % 3 == 0 ? result<void>(reloco::unexpected(reloco::error::security_violation)) : result<void>();
  }
  result<std::size_t> read(std::size_t offset, span<std::byte> out) noexcept {
    const std::size_t n = offset < image.size() ? std::min(out.size(), image.size() - offset) : 0;
    std::fill_n(out.begin(), n, std::byte{7});
    return n;
  }
};

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  if ((mode & 128U) != 0) {
    const auto f = reloco::read_dfu_file(in.bytes());
    RELOCO_FUZZ_CHECK(!f || in.size() >= 16);
    return 0;
  }
  target t;
  t.largest = 64U * in.take_byte();
  reloco::dfu_options o;
  o.transfer_size = 64;
  o.can_upload = (mode & 1U) != 0;
  o.tolerates_manifestation = (mode & 2U) != 0;
  o.will_detach = (mode & 4U) != 0;
  reloco::dfu_device<target> d(t, o);
  std::vector<std::byte> buffer(256);
  unsigned block = 0;
  while (in.size() != 0) {
    const unsigned op = in.take_byte();
    const unsigned what = in.take_byte();
    if ((op & 0x70U) == 0x70U) {
      d.bus_reset();
      continue;
    }
    block = (op & 0x80U) != 0 ? what : block; // or the next one
    const std::size_t n = (op & 0x40U) != 0 ? what : 64;
    const auto r = d.control(static_cast<std::uint8_t>(op & 7U), static_cast<std::uint16_t>(block),
                             reloco_fuzz::out_span(buffer).first(n));
    RELOCO_FUZZ_CHECK(!r || *r <= n);
    block += (op & 7U) == 1 || (op & 7U) == 2 ? 1U : 0U;
    RELOCO_FUZZ_CHECK((d.state() == reloco::dfu_state::error) == (d.status() != reloco::dfu_status::ok));
  }
  return 0;
}
