// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// snmp.hpp: a datagram of anybody.
//
// Checked: whoever has no password sets nothing; an answer fits into its room and is a sequence of its size.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/snmp.hpp>

#include <cstdint>

namespace snmp = reloco::snmp;
using reloco::duration;
using reloco::span;
using snmp::oid;
using snmp::value;

namespace {
constexpr oid group = oid::of(1, 3, 6, 1, 2, 1, 1);
constexpr reloco::array<oid, 5> names{group / 1 / 0, group / 3 / 0, group / 4 / 0, group / 9 / 1 / 1,
                                      group / 9 / 1 / 2};
struct mib {
  [[nodiscard]] bool next(oid &name) const noexcept { return snmp::next_of(names.as_span(), name); }
  [[nodiscard]] value get(const oid &name) const noexcept {
    return name == names[0]   ? value::text("a pump")
           : name == names[1] ? value::counter64(~std::uint64_t{0})
           : name == names[2] ? value::object(names[3])
           : name == names[3] ? value::integer(-1)
           : name == names[4] ? value::gauge(1)
                              : value::missing();
  }
  snmp::status set(const oid &name, const value &v, bool commit) noexcept {
    for (const std::byte b : v.bytes) {
      seen += std::to_integer<unsigned>(b);
    }
    sets += commit ? 1 : 0;
    return name == names[2] ? snmp::status::good : snmp::status::not_writable;
  }
  unsigned seen{0};
  int sets{0};
};
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  static reloco::array<std::byte, 4096> request{};
  static reloco::array<std::byte, 1400> room{};
  reloco_fuzz::input in(data, size);
  const std::uint8_t how = in.take_byte();
  const auto bytes = in.bytes().first(in.size() < request.size() ? in.size() : request.size());
  request.as_span().first(bytes.size()).copy_from(bytes);
  const auto engine = snmp::engine_id_from_mac(9, {{2, 0, 0, 0, 0, 7}});
  const reloco::array<std::byte, 32> key{};
  const reloco::array<snmp::user, 2> users{{{"operator", key.as_span(), {}, true}, {"guest", {}, {}, false}}};
  snmp::options o;
  o.read_community = "public";
  o.write_community = (how & 1U) != 0 ? reloco::string_view() : reloco::string_view("private");
  o.engine_id = engine.as_span();
  o.boots = 3;
  o.users = users.as_span();
  snmp::agent agent(o);
  mib things;
  const std::size_t space = (how & 2U) != 0 ? 484 : room.size();
  const std::size_t n = agent.handle(request.as_span().first(bytes.size()), room.as_span().first(space), things,
                                     duration::from_secs(1000));
  RELOCO_FUZZ_CHECK(n <= space);
  RELOCO_FUZZ_CHECK((how & 1U) == 0 || things.sets == 0);
  if (n != 0) {
    snmp::detail::reader all(span<const std::byte>(room.as_span()).first(n));
    RELOCO_FUZZ_CHECK(all.next(0x30).has_value() && all.at_end());
  }
  return 0;
}
