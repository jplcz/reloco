// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A header-only library: the draft states what the visible bodies do (a kept parameter's lifetime, the parameters
// a result borrows), so it passes check as drafted.
// dump: --namespace ink --all
#include <inline.h>

int main() { return 0; }
