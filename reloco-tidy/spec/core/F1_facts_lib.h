// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stand-in third-party header for F1_facts.cpp: reloco-tidy does not check it (a system header), so what its
// functions do is what F1_facts.rfacts says, or what their bodies show.
#pragma once
// As a third-party library is included (-isystem): code reloco-tidy does not check, whose declarations carry no hints.
#pragma GCC system_header

#include <functional>
#include <optional>

namespace f1_lib {

// Declared only: its body is in a library the analysis does not see. F1_facts.rfacts states it keeps `v`.
void retain(const int &v);

// A visible body, with no entry: it keeps `v` in a static.
inline std::optional<std::reference_wrapper<const int>> last;
inline void remember(const int &v) { last = std::cref(v); }
// Through another function that does.
inline void remember_twice(const int &v) {
  remember(v);
  remember(v);
}
// Its address only: a raw pointer, which keeps a borrow that must not dangle.
inline const int *last_address = nullptr;
inline void note_address(const int &v) { last_address = &v; }
// Reads it and keeps nothing.
inline int peek(const int &v) { return v; }

} // namespace f1_lib
