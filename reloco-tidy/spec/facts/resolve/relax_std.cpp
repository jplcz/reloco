// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// relax_std.rfacts refines std.rfacts: stricter is allowed, declaring safe what std.rfacts declares unsafe is not.
#include <string>
#include <vector>

int use(std::vector<int> &v, const std::string &s) { return v[0] + static_cast<int>(s.c_str()[0]); }
