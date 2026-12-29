// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mail.hpp
 * @brief Writes mail messages (RFC 5322, MIME): text in any language, HTML and attached files, piece by piece, so that
 * files of any size need little memory. `smtp.hpp` sends them.
 *
 * @code
 * reloco::array<std::byte, 2048> memory;
 * reloco::mail::writer w(memory);
 * w.from({"Greenhouse 3", "greenhouse@example.org"}).to({"Ann", "ann@example.org"});
 * w.subject("Too hot").date(now).message_id("20261229-17", "example.org");
 * w.text("It is 41 °C.\n");
 * w.attach("log.csv", "text/csv", log);                       // or attach(name, type), add(bytes)..., again and again
 * auto message = w.finish();                                  // result<span<const std::byte>>
 * @endcode
 *
 * - A message that is larger than the memory is taken out in pieces: `take` gives what was written since the last one,
 *   and starts at the front again. `finish` gives the last piece.
 * - Of the headers, `from`, `date` and a receiver are needed. All headers come before the text. `bcc` receivers do not
 *   belong in a message: just give them to `smtp::client`.
 * - What goes wrong is told by `take` and `finish`: `capacity_exceeded` if there was no room, `invalid_argument` for an
 *   address or a text that cannot be (no text may contain a line break, which would add headers), `invalid_state` for
 *   calls in the wrong order.
 */

#include "array.hpp"
#include "base64.hpp"
#include "civil_time.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::mail {

/** @brief Somebody who sends or receives. */
struct RELOCO_POINTER mailbox {
  string_view name{};    ///< May be empty, and in any language (UTF-8).
  string_view address{}; ///< `ann@example.org`
};

/** @brief Whether @p s can be an address: a name, '@' and a host, with nothing that would end it early. Whether anybody
 * gets mail there only the server knows. */
[[nodiscard]] constexpr bool is_address(string_view s) noexcept {
  std::size_t at = string_view::npos;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    const bool control = static_cast<unsigned char>(c) <= ' ' || c == '\x7f';
    if (control || c == '<' || c == '>' || c == '(' || c == ')' || c == ',' || c == ';' || c == ':' || c == '\\' ||
        c == '"') {
      return false;
    }
    if (c == '@') {
      if (at != string_view::npos) {
        return false;
      }
      at = i;
    }
  }
  return at != string_view::npos && at > 0 && at + 1 < s.size() && s.size() <= 254;
}

/** @brief Writes one message; see the file comment. */
class RELOCO_POINTER writer {
public:
  /** @brief @p out needs room for the headers and for the longest line of 76 characters. */
  explicit writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  writer &from(const mailbox &who) noexcept RELOCO_LIFETIMEBOUND { return person("From: ", who); }
  writer &to(const mailbox &who) noexcept RELOCO_LIFETIMEBOUND { return person("To: ", who); }
  writer &to(span<const mailbox> all) noexcept RELOCO_LIFETIMEBOUND { return people("To: ", all); }
  writer &cc(span<const mailbox> all) noexcept RELOCO_LIFETIMEBOUND { return people("Cc: ", all); }
  writer &reply_to(const mailbox &who) noexcept RELOCO_LIFETIMEBOUND { return person("Reply-To: ", who); }
  writer &subject(string_view s) noexcept RELOCO_LIFETIMEBOUND { return header("Subject", s); }
  RELOCO_NOINLINE writer &date(const civil_time &t) noexcept RELOCO_LIFETIMEBOUND {
    begin_header();
    const civil_text text = t.to_http_date(); // "Sun, 06 Nov 1994 08:49:37 GMT", an ending that mail has given up
    put("Date: ");
    put(text.view().substr(0, text.view().size() - 3));
    put("+0000\r\n");
    return *this;
  }
  /** @brief Names the message: @p unique, which no other of yours may have, at your @p host. */
  writer &message_id(string_view unique, string_view host) noexcept RELOCO_LIFETIMEBOUND {
    begin_header();
    check(is_token(unique) && is_token(host));
    put("Message-ID: <");
    put(unique);
    put('@');
    put(host);
    put(">\r\n");
    return *this;
  }
  /** @brief Any other header with a text, which may be in any language. */
  RELOCO_NOINLINE writer &header(string_view name, string_view value) noexcept RELOCO_LIFETIMEBOUND {
    begin_header();
    check(is_token(name) && name.find(':') == string_view::npos);
    put(name);
    put(": ");
    words(value, false);
    put("\r\n");
    return *this;
  }

  /** @brief The text. Lines end with '\n' or "\r\n". */
  writer &text(string_view s) noexcept RELOCO_LIFETIMEBOUND {
    begin_parts();
    body("text/plain", s);
    return *this;
  }
  /** @brief The same text twice: plain, and as HTML for those who show it. */
  RELOCO_NOINLINE writer &text(string_view plain, string_view html) noexcept RELOCO_LIFETIMEBOUND {
    begin_parts();
    put("Content-Type: multipart/alternative; boundary=\"=_reloco_text\"\r\n\r\n--=_reloco_text\r\n");
    body("text/plain", plain);
    put("\r\n--=_reloco_text\r\n");
    body("text/html", html);
    put("\r\n--=_reloco_text--\r\n");
    return *this;
  }

  /** @brief Begins an attached file, whose bytes `add` gives. @p type: `image/png`, for one. */
  RELOCO_NOINLINE writer &attach(string_view name, string_view type) noexcept RELOCO_LIFETIMEBOUND {
    end_file();
    check(stage_ == stage::parts, error::invalid_state);
    check(is_type(type) && !has_control(name) && name.is_valid_utf8());
    put("\r\n--=_reloco_part\r\nContent-Type: ");
    put(type);
    put("\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment");
    file_name(name);
    put("\r\n\r\n");
    in_file_ = true;
    return *this;
  }
  /** @brief The next bytes of the file. Takes 4 characters for 3 bytes, and 2 for a line of 57 bytes. */
  RELOCO_NOINLINE writer &add(span<const std::byte> bytes) noexcept RELOCO_LIFETIMEBOUND {
    check(in_file_, error::invalid_state);
    while (!bytes.empty() && !failure_.has_value()) {
      if (held_ == 0 && column_ == 0 && bytes.size() >= line_bytes) {
        base64(bytes.first(line_bytes));
        put("\r\n");
        bytes = bytes.subspan(line_bytes);
        continue;
      }
      carry_[held_++] = bytes[0];
      bytes = bytes.subspan(1);
      if (held_ == carry_.size()) {
        put_carry();
      }
    }
    return *this;
  }
  writer &attach(string_view name, string_view type, span<const std::byte> bytes) noexcept RELOCO_LIFETIMEBOUND {
    return attach(name, type).add(bytes);
  }

  /** @brief What was written since the last time. Send it before the next call of anything here, which goes on at the
   * front of the memory. */
  [[nodiscard]] result<span<const std::byte>> take() noexcept RELOCO_LIFETIMEBOUND {
    if (failure_.has_value()) {
      return reloco::unexpected(*failure_);
    }
    const std::size_t n = size_;
    size_ = 0;
    return span<const std::byte>(out_).first(n);
  }
  /** @brief Ends the message, and gives what is left of it. */
  [[nodiscard]] result<span<const std::byte>> finish() noexcept RELOCO_LIFETIMEBOUND {
    end_file();
    check(stage_ == stage::parts, error::invalid_state);
    put("\r\n--=_reloco_part--\r\n");
    stage_ = stage::ended;
    return take();
  }

private:
  enum class stage : std::uint8_t { headers, parts, ended };
  static constexpr std::size_t line_bytes = 57; // 76 characters
  static constexpr std::size_t line_length = 76;

  void check(bool good, error why = error::invalid_argument) noexcept {
    if (!good && !failure_.has_value()) {
      failure_ = why;
    }
  }
  void put(char c) noexcept {
    if (size_ < out_.size()) {
      out_[size_++] = static_cast<std::byte>(c);
    } else {
      check(false, error::capacity_exceeded);
    }
  }
  void put(string_view s) noexcept {
    for (const char c : s) {
      put(c);
    }
  }
  void put_hex(char mark, char c) noexcept {
    constexpr string_view digits("0123456789ABCDEF");
    const auto b = static_cast<unsigned char>(c);
    put(mark);
    put(digits[b >> 4U]);
    put(digits[b & 15U]);
  }
  void base64(span<const std::byte> bytes) noexcept {
    array<char, line_length> line{};
    if (const auto n = base64_encode(bytes, line.as_span())) {
      put(string_view(span<const char>(line).first(*n)));
    }
  }

  [[nodiscard]] static constexpr bool has_control(string_view s) noexcept {
    for (const char c : s) {
      if (static_cast<unsigned char>(c) < ' ' || c == '\x7f') {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] static constexpr bool is_token(string_view s) noexcept {
    for (const char c : s) {
      if (c <= ' ' || c > '~' || c == '<' || c == '>' || c == '@') {
        return false;
      }
    }
    return !s.empty();
  }
  [[nodiscard]] static constexpr bool is_type(string_view s) noexcept {
    for (const char c : s) {
      if (c < ' ' || c > '~') {
        return false;
      }
    }
    return s.find('/') != string_view::npos;
  }
  [[nodiscard]] static constexpr bool continues(char c) noexcept { return (static_cast<unsigned char>(c) >> 6U) == 2U; }

  void begin_header() noexcept { check(stage_ == stage::headers, error::invalid_state); }
  void begin_parts() noexcept {
    check(stage_ == stage::headers, error::invalid_state);
    stage_ = stage::parts;
    put("MIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=\"=_reloco_part\"\r\n\r\n--=_reloco_part\r\n");
  }

  void one(const mailbox &who) noexcept {
    check(is_address(who.address));
    if (!who.name.empty()) {
      words(who.name, true);
      put(' ');
    }
    put('<');
    put(who.address);
    put('>');
  }
  writer &person(string_view header, const mailbox &who) noexcept RELOCO_LIFETIMEBOUND {
    begin_header();
    put(header);
    one(who);
    put("\r\n");
    return *this;
  }
  RELOCO_NOINLINE writer &people(string_view header, span<const mailbox> all) noexcept RELOCO_LIFETIMEBOUND {
    begin_header();
    check(!all.empty());
    put(header);
    bool first = true;
    for (const mailbox &who : all) {
      put(first ? string_view() : string_view(",\r\n "));
      first = false;
      one(who);
    }
    put("\r\n");
    return *this;
  }

  /** @brief A text in a header: as it is, @p quoted if that is needed, or in base64 if there is no other way. */
  RELOCO_NOINLINE void words(string_view s, bool quoted) noexcept {
    check(!has_control(s) && s.is_valid_utf8());
    bool plain = s.size() <= 60 && s.find("=?") == string_view::npos;
    for (const char c : s) {
      plain = plain && static_cast<unsigned char>(c) < 0x80;
    }
    if (plain && !quoted) {
      put(s);
      return;
    }
    if (plain) {
      put('"');
      for (const char c : s) {
        if (c == '"' || c == '\\') {
          put('\\');
        }
        put(c);
      }
      put('"');
      return;
    }
    // Pieces of at most 45 bytes, which are 60 characters, that do not cut a character in two. The first shares its
    // line with the header's name.
    bool first = true;
    while (!s.empty() && !failure_.has_value()) {
      std::size_t n = std::min<std::size_t>(s.size(), first ? 39 : 45);
      while (n < s.size() && n > 1 && continues(s[n])) {
        --n;
      }
      put(first ? string_view("=?utf-8?B?") : string_view("\r\n =?utf-8?B?"));
      first = false;
      base64(s.substr(0, n).as_bytes());
      put("?=");
      s = s.substr(n, s.size() - n);
    }
  }
  void file_name(string_view name) noexcept {
    if (name.empty()) {
      return;
    }
    put(";\r\n filename*=utf-8''"); // RFC 2231, which all mail programs know
    for (const char c : name) {
      const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                         c == '-' || c == '_';
      if (plain) {
        put(c);
      } else {
        put_hex('%', c);
      }
    }
  }

  /** @brief A text in quoted-printable: readable, in short lines, and never containing "=_", so no boundary. */
  RELOCO_NOINLINE void body(string_view type, string_view s) noexcept {
    check(s.is_valid_utf8());
    put("Content-Type: ");
    put(type);
    put("; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\n");
    std::size_t column = 0;
    for (std::size_t i = 0; i < s.size() && !failure_.has_value(); ++i) {
      const char c = s[i];
      const bool crlf = c == '\r' && i + 1 < s.size() && s[i + 1] == '\n';
      if (c == '\n' || crlf) {
        put("\r\n");
        column = 0;
        i += crlf ? 1U : 0U;
        continue;
      }
      const bool ends_line = i + 1 == s.size() || s[i + 1] == '\n' || s[i + 1] == '\r';
      const bool plain = ((c > ' ' && c <= '~' && c != '=') || ((c == ' ' || c == '\t') && !ends_line));
      const std::size_t needed = plain ? 1 : 3;
      if (column + needed > line_length - 1) {
        put("=\r\n");
        column = 0;
      }
      column += needed;
      if (plain) {
        put(c);
      } else {
        put_hex('=', c);
      }
    }
  }

  void put_carry() noexcept {
    const array<std::byte, 3> bytes = carry_;
    base64(span<const std::byte>(bytes).first(held_));
    held_ = 0;
    column_ += 4;
    if (column_ == line_length) {
      put("\r\n");
      column_ = 0;
    }
  }
  void end_file() noexcept {
    if (in_file_ && held_ != 0) {
      put_carry();
    }
    in_file_ = false;
    column_ = 0;
  }

  span<std::byte> out_;
  std::size_t size_{0};
  std::size_t column_{0}; // of the file's current line
  array<std::byte, 3> carry_{};
  std::size_t held_{0}; // bytes in carry_
  stage stage_{stage::headers};
  bool in_file_{false};
  optional<error> failure_{};
};

} // namespace reloco::mail
