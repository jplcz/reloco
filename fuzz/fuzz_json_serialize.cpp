// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// json_serialize.hpp: untrusted JSON and CBOR read straight into RELOCO_JSON_FIELDS structs.
//
// Input: [type] [format] [allocation budget, 2 bytes LE] document. Types: `config` (heap strings, vectors, maps,
// optionals, an enum, bytes, a `json` member), `boot` (fixed capacity only, never allocates) and `sensor`
// (fixed_point; and a double when built with RELOCO_ENABLE_FLOAT). Format bit 0: JSON text or CBOR. The budget
// limits the allocations of the read (0xFFFF: no limit).
//
// Checked:
// - A failed read reports a JSON Pointer (empty, or starting with '/') no longer than data_path::capacity, and
//   leaves a value that can still be written out.
// - A successful read survives CBOR: written and read back, it encodes to the same bytes.
// - Its JSON text is a fixed point: read back and written again, the same text. Except where documented as lossy:
//   NaN and infinities are written as `null`; and without RELOCO_ENABLE_FLOAT a float held in a `json` member is
//   written as text only within 2^-70 <= |x| <= 2^64, and such text does not read back into a `json` value
//   (unsupported_operation both ways).
// - JSON text read through `json::parse` + `get_to` gives what read_json gives, except that a `fixed_point` read from
//   a fraction may be rounded twice, as a `json` value keeps fractions as `double`.
// - Everything the reads allocated is freed when the values are destroyed.

#include "fuzz_alloc.hpp"

#include <reloco/btree_map.hpp>
#include <reloco/fixed_point.hpp>
#include <reloco/flat_map.hpp>
#include <reloco/inline_string.hpp>
#include <reloco/inline_vector.hpp>
#include <reloco/json.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>
#include <vector>

namespace fz {

enum class level { debug, info, warn };
RELOCO_JSON_ENUM(level, debug, info, warn)

enum class mode : std::uint8_t { a = 1, b = 7 }; // no names: an integer

struct addr {
  reloco::inline_string<40> ip;
  std::uint8_t prefix = 0;
};
RELOCO_JSON_FIELDS(addr, ip, prefix)

struct config {
  reloco::string name;
  std::uint32_t mtu = 1500;
  std::int64_t offset = 0;
  reloco::optional<bool> up;
  level log = level::info;
  mode m = mode::a;
  reloco::vector<addr> addrs;
  reloco::array<std::uint16_t, 2> vlan{};
  reloco::vector<std::byte> mac;
  reloco::optional<reloco::string> note;
  reloco::flat_map<reloco::string, std::int32_t> counts;
  reloco::btree_map<reloco::string, reloco::vector<std::int16_t>> groups;
  reloco::vector<reloco::vector<std::uint8_t>> matrix;
  reloco::json extra;
};
RELOCO_JSON_FIELDS_WITH_DEFAULTS(config, name, mtu, offset, up, log, m, addrs, vlan, mac, note, counts, groups, matrix,
                                 extra)

struct console {
  reloco::inline_string<16> dev;
  std::uint32_t baud = 115200;
};
RELOCO_JSON_FIELDS(console, dev, baud)

struct boot {
  reloco::inline_string<32> root;
  reloco::inline_vector<console, 4> consoles;
  reloco::array<std::byte, 4> cookie{};
  std::uint64_t mem = 0;
  std::int8_t nice = 0;
  level log = level::warn;
  reloco::optional<reloco::inline_vector<std::uint16_t, 3>> ports;
};
RELOCO_JSON_FIELDS(boot, root, consoles, cookie, mem, nice, log, ports)

using q16 = reloco::fixed_point<std::int32_t, 16>;
using q21_11 = reloco::fixed_point<std::uint32_t, 11>;
using q32 = reloco::fixed_point<std::int64_t, 32>;

struct sensor {
  q16 gain;
  q21_11 load;
  reloco::optional<q32> offset;
  reloco::inline_vector<q16, 4> curve;
#if defined(RELOCO_ENABLE_FLOAT)
  double scale = 1.0;
  reloco::optional<float> trim;
#endif
};
#if defined(RELOCO_ENABLE_FLOAT)
RELOCO_JSON_FIELDS_WITH_DEFAULTS(sensor, gain, load, offset, curve, scale, trim)
#else
RELOCO_JSON_FIELDS_WITH_DEFAULTS(sensor, gain, load, offset, curve)
#endif

} // namespace fz

namespace {

using reloco_fuzz::alloc_state;
using reloco_fuzz::input;

reloco::allocator<reloco_fuzz::failing_allocator_tag> tracked_heap;

/** @brief CBOR output space: an input of n bytes never needs more than a few times n. */
reloco::array<std::byte, 1U << 18> cbor_buffer{};

/** @brief The CBOR encoding of @p v: how values are compared, since CBOR represents everything they can hold. */
template <typename T> std::vector<std::byte> cbor_of(const T &v) {
  const auto n = reloco::write_cbor(v, cbor_buffer.as_span(), tracked_heap.ref());
  RELOCO_FUZZ_CHECK_OK(n);
  const auto bytes = cbor_buffer.as_span().first(*n);
  return std::vector<std::byte>(bytes.begin(), bytes.end());
}

template <typename T> reloco::result<reloco::string> json_of(const T &v) {
  reloco::string out(tracked_heap.ref());
  if (auto r = reloco::write_json(v, out, -1, tracked_heap.ref()); !r) {
    return reloco::unexpected(r.error());
  }
  return out;
}

/** @brief Whether writing JSON text, or reading it back, may fail with @p e: without RELOCO_ENABLE_FLOAT, a `json`
 * member read from CBOR can hold a float that the integer-only formatter does not cover, and the float text it does
 * write is a number that only RELOCO_ENABLE_FLOAT parses into a `json` value (both documented). */
bool json_text_may_fail(reloco::error e) {
#if defined(RELOCO_ENABLE_FLOAT)
  static_cast<void>(e);
  return false;
#else
  return e == reloco::error::unsupported_operation;
#endif
}

/** @brief Whether JSON text holds all of @p v: NaN and infinities are written as `null` (documented), which does not
 * read back into a float member. */
template <typename T> bool json_text_is_exact(const T &) { return true; }
#if defined(RELOCO_ENABLE_FLOAT)
bool json_text_is_exact(const fz::sensor &v) {
  return std::isfinite(v.scale) && (!v.trim.has_value() || std::isfinite(*v.trim));
}
#endif

/** @brief Whether @p a is as close to @p b as a `json` value can keep it. */
template <typename Rep, unsigned F> bool near(reloco::fixed_point<Rep, F> a, reloco::fixed_point<Rep, F> b) {
  using wide = std::conditional_t<std::is_signed_v<Rep>, std::int64_t, std::uint64_t>;
  const auto x = static_cast<wide>(a.raw());
  const auto y = static_cast<wide>(b.raw());
  const std::uint64_t apart = x > y ? static_cast<std::uint64_t>(x) - static_cast<std::uint64_t>(y)
                                    : static_cast<std::uint64_t>(y) - static_cast<std::uint64_t>(x);
  const std::uint64_t size = y < 0 ? 0U - static_cast<std::uint64_t>(y) : static_cast<std::uint64_t>(y);
  return apart <= 1 + (size >> 53U);
}

/** @brief Whether reading @p direct from the text and @p via from the text's `json` value gave the same value. */
template <typename T> bool same_value(const T &direct, const T &via) { return cbor_of(via) == cbor_of(direct); }
/** @brief Whether the `json` value of a text that reads as @p v may not fit its type. */
template <typename T> bool may_leave_range(const T &) { return false; }
#if defined(RELOCO_ENABLE_FLOAT)
// Text reads into a `fixed_point` exactly, but a `json` value holds a fraction as a `double`, so that way it is
// rounded twice: to a neighbouring value, or past the largest one (documented).
bool same_value(const fz::sensor &direct, const fz::sensor &via) {
  if (!near(via.gain, direct.gain) || !near(via.load, direct.load) ||
      via.offset.has_value() != direct.offset.has_value() ||
      (direct.offset.has_value() && !near(*via.offset, *direct.offset)) || via.curve.size() != direct.curve.size()) {
    return false;
  }
  for (std::size_t i = 0; i < direct.curve.size(); ++i) {
    if (!near(via.curve[i], direct.curve[i])) {
      return false;
    }
  }
  const auto same_bits = [](auto a, auto b) { return std::memcmp(&a, &b, sizeof a) == 0; };
  return same_bits(via.scale, direct.scale) && via.trim.has_value() == direct.trim.has_value() &&
         (!direct.trim.has_value() || same_bits(*via.trim, *direct.trim));
}
template <typename Rep, unsigned F> bool at_limit(reloco::fixed_point<Rep, F> v) {
  return near(v, reloco::fixed_point<Rep, F>::from_raw(std::numeric_limits<Rep>::max())) ||
         near(v, reloco::fixed_point<Rep, F>::from_raw(std::numeric_limits<Rep>::min()));
}
bool may_leave_range(const fz::sensor &v) {
  bool at = at_limit(v.gain) || at_limit(v.load) || (v.offset.has_value() && at_limit(*v.offset));
  for (const fz::q16 &c : v.curve) {
    at = at || at_limit(c);
  }
  return at;
}
#endif

void check_path(const reloco::data_path &where) {
  const reloco::string_view p = where.view();
  RELOCO_FUZZ_CHECK(p.size() <= reloco::data_path::capacity);
  RELOCO_FUZZ_CHECK(p.empty() || p[0] == '/');
}

template <typename T> void run(bool cbor, long budget, reloco::span<const std::byte> doc) {

  const auto text = reloco::string_view(reinterpret_cast<const char *>(doc.data()), doc.size());

  T v;
  reloco::data_path where;
  alloc_state.budget = budget;
  const reloco::result<void> read = cbor ? reloco::read_cbor(doc, v, where, tracked_heap.ref())
                                         : reloco::read_json(text, v, where, tracked_heap.ref());
  alloc_state.budget = -1;

  if (!read) {
    check_path(where);
    static_cast<void>(cbor_of(v)); // still a valid value
    return;
  }

  // Through CBOR: the same encoding.
  const std::vector<std::byte> encoded = cbor_of(v);
  {
    T from_cbor;
    RELOCO_FUZZ_CHECK_OK(reloco::read_cbor(reloco::span<const std::byte>(encoded.data(), encoded.size()), from_cbor,
                                           tracked_heap.ref()));
    RELOCO_FUZZ_CHECK(cbor_of(from_cbor) == encoded);
  }

  // Through JSON text: the text is a fixed point.
  const auto first = json_of(v);
  if (!first) {
    RELOCO_FUZZ_CHECK(json_text_may_fail(first.error()));
  } else if (json_text_is_exact(v)) {
    T again;
    if (const auto back = reloco::read_json(first->view(), again, tracked_heap.ref()); !back) {
      RELOCO_FUZZ_CHECK(json_text_may_fail(back.error()));
    } else {
      const auto second = json_of(again);
      RELOCO_FUZZ_CHECK_OK(second);
      RELOCO_FUZZ_CHECK(second->view() == first->view());
    }
  }

  // The value path agrees with the streaming path.
  if (!cbor) {
    auto parsed = reloco::json::parse(text, tracked_heap.ref());
    if (parsed) {
      T via_value;
      if (parsed->get_to(via_value, tracked_heap.ref())) {
        RELOCO_FUZZ_CHECK(same_value(v, via_value));
      } else {
        RELOCO_FUZZ_CHECK(may_leave_range(v));
      }
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  alloc_state = {};
  const std::uint8_t type = in.take_byte() % 3U;
  const bool cbor = (in.take_byte() & 1U) != 0;
  const std::uint16_t limit = in.take_u16();
  const long budget = limit == 0xFFFF ? -1 : static_cast<long>(limit);
  const reloco::span<const std::byte> doc = in.bytes();
  switch (type) {
  case 0:
    run<fz::config>(cbor, budget, doc);
    break;
  case 1:
    run<fz::boot>(cbor, budget, doc);
    break;
  default:
    run<fz::sensor>(cbor, budget, doc);
    break;
  }
  RELOCO_FUZZ_CHECK(alloc_state.outstanding == 0);
  return 0;
}
