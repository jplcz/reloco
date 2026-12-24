// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Which entry of the built-in std.rfacts applies to typical uses of the standard library (RELOCO_TIDY_TRACE_FACTS).
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <sstream>
#include <string_view>
#include <vector>

int use(std::vector<int> &v, std::map<int, int> &m, std::string_view sv, std::ostringstream &os, int *p, void *raw) {
  int x = 0;
  int *ax = std::addressof(x);
  const int &big = std::max(x, v.front());
  std::vector<int> out(3);
  std::copy(v.begin(), v.end(), out.begin());
  auto found = std::find(v.begin(), v.end(), 1);
  m[1] = 2;
  const int first = (*m.begin()).second;
  sv.remove_prefix(1);
  static_cast<std::ostream &>(os).rdbuf(nullptr);
  std::default_delete<int>{}(p);
  std::allocator<int> a;
  a.deallocate(a.allocate(1), 1);
  std::free(raw);
  std::fclose(nullptr);
  return *ax + big + first + static_cast<int>(found - v.begin()) + static_cast<int>(sv.size());
}
