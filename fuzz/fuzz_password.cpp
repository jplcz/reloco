// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A stored password from anywhere is refused, or takes no more than the limits; needs_rehash agrees with it.

#include <reloco/array.hpp>
#include <reloco/password.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdlib>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const reloco::string_view stored(reinterpret_cast<const char *>(data), size);
  static reloco::array<std::byte, 16384> work;
  const reloco::password_limits limits{8192, 20};
  const auto ok = reloco::verify_password("password", stored, work.as_span(), limits);
  if (!ok && ok.error() == reloco::error::invalid_argument) {
    std::abort();
  }
  const auto s = reloco::detail::read_stored_password(stored);
  if (s) {
    const bool again = s->is_scrypt ? reloco::needs_rehash(stored, s->scrypt) : reloco::needs_rehash(stored, s->pbkdf2);
    if (again) {
      std::abort();
    }
  } else if (ok) {
    std::abort();
  }
  return 0;
}
