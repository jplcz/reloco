// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// contradict.rfacts against inline.h, whose bodies are visible: an entry laxer than its body is reported, a
// stricter one is not.
#include "../dump/lib/inline.h"

int main() { return 0; }
