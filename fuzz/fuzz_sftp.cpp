// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sftp.hpp: whatever a server sends, each request reads its answer from it or an error, and nothing lies outside of
// what was received. The input is what the server sends; its first byte says how much of it comes at a time.

#include <reloco/array.hpp>
#include <reloco/sftp.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include "fuzz_common.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace {

namespace sftp = reloco::sftp;

void check(bool ok) noexcept {
  if (!ok) {
    std::abort();
  }
}

std::uint8_t touch(reloco::string_view s) noexcept {
  std::uint8_t sum = 0;
  for (const char c : s) {
    sum = static_cast<std::uint8_t>(sum + static_cast<std::uint8_t>(c));
  }
  return sum;
}
volatile std::uint8_t sink;

void read_all(const sftp::reply &r) noexcept {
  reloco::array<std::byte, 64> room{};
  sftp::handle h;
  if (const auto opened = sftp::open("a").answer_of(r)) {
    h = *opened;
    check(h.bytes().size() <= sftp::handle::max_size);
  }
  if (const auto n = sftp::read(h, 0, room.as_span()).answer_of(r)) {
    check(*n <= room.size());
  }
  if (auto names = sftp::read_directory(h).answer_of(r)) {
    for (auto e = names->next(); e && e->has_value(); e = names->next()) {
      sink = static_cast<std::uint8_t>(touch((*e)->name) + touch((*e)->line));
      check((*e)->name.size() + (*e)->line.size() <= r.body.size());
    }
  }
  if (const auto a = sftp::stat("a").answer_of(r)) {
    check(static_cast<int>(a->is_file()) + static_cast<int>(a->is_directory()) + static_cast<int>(a->is_link()) <= 1);
  }
  if (const auto p = sftp::real_path("a").answer_of(r)) {
    sink = touch(*p);
  }
  if (!sftp::close(h).answer_of(r)) {
    sink = touch(r.message());
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input given(data, size);
  const std::size_t piece = std::size_t{given.take_byte()} + 1U;
  reloco::span<const std::byte> rest = given.bytes();
  reloco::array<std::byte, sftp::client::min_room> in{};
  reloco::array<std::byte, sftp::client::min_room> out{};
  sftp::client files(in.as_span(), out.as_span());
  check(files.start().has_value());
  while (!rest.empty()) {
    const std::size_t n = files.accept(rest.first(std::min(piece, rest.size())));
    check(n != 0); // after next() found no whole message there is always room
    rest = rest.subspan(n);
    for (;;) {
      const auto r = files.next();
      if (!r) {
        return 0;
      }
      if (!r->has_value()) {
        break;
      }
      read_all(**r);
    }
    if (files.is_ready()) {
      const auto id = files.send(sftp::rename("a", "b", true));
      check(id.has_value() || !files.can().replaces || files.output().size() > 900);
    }
  }
  return 0;
}
