// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include <reloco/duration.hpp>
#include <reloco/expected.hpp>

#include <cstddef>

/** Runs @p r for @p d, and then what is ready. A busy machine may use up the time before the callbacks have led to one
 * another. */
template <typename Reactor>
[[nodiscard]] reloco::result<std::size_t> run_ready(const Reactor &r, reloco::duration d) noexcept {
  auto total = r.run_for(d);
  for (int pass = 0; total && pass < 1000; ++pass) {
    const auto n = r.poll();
    if (!n || *n == 0) {
      return n ? total : n;
    }
    *total += *n;
  }
  return total;
}
