// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// sse.hpp.
//
// Input: [room] [size of the pieces] then the stream.
// Checked: the events are the same whatever the pieces are that the stream comes in; an event that was read, written
// and read again is the same.

#include "fuzz_common.hpp"

#include <reloco/sse.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using reloco::span;
using reloco::string_view;

struct event {
  bool lost;
  std::string type;
  std::string data;
  std::string id;
  std::uint64_t retry;
  bool operator==(const event &o) const {
    return lost == o.lost && type == o.type && data == o.data && id == o.id && retry == o.retry;
  }
};
std::string copy(string_view v) { return {v.begin(), v.end()}; }

event taken(const reloco::sse_event &e) {
  return {false, copy(e.type), copy(e.data), copy(e.id), e.retry.has_value() ? e.retry->as_millis() + 1 : 0};
}
std::vector<event> all(span<const std::byte> in, std::size_t room, std::size_t piece) {
  std::vector<char> storage(room);
  reloco::sse_parser p(span<char>(storage.data(), storage.size()));
  std::vector<event> out;
  while (!in.empty()) {
    span<const std::byte> part = in.first(std::min(piece, in.size()));
    in = in.subspan(part.size());
    for (;;) {
      const auto e = p.next(part);
      if (!e) {
        RELOCO_FUZZ_CHECK(e.error() == reloco::error::message_too_large);
        out.push_back({true, {}, {}, {}, 0});
      } else if (e->has_value()) {
        out.push_back(taken(**e));
        std::vector<char> text(4 * in.size() + 8 * (*e)->data.size() + 1000);
        const auto written = reloco::write_sse_event(span<char>(text.data(), text.size()), **e);
        RELOCO_FUZZ_CHECK_OK(written);
        std::vector<char> again(room);
        reloco::sse_parser other(span<char>(again.data(), again.size()));
        span<const std::byte> rest = *written;
        const auto same = other.next(rest);
        RELOCO_FUZZ_CHECK(same && same->has_value() && rest.empty());
        RELOCO_FUZZ_CHECK(taken(**same) == out.back());
      } else {
        RELOCO_FUZZ_CHECK(part.empty());
        break;
      }
    }
  }
  return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const std::size_t room = 1U + in.take_byte();
  const std::size_t piece = 1U + in.take_byte();
  const auto whole = all(in.bytes(), room, 4096);
  RELOCO_FUZZ_CHECK(whole == all(in.bytes(), room, piece));
  RELOCO_FUZZ_CHECK(whole == all(in.bytes(), room, 1));
  return 0;
}
