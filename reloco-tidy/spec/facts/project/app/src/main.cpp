// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// The facts file is named relative to the nearest .clang-tidy above this file (project/app/.clang-tidy).
#include <cstdlib>

int main() { return std::abs(-1) - 1; }
