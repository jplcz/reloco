// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Must NOT link: built with RELOCO_SSO_STRING_CAPACITY=23 against a core
// library built with the default 15, so detail/abi_check.hpp's marker
// reloco_abi_sso_string_capacity_23 is missing. CMake's
// jplcz_reloco_abi_mismatch_fails_to_link test builds this target and expects
// that symbol in the linker error.

#include <reloco/sso_string.hpp>

int main() {
  auto s = reloco::sso_string::try_create("mismatch");
  return s.has_value() ? 0 : 1;
}
