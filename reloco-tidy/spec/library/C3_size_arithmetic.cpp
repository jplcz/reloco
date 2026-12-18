// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule C3: a size, an index or an allocation length computed wrongly (wrapped, truncated) cannot reach memory it does
// not own: the accesses that use it check their bounds (C2), so the wrong size fails there. Signed overflow and the
// other arithmetic UB trap at run time (the trap flags reloco builds with), not in this checker.
//
// Rust:      `as` truncates silently and release builds wrap; memory safety comes from checked indexing.
// Prevents:  an allocation smaller than the writes that follow it.
// Derived:   the unchecked accesses (C2) that would let a wrong size through.

#include "rules.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

using rules::sink;

// case: bad truncated_length run
void bad_truncated_length() {
  const std::size_t count = 70000 + rules::zero();
  const auto len = static_cast<std::uint16_t>(count); // truncates: the buffer is smaller than count
  std::vector<char> buf(len);
  char *p = buf.data();
  for (std::size_t i = 0; i < count; ++i)
    p[i] = 'x'; // expect: reloco-unsafe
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
  const std::uint32_t bytes = n * 0x10000u; // wraps to 0x10000: the buffer is smaller than n * 0x10000
  std::vector<char> buf(bytes);
  char *p = buf.data();
  for (std::uint32_t i = 0; i < n; ++i)
    p[i] = 'x'; // expect: reloco-unsafe
}
