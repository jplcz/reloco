// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Shared by the golden rule files. `sink` keeps a value observable so the optimiser cannot drop the read that
// completes a memory error.
#pragma once

#include <cstddef>

// RELOCO_UNSAFE("reason"): an unsafe block or function, spelled the way reloco's lifetime.hpp spells it.
#define RULES_UNSAFE(reason) [[clang::annotate("reloco_unsafe", reason)]]
// RELOCO_UNBOUND_RESULT: an unsafe function whose result borrows nothing (Rust's lifetime transmute).
#define RULES_UNBOUND_RESULT [[clang::annotate("reloco_unbound")]]

namespace rules {
inline volatile long sunk = 0;
inline void sink(long v) noexcept { sunk = sunk + v; }
// Zero, as the analyzer cannot see: inputs that only the running program knows.
inline std::size_t zero() noexcept { return sunk < 0 ? 1 : static_cast<std::size_t>(sunk) * 0; }
inline int zero_int() noexcept { return sunk < 0 ? 1 : 0; }
} // namespace rules
