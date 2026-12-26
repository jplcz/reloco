// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// websocket.hpp: frames from an untrusted peer, arriving in pieces of any size.
//
// Input: [mode] [number of sizes, n] n sizes, then the data. mode bit 0: a client reads; bits 1-2: the size of the
// storage; bit 3: the data is not frames but the text of one message, to be sent in fragments.
// Checked: the same messages and error however the stream is cut; text is UTF-8, control messages are short, and
// nothing is longer than the storage; a message sent in fragments, with pings between them, is read back.

#include "fuzz_common.hpp"

#include <reloco/websocket.hpp>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace ws = reloco::websocket;
using reloco::error;
using reloco::span;
using reloco::string_view;

string_view sv(const std::string &s) { return {s.data(), s.size()}; }
std::string str(span<const std::byte> b) {
  const string_view s = string_view::from_bytes(b);
  return std::string(s.begin(), s.end());
}

struct outcome {
  std::vector<std::pair<ws::message_kind, std::string>> messages;
  error e{};
  bool idle = false;
  bool closed = false;
  bool operator==(const outcome &o) const {
    return messages == o.messages && e == o.e && (e != error{} || (idle == o.idle && closed == o.closed));
  }
};

outcome run(ws::role self, std::size_t capacity, const std::string &stream, const std::vector<std::uint8_t> &cuts) {
  outcome out;
  std::vector<std::byte> storage(capacity);
  ws::message_reader reader(self, span<std::byte>(storage.data(), storage.size()));
  std::size_t cut = 0;
  for (std::size_t at = 0; at < stream.size();) {
    const std::size_t left = stream.size() - at;
    const std::size_t n = cuts.empty() ? left : std::min(left, std::size_t{cuts[cut++ % cuts.size()]} + 1);
    const auto part = reader.next(sv(stream).as_bytes().subspan(at, n));
    if (!part) {
      out.e = part.error();
      return out;
    }
    RELOCO_FUZZ_CHECK(part->consumed <= n);
    at += part->consumed;
    if (!part->message.has_value()) {
      RELOCO_FUZZ_CHECK(part->consumed == n);
      continue;
    }
    const ws::message &m = *part->message;
    const bool control = m.kind != ws::message_kind::text && m.kind != ws::message_kind::binary;
    RELOCO_FUZZ_CHECK(m.data.size() <= (control ? std::size_t{125} : capacity));
    RELOCO_FUZZ_CHECK(m.kind != ws::message_kind::text || m.text().is_valid_utf8());
    if (m.kind == ws::message_kind::close) {
      const auto info = ws::parse_close(m.data);
      RELOCO_FUZZ_CHECK_OK(info);
      if (!m.data.empty()) {
        RELOCO_FUZZ_CHECK(str(ws::close_data(info->code, info->reason).bytes()) == str(m.data));
      }
    }
    out.messages.emplace_back(m.kind, str(m.data));
  }
  out.idle = reader.idle();
  out.closed = reader.closed();
  return out;
}

std::string frame(ws::opcode op, std::string data, bool final, bool masked, std::uint8_t seed) {
  ws::frame_header h;
  h.op = op;
  h.final = final;
  h.length = data.size();
  if (masked) {
    const ws::mask_key key{std::byte{seed}, std::byte{1}, std::byte{0xFF}, static_cast<std::byte>(seed ^ 0x5AU)};
    h.mask = key;
    ws::apply_mask(span<char>(data.data(), data.size()).as_writable_bytes(), key);
  }
  return str(ws::frame_prefix(h).bytes()) + data;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 1U << 17U) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned mode = in.take_byte();
  std::vector<std::uint8_t> cuts(in.take_byte() % 16U);
  for (auto &c : cuts) {
    c = in.take_byte();
  }
  const std::string text = str(in.bytes());
  const ws::role self = (mode & 1U) != 0 ? ws::role::client : ws::role::server;
  if ((mode & 8U) == 0) {
    const std::size_t capacity = std::size_t{1} << (4U * (mode >> 1U & 3U));
    const outcome whole = run(self, capacity, text, {});
    RELOCO_FUZZ_CHECK(run(self, capacity, text, cuts) == whole);
    return 0;
  }
  const bool masked = self == ws::role::server;
  std::string stream;
  std::size_t pings = 0;
  std::size_t at = 0;
  do {
    const std::size_t piece = cuts.empty() ? text.size() : std::size_t{cuts[pings % cuts.size()]} * 300;
    const std::size_t n = pings > 40 ? text.size() - at : std::min(piece, text.size() - at);
    const ws::opcode op = pings == 0 ? ws::opcode::binary : ws::opcode::continuation;
    const bool last = at + n == text.size();
    stream += frame(op, text.substr(at, n), last, masked, static_cast<std::uint8_t>(n));
    stream += frame(ws::opcode::ping, text.substr(at, std::min<std::size_t>(n, 125)), true, masked, 7);
    at += n;
    ++pings;
    if (last) {
      break;
    }
  } while (true);
  const outcome back = run(self, text.size(), stream, cuts);
  RELOCO_FUZZ_CHECK(back.e == error{} && back.idle && back.messages.size() == pings + 1);
  RELOCO_FUZZ_CHECK(std::count(back.messages.begin(), back.messages.end(),
                               std::pair<ws::message_kind, std::string>(ws::message_kind::binary, text)) == 1);
  return 0;
}
