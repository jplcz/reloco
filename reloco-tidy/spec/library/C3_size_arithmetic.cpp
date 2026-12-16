// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C3: arithmetic that produces a size, an index or an allocation length may not silently overflow, wrap or
// narrow.
//
// Rust:      overflow panics in debug builds; wrapping and truncation are spelled (wrapping_mul, `as`, try_from).
// Prevents:  an allocation smaller than the writes that follow it.
// Derived:   value ranges along the flow from the inputs to the size.

#include "rules.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

using rules::sink;

// case: bad truncated_length run
void bad_truncated_length() {
  const std::size_t count = 70000 + rules::zero();
  const auto len = static_cast<std::uint16_t>(count); // expect: reloco-narrowing-flow
  std::vector<char> buf(len);
  char *p = buf.data();
  for (std::size_t i = 0; i < count; ++i)
    p[i] = 'x';
}

// case: good checked_length run
void good_checked_length() {
  const std::size_t count = 70000 + rules::zero();
  if (count > UINT16_MAX)
    return;
  const auto len = static_cast<std::uint16_t>(count);
  std::vector<char> buf(len);
  sink(buf.empty() ? 0 : 1);
}

// case: bad wrapped_product run
void bad_wrapped_product() {
  const std::uint32_t n = rules::zero_int() == 0 ? 0x10001u : 1u;
  const std::uint32_t bytes = n * 0x10000u; // expect: reloco-narrowing-flow|reloco-safe-math
  std::vector<char> buf(bytes);
  char *p = buf.data();
  for (std::uint32_t i = 0; i < n; ++i)
    p[i] = 'x';
}
