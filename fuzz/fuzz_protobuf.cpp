// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// protobuf.hpp: any bytes, read as a message with fields of every kind.
//
// Checked: only documented errors; what was read is written in exactly `proto_size` bytes, and that reads as the same
// again; it fails cleanly in a buffer that is too small.

#include "fuzz_common.hpp"

#include <reloco/protobuf.hpp>

#include <cstdint>
#include <vector>

namespace {

struct point {
  std::int32_t x{0};
  reloco::proto_sint<std::int64_t> y{};
};
RELOCO_PROTO_FIELDS(point, (1, x), (2, y))
struct leg {
  point to{};
  reloco::vector<point> through{};
};
RELOCO_PROTO_FIELDS(leg, (1, to), (3, through))
struct all_kinds {
  std::uint32_t a{0};
  std::int8_t b{0};
  bool c{false};
  reloco::proto_fixed<std::uint32_t> d{};
  reloco::proto_double e{};
  reloco::string f{};
  reloco::inline_string<5> g{};
  reloco::vector<std::byte> h{};
  leg i{};
  reloco::optional<point> j{};
  reloco::vector<std::uint64_t> k{};
  reloco::vector<reloco::proto_fixed<std::int64_t>> l{};
  reloco::vector<reloco::string> m{};
  reloco::string_view n{};
};
RELOCO_PROTO_FIELDS(all_kinds, (1, a), (2, b), (3, c), (4, d), (5, e), (6, f), (7, g), (8, h), (9, i), (10, j), (11, k),
                    (12, l), (13, m), (14, n))

std::vector<std::byte> written(const all_kinds &v) {
  std::vector<std::byte> out(reloco::proto_size(v));
  const auto n = reloco::write_proto(v, {out.data(), out.size()});
  RELOCO_FUZZ_CHECK_OK(n);
  RELOCO_FUZZ_CHECK(*n == out.size());
  if (!out.empty()) {
    RELOCO_FUZZ_CHECK(!reloco::write_proto(v, {out.data(), out.size() - 1U}));
  }
  return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > 2048) {
    return 0;
  }
  reloco_fuzz::input in(data, size);
  all_kinds v;
  if (const auto r = reloco::read_proto(in.bytes(), v, reloco::default_allocator()); !r) {
    RELOCO_FUZZ_CHECK(r.error() == reloco::error::bad_message || r.error() == reloco::error::out_of_bounds);
    return 0;
  }
  const auto first = written(v);
  all_kinds w;
  RELOCO_FUZZ_CHECK_OK(reloco::read_proto({first.data(), first.size()}, w, reloco::default_allocator()));
  RELOCO_FUZZ_CHECK(written(w) == first);
  return 0;
}
