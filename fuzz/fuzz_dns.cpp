// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// net/dns.hpp on untrusted messages and settings.
//
// Input: [what] [size of the name] name, message or text.
// Checked: a query is made of every name that is one; whatever the message, reading it ends, within its bounds, with a
// result that fits; settings from any text are usable.

#include "fuzz_common.hpp"

#include <reloco/net/dns.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace {

namespace dns = reloco::net::dns;
using reloco::error;
using reloco::span;
using reloco::string_view;
using reloco::net::socket_address;
using bytes = std::vector<std::byte>;
span<const std::byte> view(const bytes &v) { return {v.data(), v.size()}; }

void settings(string_view text, string_view name) {
  auto c = dns::resolver_config::parse(text);
  RELOCO_FUZZ_CHECK_OK(c);
  RELOCO_FUZZ_CHECK(!c->servers.empty() && c->attempts >= 1 && !c->timeout.is_zero() && c->dots <= 15);
  RELOCO_FUZZ_CHECK_OK(c->hosts.try_append(text));
  std::size_t found = 0;
  const auto keep = [&found](const socket_address &a) noexcept -> reloco::result<void> {
    found += a.port() == 80 ? 1U : 0U;
    return {};
  };
  const auto n = c->find_host(name, 80, keep);
  RELOCO_FUZZ_CHECK_OK(n);
  RELOCO_FUZZ_CHECK(*n == found);
  std::vector<char> room(dns::max_name + 1);
  std::size_t names = 0;
  while (!c->candidate(name, names, {room.data(), room.size()}).empty()) {
    ++names;
    RELOCO_FUZZ_CHECK(names <= text.size() + 1);
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 4096) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  const unsigned what = in.take_byte();
  const std::size_t name_size = in.take_byte();
  const string_view text = in.text();
  const string_view name = text.substr(0, std::min(name_size, text.size()));
  const string_view rest = text.substr(name.size());
  if (what % 4U == 0) {
    settings(rest, name);
    return 0;
  }
  bytes query(dns::max_query);
  const auto type = (what & 4U) != 0 ? dns::record_type::a : dns::record_type::aaaa;
  const auto n = dns::write_query({query.data(), query.size()}, static_cast<std::uint16_t>(what * 257U), name, type);
  if (!n) {
    RELOCO_FUZZ_CHECK(n.error() == error::invalid_argument);
    return 0;
  }
  query.resize(*n);
  const auto given = rest.as_bytes();
  bytes message(given.begin(), given.end());
  if (what % 4U >= 2) { // the head and the question of a real answer, and then the input
    bytes head = query;
    head[2] = std::byte{0x81};
    head[3] = std::byte{0x80};
    head[7] = static_cast<std::byte>(what >> 3U);
    message.insert(message.begin(), head.begin(), head.end());
  }
  std::size_t found = 0;
  const auto keep = [&](const socket_address &a) noexcept -> reloco::result<void> {
    RELOCO_FUZZ_CHECK(a.port() == 443 && a.is_ipv4() == (type == dns::record_type::a));
    ++found;
    return found < 50 ? reloco::result<void>() : reloco::unexpected(error::capacity_exceeded);
  };
  const auto r = dns::read_response(view(message), view(query), 443, keep);
  if (r) {
    RELOCO_FUZZ_CHECK(r->addresses == found && message.size() >= query.size());
    RELOCO_FUZZ_CHECK(r->status == dns::response_status::good || found == 0);
  } else {
    RELOCO_FUZZ_CHECK(r.error() == (found == 50 ? error::capacity_exceeded : error::bad_message));
  }
  return 0;
}
