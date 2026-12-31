// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file pem.hpp
 * @brief PEM (RFC 7468): certificates, requests and keys as text between two lines, without allocating.
 *
 * @code
 * reloco::pem_reader file(text);                            // of any number of blocks, with other text between them
 * while (auto block = file.next()) {                        // result<optional<pem_block>>
 *   if (!block->has_value()) break;
 *   if ((*block)->label == "CERTIFICATE") { auto der = (*block)->decode(room); ... }   // result<span>
 * }
 *
 * auto n = reloco::pem_write("CERTIFICATE REQUEST", der, out);   // result: characters; pem_size says how many
 * @endcode
 *
 * Keys that are encrypted in the old way, with lines such as `Proc-Type:`, do not decode.
 */

#include "array.hpp"
#include "base64.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>

namespace reloco {

/** @brief One block: what it is, and its Base64 with the ends of lines. */
struct RELOCO_POINTER pem_block {
  string_view label{};
  string_view body{};

  /** @brief How many bytes `decode` may need. */
  [[nodiscard]] constexpr std::size_t max_size() const noexcept { return base64_decoded_max_size(body.size()); }
  /** @brief The bytes, at the start of @p room. `invalid_argument` if the text is not good Base64, and
   * `capacity_exceeded` if there is too little room. */
  [[nodiscard]] result<span<const std::byte>> decode(span<std::byte> room RELOCO_LIFETIMEBOUND) const noexcept {
    array<char, 64> line{};
    std::size_t have = 0;
    std::size_t done = 0;
    bool ended = false;
    for (std::size_t i = 0; i <= body.size(); ++i) {
      const char c = i < body.size() ? body[i] : '\n';
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        line[have++] = c;
      }
      if (have == line.size() || (i == body.size() && have != 0)) {
        if (ended) {
          return reloco::unexpected(error::invalid_argument);
        }
        ended = line[have - 1U] == '='; // nothing may follow
        const auto n = base64_decode(string_view(line.as_span().first(have)), room.subspan(done));
        if (!n) {
          return reloco::unexpected(n.error());
        }
        done += *n;
        have = 0;
      }
    }
    return span<const std::byte>(room.first(done));
  }
};

/** @brief Finds the blocks of a text, one after the other. */
class RELOCO_POINTER pem_reader {
public:
  explicit constexpr pem_reader(string_view text RELOCO_LIFETIMEBOUND) noexcept : rest_(text) {}

  /** @brief The next block; nothing if there is no other, and `bad_message` if one has no end. */
  [[nodiscard]] RELOCO_LT_RETURN(input) result<optional<pem_block>> next() noexcept {
    const std::size_t from = rest_.find(begin);
    if (from == string_view::npos) {
      rest_ = string_view();
      return optional<pem_block>();
    }
    const string_view at_label = rest_.substr(from + begin.size());
    const std::size_t length = at_label.find(dashes);
    if (length == string_view::npos || at_label.substr(0, length).find('\n') != string_view::npos) {
      return reloco::unexpected(error::bad_message);
    }
    pem_block out;
    out.label = at_label.substr(0, length);
    const string_view after = at_label.substr(length + dashes.size());
    const std::size_t size = after.find(end);
    if (size == string_view::npos) {
      return reloco::unexpected(error::bad_message);
    }
    out.body = after.substr(0, size);
    const string_view closing = after.substr(size + end.size());
    if (!closing.starts_with(out.label) || !closing.substr(length).starts_with(dashes)) {
      return reloco::unexpected(error::bad_message);
    }
    rest_ = closing.substr(length + dashes.size());
    return optional<pem_block>(out);
  }

private:
  static constexpr string_view begin{"-----BEGIN "};
  static constexpr string_view end{"-----END "};
  static constexpr string_view dashes{"-----"};

  string_view rest_ RELOCO_LT(input);
};

/** @brief How many characters `pem_write` needs for @p bytes bytes: as a constant, for an array too. */
[[nodiscard]] constexpr std::size_t pem_size(string_view label, std::size_t bytes) noexcept {
  const std::size_t text = base64_encoded_size(bytes);
  return text + (text + 63U) / 64U + 2U * label.size() + 32U;
}

namespace detail {
/** @brief Puts @p text at @p at in @p out, where it fits. @return Where it ends. */
[[nodiscard]] inline std::size_t pem_put(span<char> out, std::size_t at, string_view text) noexcept {
  for (const char c : text) {
    out[at++] = c;
  }
  return at;
}
} // namespace detail

/** @brief Writes @p bytes as a block with @p label, such as `CERTIFICATE REQUEST` or `PUBLIC KEY`, and gives its size.
 * `capacity_exceeded` if it does not fit. */
[[nodiscard]] inline result<std::size_t> pem_write(string_view label, span<const std::byte> bytes,
                                                   span<char> out) noexcept {
  if (bytes.size() > out.size() || pem_size(label, bytes.size()) > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  std::size_t at = detail::pem_put(out, 0, "-----BEGIN ");
  at = detail::pem_put(out, at, label);
  at = detail::pem_put(out, at, "-----\n");
  while (!bytes.empty()) {
    const std::size_t n = bytes.size() < 48 ? bytes.size() : 48;
    const auto written = base64_encode(bytes.first(n), out.subspan(at));
    if (!written) {
      return reloco::unexpected(written.error());
    }
    at = detail::pem_put(out, at + *written, "\n");
    bytes = bytes.subspan(n);
  }
  at = detail::pem_put(out, at, "-----END ");
  at = detail::pem_put(out, at, label);
  return detail::pem_put(out, at, "-----\n");
}

} // namespace reloco
