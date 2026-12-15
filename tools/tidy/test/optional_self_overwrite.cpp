// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-aliased-arguments
#include <reloco/optional.hpp>

struct item {
  int a = 0;
  int b = 0;
  item(int x, int y) noexcept : a(x), b(y) {}
  item(const item &) noexcept = default;
};

// emplace/insert/replace destroy (or move out) the held value before reading the argument.
void bad_emplace(reloco::optional<item> &o) noexcept {
  o.emplace(*o);  // expect: reloco-aliased-arguments
}
void bad_emplace_member(reloco::optional<item> &o) noexcept {
  o.emplace(o->a, 1);  // expect: reloco-aliased-arguments
}
void bad_insert(reloco::optional<item> &o) noexcept {
  o.insert(o.value());  // expect: reloco-aliased-arguments
}
void bad_replace(reloco::optional<item> &o) noexcept {
  (void)o.replace(*o);  // expect: reloco-aliased-arguments
}

void ok_other(reloco::optional<item> &o, const reloco::optional<item> &p) noexcept {
  o.emplace(*p);
  (void)o.replace(p.value());
}
void ok_copy_first(reloco::optional<item> &o) noexcept {
  const item copy(*o);
  o.emplace(copy);
}
