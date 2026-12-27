// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <reloco/array.hpp>
#include <reloco/span.hpp>

int main() {
  reloco::array<int, 3> values{{1, 2, 3}};
  const reloco::span<int> view = values.as_span();
  return view.size() == 3 && view.front() == 1 ? 0 : 1;
}
