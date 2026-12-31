// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// dbus.hpp: what is read can be written again, and that is read as the same; a client
// takes the bytes in any pieces.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/dbus.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace {

namespace dbus = reloco::dbus;
using reloco::span;
using reloco::string_view;

template <typename T> bool write(dbus::message_writer &to, const reloco::result<T> &value) {
  if (value) {
    to.add(*value);
  }
  return value.has_value();
}

/** @brief Writes the values of @p from; whether they are not too deep for that. */
bool copy(dbus::reader &from, dbus::message_writer &to, std::size_t depth) {
  if (depth > dbus::max_depth) {
    return false;
  }
  while (!from.at_end()) {
    bool ok = true;
    switch (const char type = from.type(); type) {
    case 'y':
      ok = write(to, from.number<std::uint8_t>());
      break;
    case 'b':
      ok = write(to, from.boolean());
      break;
    case 'n':
      ok = write(to, from.number<std::int16_t>());
      break;
    case 'q':
      ok = write(to, from.number<std::uint16_t>());
      break;
    case 'i':
      ok = write(to, from.number<std::int32_t>());
      break;
    case 'u':
    case 'h':
      ok = write(to, from.number<std::uint32_t>());
      break;
    case 'x':
      ok = write(to, from.number<std::int64_t>());
      break;
    case 't':
    case 'd':
      ok = write(to, from.number<std::uint64_t>());
      break;
    case 's':
    case 'o':
    case 'g':
      ok = write(to, from.text());
      break;
    case 'v': {
      auto inner = from.variant();
      RELOCO_FUZZ_CHECK(inner);
      to.open_variant(inner->signature());
      if (!copy(*inner, to, depth + 1)) {
        return false;
      }
      to.close();
      break;
    }
    default: {
      auto inner = type == 'a' ? from.list() : from.structure();
      RELOCO_FUZZ_CHECK(inner);
      to.open();
      if (!copy(*inner, to, depth + 1)) {
        return false;
      }
      to.close();
    }
    }
    RELOCO_FUZZ_CHECK(ok);
  }
  return true;
}

dbus::head head_of(const dbus::message &m) {
  dbus::head h;
  h.type = m.type;
  h.flags = m.flags;
  h.destination = m.destination;
  h.path = m.path;
  h.interface_name = m.interface_name;
  h.member = m.member;
  h.signature = m.body().signature();
  h.error_name = m.error_name;
  h.reply_serial = m.reply_serial;
  return h;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  static reloco::array<std::byte, 8192> one{};
  static reloco::array<std::byte, 8192> two{};
  reloco_fuzz::input in(data, size);
  const std::size_t piece = in.take_byte() + std::size_t{1};
  span<const std::byte> bytes = in.bytes();
  if (const auto m = dbus::read_message(bytes); m && m->type <= dbus::message_type::signal) {
    dbus::message_writer w(one.as_span(), head_of(*m), m->serial);
    dbus::reader values = m->body();
    if (copy(values, w, 0) && bytes.size() < 1000) {
      const auto again = w.finish();
      RELOCO_FUZZ_CHECK(again);
      const auto n = dbus::read_message(*again);
      RELOCO_FUZZ_CHECK(n);
      dbus::message_writer v(two.as_span(), head_of(*n), n->serial);
      dbus::reader same = n->body();
      RELOCO_FUZZ_CHECK(copy(same, v, 0));
      const auto last = v.finish();
      RELOCO_FUZZ_CHECK(last && string_view::from_bytes(*last) == string_view::from_bytes(*again));
    }
  }

  dbus::client c(one.as_span().first(600), two.as_span().first(600));
  RELOCO_FUZZ_CHECK(c.start());
  c.sent(c.output().size());
  while (!bytes.empty()) {
    const span<std::byte> room = c.receive_room();
    RELOCO_FUZZ_CHECK(!room.empty());
    const std::size_t n = std::min(std::min(piece, bytes.size()), room.size());
    room.first(n).copy_from(bytes.first(n));
    c.received(n);
    bytes = bytes.subspan(n);
    for (;;) {
      const auto m = c.next();
      if (!m) {
        return 0;
      }
      if (!m->has_value()) {
        break;
      }
      (void)c.refuse(**m);
      c.sent(c.output().size());
    }
  }
  return 0;
}
