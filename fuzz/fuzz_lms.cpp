// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// lms.hpp.
//
// Checked: any key and signature end in an answer; pieces give the same one as the whole; and what is changed in a good
// signature is refused.

#include "fuzz_common.hpp"

#include <reloco/array.hpp>
#include <reloco/lms.hpp>

#include <cstdint>

using reloco::span;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const reloco_fuzz::input in(data, size);
  const span<const std::byte> all = in.bytes();
  if (all.size() < 2) {
    return 0;
  }
  // The first byte splits the message, the second says how long that is; then the key by its type.
  const std::size_t split = std::to_integer<std::size_t>(all[0]);
  const std::size_t message_size = std::to_integer<std::size_t>(all[1]);
  span<const std::byte> rest = all.subspan(2);
  const span<const std::byte> message = rest.first(message_size < rest.size() ? message_size : rest.size());
  rest = rest.subspan(message.size());
  const std::size_t key_size = rest.size() >= 8 && std::to_integer<unsigned>(rest[7]) >= 10 ? 52 : 60;
  const span<const std::byte> key = rest.first(key_size < rest.size() ? key_size : rest.size());
  const span<const std::byte> signature = rest.subspan(key.size());
  const auto whole = reloco::lms_verify(key, message, signature);
  reloco::lms_verifier v(key, signature);
  const std::size_t at = split < message.size() ? split : message.size();
  const auto pieces = v.update(message.first(at)).update(message.subspan(at)).finish();
  RELOCO_FUZZ_CHECK(whole.has_value() == pieces.has_value());
  RELOCO_FUZZ_CHECK(whole.has_value() || whole.error() == pieces.error());
  if (whole && !message.empty()) {
    RELOCO_FUZZ_CHECK(!reloco::lms_verify(key, message.first(message.size() - 1), signature));
  }
  return 0;
}
