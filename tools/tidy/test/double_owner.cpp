// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-double-owner
#include <memory>
#include <string>

void wraps_get() {
  auto a = std::make_unique<std::string>("x");
  std::unique_ptr<std::string> b(a.get()); // expect: reloco-double-owner
}

void resets_to_deref() {
  auto a = std::make_unique<std::string>("x");
  std::unique_ptr<std::string> b;
  b.reset(&*a); // expect: reloco-double-owner
}

void shares_get() {
  auto s = std::make_shared<std::string>("x");
  std::shared_ptr<std::string> t(s.get()); // expect: reloco-double-owner
}

void transfers_with_release() {
  auto a = std::make_unique<std::string>("x");
  std::unique_ptr<std::string> b(a.release());
  std::unique_ptr<std::string> c;
  c.reset(b.release());
}

void shares_by_copy() {
  auto s = std::make_shared<std::string>("x");
  std::shared_ptr<std::string> t = s;
  const std::string *view = t.get(); // a view, not an owner
  (void)view;
}
