// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// cddl.hpp: a specification and CBOR from the input, with a zero byte between them. Both ways to ask have the same
// answer, `any` allows all that is CBOR at all, and where something is wrong there is something.

#include "fuzz_common.hpp"

#include <reloco/cddl.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string text(data, data + size);
  const std::size_t middle = text.find('\0');
  if (middle == std::string::npos) {
    return 0;
  }
  std::vector<std::byte> cbor;
  for (std::size_t i = middle + 1; i < text.size(); ++i) {
    cbor.push_back(static_cast<std::byte>(text[i]));
  }
  std::size_t line = 0;
  const auto spec =
      reloco::cddl::compile(reloco::string_view(text).substr(0, middle), {}, reloco::default_allocator(), line);
  if (!spec) {
    return 0;
  }
  reloco::cddl_limits limits;
  limits.max_steps = 100000;
  const auto good = spec->accepts(cbor, reloco::default_allocator(), limits);
  const auto verdict = spec->check(cbor, reloco::default_allocator(), limits);
  RELOCO_FUZZ_CHECK(good.has_value() == verdict.has_value() && (!good || *good == verdict->valid));
  const auto any = reloco::cddl::compile("any = #");
  RELOCO_FUZZ_CHECK(any.has_value());
  const auto is_cbor = any->accepts(cbor);
  if (good) {
    RELOCO_FUZZ_CHECK(is_cbor && *is_cbor);
    RELOCO_FUZZ_CHECK(*good || (verdict->offset < cbor.size() && verdict->line != 0));
  } else if (!is_cbor) {
    RELOCO_FUZZ_CHECK(good.error() == reloco::error::bad_message || good.error() == reloco::error::capacity_exceeded);
  }
  return 0;
}
