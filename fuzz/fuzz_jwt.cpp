// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// jwt.hpp and jwk.hpp.
//
// Input: a token, a line break, claims, a line break, a set of keys.
// Checked: claims that were read can be written, and then read the same; a token made of them is taken with its key,
// and with no other.

#include "fuzz_common.hpp"

#include <reloco/jwk.hpp>
#include <reloco/jwt.hpp>

#include <vector>

using reloco::jwt;
using reloco::jwt_claims;
using reloco::span;
using reloco::string_view;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  reloco_fuzz::input in(data, size);
  string_view rest = in.text();
  const auto line = [&rest]() {
    const std::size_t end = rest.find('\n');
    const string_view out = rest.substr(0, end);
    rest = end == string_view::npos ? string_view() : rest.substr(end + 1);
    return out;
  };
  const string_view text = line();
  const string_view json = line();
  std::vector<char> room(size + 1);
  const span<char> all(room.data(), room.size());
  const auto token = jwt::parse(text, all);
  RELOCO_FUZZ_CHECK(token || token.error() != reloco::error::capacity_exceeded);
  const reloco::array<std::byte, 32> secret{};
  const reloco::jwt_secret key(secret.as_span());
  if (token) {
    (void)reloco::jwt_verify(*token, key);
  }
  std::vector<char> keys(size + 98);
  const auto found =
      reloco::find_jwk(rest, token ? token->key_id() : string_view(), span<char>(keys.data(), keys.size()));
  RELOCO_FUZZ_CHECK(found || found.error() != reloco::error::capacity_exceeded);

  std::vector<char> names(size + 1);
  const auto claims = jwt_claims::parse(json, span<char>(names.data(), names.size()));
  if (!claims) {
    RELOCO_FUZZ_CHECK(claims.error() != reloco::error::capacity_exceeded);
    return 0;
  }
  jwt_claims mine = *claims;
  mine.more = {};
  std::vector<char> out(size * 6 + 200);
  const auto written = reloco::write_jwt_claims(mine, span<char>(out.data(), out.size()));
  RELOCO_FUZZ_CHECK(written.has_value());
  std::vector<char> made(out.size() * 2 + 200);
  const auto sent = reloco::jwt_sign(key, *written, span<char>(made.data(), made.size()));
  RELOCO_FUZZ_CHECK(sent.has_value());
  std::vector<char> memory(sent->size());
  const auto back = jwt::parse(*sent, span<char>(memory.data(), memory.size()));
  RELOCO_FUZZ_CHECK(back.has_value());
  const auto payload = reloco::jwt_verify(*back, key);
  RELOCO_FUZZ_CHECK(payload && *payload == *written);
  const reloco::array<std::byte, 32> other{std::byte{1}};
  RELOCO_FUZZ_CHECK(!reloco::jwt_verify(*back, reloco::jwt_secret(other.as_span())));
  std::vector<char> more(written->size());
  const auto again = jwt_claims::parse(*payload, span<char>(more.data(), more.size()));
  RELOCO_FUZZ_CHECK(again && again->issuer == claims->issuer && again->subject == claims->subject &&
                    again->audience == claims->audience && again->audiences == claims->audiences &&
                    again->id == claims->id && again->expires == claims->expires &&
                    again->not_before == claims->not_before && again->issued == claims->issued);
  return 0;
}
