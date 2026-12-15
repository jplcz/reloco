// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// base64.hpp, hex.hpp and utf.hpp on untrusted input.
//
// Input: [mode] payload.
//   mode % 4 == 0: base64 (variant from bits 2..3). Decoding is strict, so a string that decodes must be the one
//     encoding of its bytes: encoding them again gives it back. Encoding the payload and decoding it gives the
//     payload back. Too-small buffers fail with capacity_exceeded and leave the buffer untouched.
//   mode % 4 == 1: hex, with the same checks (letters compared without case, as both are accepted).
//   mode % 4 == 2: the payload as UTF-8, transcoded to UTF-16 and back, strict and with replacement.
//   mode % 4 == 3: the payload as UTF-16 code units, transcoded to UTF-8 and back, strict and with replacement.

#include "fuzz_common.hpp"

#include <reloco/base64.hpp>
#include <reloco/hex.hpp>
#include <reloco/utf.hpp>

#include <cctype>
#include <string>

namespace {

using reloco::error;
using reloco_fuzz::input;

constexpr std::byte sentinel{0xA5};

bool untouched(const std::vector<std::byte> &b) {
  for (const std::byte x : b) {
    if (x != sentinel) {
      return false;
    }
  }
  return true;
}

void fuzz_base64(reloco::base64_variant v, reloco::span<const std::byte> bytes, reloco::string_view text) {
  // Decode the payload as text.
  std::vector<std::byte> decoded(reloco::base64_decoded_max_size(text.size()), sentinel);
  const auto n = reloco::base64_decode(text, reloco::span<std::byte>(decoded.data(), decoded.size()), v);
  if (n) {
    RELOCO_FUZZ_CHECK(*n <= decoded.size());
    std::string again(reloco::base64_encoded_size(*n, v), '\0');
    const auto m = reloco::base64_encode(reloco::span<const std::byte>(decoded.data(), *n),
                                         reloco::span<char>(again.data(), again.size()), v);
    RELOCO_FUZZ_CHECK(m.has_value() && *m == again.size());
    RELOCO_FUZZ_CHECK(again.size() == text.size() && reloco_fuzz::same(again.data(), text.data(), text.size()));
    if (*n > 0) {
      std::vector<std::byte> short_out(*n - 1, sentinel);
      const auto k = reloco::base64_decode(text, reloco::span<std::byte>(short_out.data(), short_out.size()), v);
      RELOCO_FUZZ_CHECK(!k.has_value() && k.error() == error::capacity_exceeded);
      RELOCO_FUZZ_CHECK(untouched(short_out));
    }
  } else {
    RELOCO_FUZZ_CHECK(n.error() == error::invalid_argument);
    RELOCO_FUZZ_CHECK(untouched(decoded));
  }

  // Encode the payload as bytes.
  std::string encoded(reloco::base64_encoded_size(bytes.size(), v), '\0');
  const auto e = reloco::base64_encode(bytes, reloco::span<char>(encoded.data(), encoded.size()), v);
  RELOCO_FUZZ_CHECK(e.has_value() && *e == encoded.size());
  std::vector<std::byte> back(reloco::base64_decoded_max_size(encoded.size()));
  const auto d = reloco::base64_decode(reloco::string_view(encoded.data(), encoded.size()),
                                       reloco::span<std::byte>(back.data(), back.size()), v);
  RELOCO_FUZZ_CHECK(d.has_value() && *d == bytes.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(back.data(), bytes.data(), bytes.size()));
  if (!encoded.empty()) {
    std::string short_text(encoded.size() - 1, '\0');
    const auto k = reloco::base64_encode(bytes, reloco::span<char>(short_text.data(), short_text.size()), v);
    RELOCO_FUZZ_CHECK(!k.has_value() && k.error() == error::capacity_exceeded);
  }
}

bool same_ignoring_case(reloco::string_view a, const std::string &b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < b.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

void fuzz_hex(reloco::hex_case letters, reloco::span<const std::byte> bytes, reloco::string_view text) {
  std::vector<std::byte> decoded(reloco::hex_decoded_size(text.size()), sentinel);
  const auto n = reloco::hex_decode(text, reloco::span<std::byte>(decoded.data(), decoded.size()));
  if (n) {
    RELOCO_FUZZ_CHECK(*n == decoded.size());
    std::string again(reloco::hex_encoded_size(*n), '\0');
    const auto m = reloco::hex_encode(reloco::span<const std::byte>(decoded.data(), *n),
                                      reloco::span<char>(again.data(), again.size()), letters);
    RELOCO_FUZZ_CHECK(m.has_value() && *m == again.size());
    RELOCO_FUZZ_CHECK(same_ignoring_case(text, again));
    if (*n > 0) {
      std::vector<std::byte> short_out(*n - 1, sentinel);
      const auto k = reloco::hex_decode(text, reloco::span<std::byte>(short_out.data(), short_out.size()));
      RELOCO_FUZZ_CHECK(!k.has_value() && k.error() == error::capacity_exceeded);
      RELOCO_FUZZ_CHECK(untouched(short_out));
    }
  } else {
    RELOCO_FUZZ_CHECK(n.error() == error::invalid_argument);
    RELOCO_FUZZ_CHECK(untouched(decoded));
  }

  std::string encoded(reloco::hex_encoded_size(bytes.size()), '\0');
  const auto e = reloco::hex_encode(bytes, reloco::span<char>(encoded.data(), encoded.size()), letters);
  RELOCO_FUZZ_CHECK(e.has_value() && *e == encoded.size());
  std::vector<std::byte> back(bytes.size());
  const auto d = reloco::hex_decode(reloco::string_view(encoded.data(), encoded.size()),
                                    reloco::span<std::byte>(back.data(), back.size()));
  RELOCO_FUZZ_CHECK(d.has_value() && *d == bytes.size());
  RELOCO_FUZZ_CHECK(reloco_fuzz::same(back.data(), bytes.data(), bytes.size()));
}

void fuzz_utf8(reloco::string_view text) {
  // Walking the text: every step consumes at least one unit and stays in bounds.
  bool valid = true;
  for (std::size_t i = 0; i < text.size();) {
    const reloco::utf_decoded d = reloco::decode_utf8(text, i);
    RELOCO_FUZZ_CHECK(d.length >= 1 && d.length <= text.size() - i);
    RELOCO_FUZZ_CHECK(!d.valid || reloco::is_unicode_scalar(d.code_point));
    if (d.valid) {
      // A valid sequence is the one encoding of its code point.
      const reloco::utf8_encoded e = reloco::encode_utf8(d.code_point);
      RELOCO_FUZZ_CHECK(e.length == d.length);
      for (std::size_t k = 0; k < d.length; ++k) {
        RELOCO_FUZZ_CHECK(e.units[k] == text[i + k]);
      }
    }
    valid = valid && d.valid;
    i += d.length;
  }

  for (const auto mode : {reloco::utf_errors::strict, reloco::utf_errors::replace}) {
    const auto len = reloco::utf8_to_utf16_length(text, mode);
    RELOCO_FUZZ_CHECK(len.has_value() == (valid || mode == reloco::utf_errors::replace));
    if (!len) {
      RELOCO_FUZZ_CHECK(len.error() == error::invalid_argument);
      continue;
    }
    std::vector<char16_t> wide(*len);
    const auto n = reloco::utf8_to_utf16(text, reloco::span<char16_t>(wide.data(), wide.size()), mode);
    RELOCO_FUZZ_CHECK(n.has_value() && *n == wide.size());
    if (!wide.empty()) {
      std::vector<char16_t> short_out(wide.size() - 1);
      const auto k = reloco::utf8_to_utf16(text, reloco::span<char16_t>(short_out.data(), short_out.size()), mode);
      RELOCO_FUZZ_CHECK(!k.has_value() && k.error() == error::out_of_bounds);
    }
    // The output is always valid UTF-16, and transcodes back to the input when the input was valid.
    const reloco::span<const char16_t> units(wide.data(), wide.size());
    RELOCO_FUZZ_CHECK(reloco::is_valid_utf16(units));
    const auto back_len = reloco::utf16_to_utf8_length(units);
    RELOCO_FUZZ_CHECK(back_len.has_value());
    std::string back(*back_len, '\0');
    const auto m = reloco::utf16_to_utf8(units, reloco::span<char>(back.data(), back.size()));
    RELOCO_FUZZ_CHECK(m.has_value() && *m == back.size());
    if (valid) {
      RELOCO_FUZZ_CHECK(back.size() == text.size() && reloco_fuzz::same(back.data(), text.data(), text.size()));
    }
  }
}

void fuzz_utf16(reloco::span<const std::byte> bytes) {
  std::vector<char16_t> units(bytes.size() / 2);
  for (std::size_t i = 0; i < units.size(); ++i) {
    units[i] =
        static_cast<char16_t>(static_cast<unsigned>(bytes[2 * i]) | static_cast<unsigned>(bytes[2 * i + 1]) << 8U);
  }
  const reloco::span<const char16_t> text(units.data(), units.size());
  const bool valid = reloco::is_valid_utf16(text);

  for (const auto mode : {reloco::utf_errors::strict, reloco::utf_errors::replace}) {
    const auto len = reloco::utf16_to_utf8_length(text, mode);
    RELOCO_FUZZ_CHECK(len.has_value() == (valid || mode == reloco::utf_errors::replace));
    if (!len) {
      continue;
    }
    std::string narrow(*len, '\0');
    const auto n = reloco::utf16_to_utf8(text, reloco::span<char>(narrow.data(), narrow.size()), mode);
    RELOCO_FUZZ_CHECK(n.has_value() && *n == narrow.size());
    if (!narrow.empty()) {
      std::string short_out(narrow.size() - 1, '\0');
      const auto k = reloco::utf16_to_utf8(text, reloco::span<char>(short_out.data(), short_out.size()), mode);
      RELOCO_FUZZ_CHECK(!k.has_value() && k.error() == error::out_of_bounds);
    }
    const reloco::string_view utf8(narrow.data(), narrow.size());
    const auto back_len = reloco::utf8_to_utf16_length(utf8);
    RELOCO_FUZZ_CHECK(back_len.has_value());
    std::vector<char16_t> back(*back_len);
    const auto m = reloco::utf8_to_utf16(utf8, reloco::span<char16_t>(back.data(), back.size()));
    RELOCO_FUZZ_CHECK(m.has_value() && *m == back.size());
    if (valid) {
      RELOCO_FUZZ_CHECK(back.size() == units.size() &&
                        reloco_fuzz::same(back.data(), units.data(), units.size() * sizeof(char16_t)));
    }
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  input in(data, size);
  const std::uint8_t mode = in.take_byte();
  switch (mode % 4U) {
  case 0:
    fuzz_base64(static_cast<reloco::base64_variant>((mode >> 2U) & 3U), in.bytes(), in.text());
    break;
  case 1:
    fuzz_hex((mode & 4U) != 0 ? reloco::hex_case::upper : reloco::hex_case::lower, in.bytes(), in.text());
    break;
  case 2:
    fuzz_utf8(in.text());
    break;
  default:
    fuzz_utf16(in.bytes());
    break;
  }
  return 0;
}
