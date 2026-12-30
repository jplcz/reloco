// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// uuid.hpp, trace_context.hpp, net/ip_network.hpp, packed_header.hpp and bit_stream.hpp.
//
// Input: one byte that picks which, then the text or the bytes.
// Checked: what was parsed is the same when it is written and parsed again; networks contain their parts and follow
// one another; a header that is written fits, and has its entry; readers never go backwards or past the end.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/bit_stream.hpp>
#include <reloco/net/ip_network.hpp>
#include <reloco/packed_header.hpp>
#include <reloco/trace_context.hpp>
#include <reloco/uuid.hpp>

namespace {

using reloco::string_view;

void uuids(string_view text) {
  const auto id = reloco::uuid::parse(text);
  if (!id) {
    return;
  }
  const auto chars = id->to_chars();
  const auto again = reloco::uuid::parse(string_view(chars.data(), chars.size()));
  RELOCO_FUZZ_CHECK_OK(again);
  RELOCO_FUZZ_CHECK(*again == *id && !(*again < *id));
  RELOCO_FUZZ_CHECK(reloco::uuid::from_guid_bytes(id->to_guid_bytes()) == *id);
}

template <typename Network> void network(string_view text) {
  const auto inside = Network::parse_around(text);
  const auto exact = Network::parse(text);
  RELOCO_FUZZ_CHECK(!exact || (inside && *inside == *exact));
  if (!inside) {
    return;
  }
  const auto written = inside->try_to_string();
  RELOCO_FUZZ_CHECK_OK(written);
  const auto again = Network::parse(written->view());
  RELOCO_FUZZ_CHECK_OK(again);
  RELOCO_FUZZ_CHECK(*again == *inside);
  RELOCO_FUZZ_CHECK(inside->contains(inside->address()) && inside->contains(inside->last()));
  const auto mask = Network::with_mask(inside->last(), inside->mask());
  RELOCO_FUZZ_CHECK_OK(mask);
  RELOCO_FUZZ_CHECK(*mask == *inside);
  if (const auto parent = inside->parent()) {
    RELOCO_FUZZ_CHECK(parent->contains(*inside) && !inside->contains(*parent));
    int parts = 0;
    for (const auto &part : parent->split(inside->prefix())) {
      RELOCO_FUZZ_CHECK(parent->contains(part) && parts < 2);
      ++parts;
    }
    RELOCO_FUZZ_CHECK(parts == 2);
  }
  if (const auto next = inside->next()) {
    RELOCO_FUZZ_CHECK(next->prefix() == inside->prefix() && !next->overlaps(*inside));
  }
}

void traces(string_view text) {
  const std::size_t end = text.find('\n');
  if (const auto context = reloco::trace_context::parse(text.substr(0, end))) {
    const auto written = context->to_text();
    const auto again = reloco::trace_context::parse(written.view());
    RELOCO_FUZZ_CHECK_OK(again);
    RELOCO_FUZZ_CHECK(*again == *context);
  }
  const string_view state = end == string_view::npos ? string_view() : text.substr(end + 1);
  reloco::array<char, 512> out{};
  const auto changed = reloco::set_trace_state(state, "mine", "1", out.as_span());
  RELOCO_FUZZ_CHECK_OK(changed);
  const auto mine = reloco::find_trace_state(*changed, "mine");
  RELOCO_FUZZ_CHECK(mine && *mine == "1" && changed->size() <= out.size());
  reloco::array<char, 512> second{};
  const auto twice = reloco::set_trace_state(*changed, "mine", "1", second.as_span());
  RELOCO_FUZZ_CHECK_OK(twice);
  RELOCO_FUZZ_CHECK(*twice == *changed);
}

void packed(string_view text) {
  reloco::packed_reader in(reloco::span<const char>(text.data(), text.size()));
  while (in.ok()) {
    const std::size_t at = in.size();
    const std::uint64_t number = in.get_varint();
    RELOCO_FUZZ_CHECK(in.size() <= text.size());
    if (!in.ok()) {
      return;
    }
    RELOCO_FUZZ_CHECK(in.size() > at);
    reloco::array<char, 10> room{};
    reloco::packed_writer out(room.as_span());
    out.put_varint(number);
    RELOCO_FUZZ_CHECK(out.ok() && out.size() <= in.size() - at);
    reloco::packed_reader again(room.as_span());
    RELOCO_FUZZ_CHECK(again.get_varint() == number && again.ok());
  }
}

template <reloco::bit_order Order> void bits(reloco::span<const std::byte> bytes) {
  reloco_fuzz::input widths(reinterpret_cast<const std::uint8_t *>(bytes.data()), bytes.size());
  reloco::bit_reader<Order> in(bytes);
  reloco::array<std::byte, 16> room{};
  reloco::bit_writer<Order> out(room.as_span());
  for (int i = 0; i < 64; ++i) {
    const unsigned width = widths.take_byte() % 66;
    const std::size_t left = in.bits_remaining();
    const auto seen = in.peek_bits(width);
    const auto value = in.read_bits(width);
    RELOCO_FUZZ_CHECK(seen.has_value() == value.has_value());
    if (!value) {
      RELOCO_FUZZ_CHECK(in.bits_remaining() == left && (width > left || width > 64));
      continue;
    }
    RELOCO_FUZZ_CHECK(*seen == *value && in.bits_remaining() == left - width);
    const std::size_t at = out.bit_position();
    if (out.write_bits(*value, width)) {
      reloco::bit_reader<Order> back(out.written());
      RELOCO_FUZZ_CHECK_OK(back.skip_bits(at));
      const auto same = back.read_bits(width);
      RELOCO_FUZZ_CHECK_OK(same);
      RELOCO_FUZZ_CHECK(*same == *value);
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  switch (in.take_byte() % 7) {
  case 0:
    uuids(in.text());
    break;
  case 1:
    network<reloco::net::ipv4_network>(in.text());
    break;
  case 2:
    network<reloco::net::ipv6_network>(in.text());
    break;
  case 3:
    traces(in.text());
    break;
  case 4:
    packed(in.text());
    break;
  case 5:
    bits<reloco::bit_order::msb_first>(in.bytes());
    break;
  default:
    bits<reloco::bit_order::lsb_first>(in.bytes());
    break;
  }
  return 0;
}
