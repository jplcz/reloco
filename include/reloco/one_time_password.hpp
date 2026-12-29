// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file one_time_password.hpp
 * @brief The codes of six digits that an app or a token shows, as the second thing to log in with: by the time (TOTP,
 * RFC 6238), or by a counter (HOTP, RFC 4226).
 *
 * @code
 * // once: a new key, 20 bytes from the system's random numbers, for the app to scan as a QR code
 * auto uri = reloco::write_otp_uri(room.as_span(), "Example", "ann@example.org", key);
 *
 * // when somebody logs in; `last` belongs to the user, and is stored with the key
 * if (!reloco::check_totp(key, typed_code, now, last)) deny();
 * store(user, last);
 *
 * auto code = reloco::totp(key, now);                       // the app's side: code->view() is "492039"
 * @endcode
 *
 * - Everyone who knows the key can make the codes, so store it as you would a password that you have to send:
 *   encrypted, not hashed.
 * - A code can be guessed: allow a few attempts, and then none for a while (`token_bucket.hpp`). Six digits, with one
 *   period to either side, are right once in 333,333 times.
 * - `last` makes each code good for one time only: somebody who looks over the shoulder has nothing of it.
 * - Someone who is asked for the code by a false site gives it away. Only keys that sign, as passkeys do, help there.
 * - Most apps only know the defaults: SHA-1, 6 digits, 30 seconds. SHA-1 is broken, but not for this.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback. See `digest.hpp`.
 */

#include "array.hpp"
#include "base32.hpp"
#include "civil_time.hpp"
#include "constant_time.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

enum class otp_hash : std::uint8_t { sha1, sha256, sha512 };

struct otp_options {
  std::uint8_t digits{6};   ///< 6 to 9.
  std::uint8_t window{1};   ///< To check: so many codes before and after the right one are fine, too.
  std::uint16_t period{30}; ///< For how many seconds a code by the time is shown.
  otp_hash hash{otp_hash::sha1};
};

/** @brief One code. */
class otp_code {
public:
  otp_code(std::uint32_t value, std::uint8_t digits) noexcept : size_(digits) {
    for (std::size_t i = digits; i-- != 0; value /= 10U) {
      text_[i] = static_cast<char>('0' + value % 10U);
    }
  }
  /** @brief All its digits, also zeros at the beginning. */
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_).first(size_));
  }

private:
  array<char, 9> text_{};
  std::uint8_t size_;
};

namespace detail {

template <typename Hasher>
[[nodiscard]] RELOCO_NOINLINE result<std::uint32_t> otp_value(span<const std::byte> key,
                                                              std::uint64_t counter) noexcept {
  array<std::byte, 8> message{};
  for (std::size_t i = 0; i < 8; ++i) {
    message[i] = static_cast<std::byte>(counter >> (56U - 8U * i) & 0xFFU);
  }
  Hasher h(key);
  const auto tag = h.update(message.as_span()).finish();
  if (!tag) {
    return reloco::unexpected(tag.error());
  }
  const std::size_t at = std::to_integer<std::size_t>((*tag)[tag->size() - 1] & std::byte{0x0F});
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    v = v << 8U | std::to_integer<std::uint32_t>((*tag)[at + i]);
  }
  return v & 0x7FFFFFFFU;
}

[[nodiscard]] constexpr bool is_usable(const otp_options &o) noexcept {
  return o.digits >= 6 && o.digits <= 9 && o.period != 0;
}

} // namespace detail

/** @brief The code of @p counter. `invalid_argument` for a number of digits that is not allowed. */
[[nodiscard]] inline result<otp_code> hotp(span<const std::byte> key, std::uint64_t counter,
                                           const otp_options &options = {}) noexcept {
  if (!detail::is_usable(options)) {
    return reloco::unexpected(error::invalid_argument);
  }
  const auto v = options.hash == otp_hash::sha1     ? detail::otp_value<hmac_sha1_hasher>(key, counter)
                 : options.hash == otp_hash::sha256 ? detail::otp_value<hmac_sha256_hasher>(key, counter)
                                                    : detail::otp_value<hmac_sha512_hasher>(key, counter);
  if (!v) {
    return reloco::unexpected(v.error());
  }
  std::uint32_t limit = 1;
  for (unsigned i = 0; i < options.digits; ++i) {
    limit *= 10U;
  }
  return otp_code(*v % limit, options.digits);
}
/** @brief The code of the time @p now. */
[[nodiscard]] inline result<otp_code> totp(span<const std::byte> key, const civil_time &now,
                                           const otp_options &options = {}) noexcept {
  if (!detail::is_usable(options) || now.unix_seconds() < 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  return hotp(key, static_cast<std::uint64_t>(now.unix_seconds()) / options.period, options);
}

namespace detail {
/** @brief Whether @p code is that of @p counter; an error if it could not be computed. */
[[nodiscard]] inline result<bool> otp_matches(span<const std::byte> key, string_view code, std::uint64_t counter,
                                              const otp_options &options) noexcept {
  const auto right = hotp(key, counter, options);
  if (!right) {
    return reloco::unexpected(right.error());
  }
  return ct_eq(code.as_bytes(), right->view().as_bytes()).declassify();
}
/** @brief Tries the counters from @p first to @p last. All of them, so that the time does not tell which it was. */
[[nodiscard]] inline result<std::uint64_t> find_otp(span<const std::byte> key, string_view code, std::uint64_t first,
                                                    std::uint64_t last, const otp_options &options) noexcept {
  if (!is_usable(options)) {
    return reloco::unexpected(error::invalid_argument);
  }
  std::uint64_t found = 0;
  bool any = false;
  for (std::uint64_t c = first; c <= last && c >= first; ++c) {
    const auto same = otp_matches(key, code, c, options);
    if (!same) {
      return reloco::unexpected(same.error());
    }
    found = *same && !any ? c : found;
    any = any || *same;
  }
  if (!any) {
    return reloco::unexpected(error::security_violation);
  }
  return found;
}
} // namespace detail

/**
 * @brief Checks a code by the time, as somebody typed it, but without spaces. `security_violation` if it is wrong, too
 * old, or no newer than @p last. If it is right, @p last is set; it is 0 for a new key.
 */
[[nodiscard]] inline result<void> check_totp(span<const std::byte> key, string_view code, const civil_time &now,
                                             std::uint64_t &last, const otp_options &options = {}) noexcept {
  if (now.unix_seconds() < 0 || options.period == 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  const std::uint64_t at = static_cast<std::uint64_t>(now.unix_seconds()) / options.period;
  std::uint64_t first = at < options.window ? 0 : at - options.window;
  first = first <= last ? last + 1 : first;
  const auto found = detail::find_otp(key, code, first, at + options.window, options);
  if (!found) {
    return reloco::unexpected(found.error());
  }
  last = *found;
  return {};
}
/**
 * @brief Checks a code by a counter. @p next is the first that was not used yet, and so is it afterwards if the code is
 * right. As a button may have been pressed in vain, the `window` codes after that are fine, too.
 */
[[nodiscard]] inline result<void> check_hotp(span<const std::byte> key, string_view code, std::uint64_t &next,
                                             const otp_options &options = {}) noexcept {
  const auto found = detail::find_otp(key, code, next, next + options.window, options);
  if (!found) {
    return reloco::unexpected(found.error());
  }
  next = *found + 1;
  return {};
}

namespace detail {
struct RELOCO_POINTER uri_writer {
  explicit uri_writer(span<char> to RELOCO_LIFETIMEBOUND) noexcept : out(to) {}
  void put(char c) noexcept {
    if (size < out.size()) {
      out[size] = c;
    }
    ++size;
  }
  void text(string_view s) noexcept {
    for (const char c : s) {
      put(c);
    }
  }
  void escaped(string_view s) noexcept {
    constexpr string_view hex = "0123456789ABCDEF";
    for (const char c : s) {
      const unsigned v = static_cast<unsigned char>(c);
      if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' ||
          c == '_' || c == '~') {
        put(c);
      } else {
        put('%');
        put(hex[v >> 4U]);
        put(hex[v & 15U]);
      }
    }
  }
  void number(unsigned v) noexcept {
    unsigned unit = 1;
    while (v / unit >= 10) {
      unit *= 10U;
    }
    for (; unit != 0; unit /= 10U) {
      put(static_cast<char>('0' + v / unit % 10U));
    }
  }
  span<char> out;
  std::size_t size{0};
};
} // namespace detail

/** @brief The `otpauth:` address that apps read from a QR code, for codes by the time. It has the key in it: show it
 * once, and wipe @p out. `capacity_exceeded` if there is too little room. */
[[nodiscard]] inline result<string_view> write_otp_uri(span<char> out RELOCO_LIFETIMEBOUND, string_view issuer,
                                                       string_view account, span<const std::byte> key,
                                                       const otp_options &options = {}) noexcept {
  if (!detail::is_usable(options) || issuer.find(':') != string_view::npos || account.find(':') != string_view::npos) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::uri_writer w(out);
  w.text("otpauth://totp/");
  w.escaped(issuer);
  w.put(':');
  w.escaped(account);
  w.text("?secret=");
  if (w.size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const auto n = base32_encode(key, out.subspan(w.size), base32_variant::standard_unpadded);
  if (!n) {
    return reloco::unexpected(n.error());
  }
  w.size += *n;
  w.text("&issuer=");
  w.escaped(issuer);
  if (options.hash != otp_hash::sha1) {
    w.text(options.hash == otp_hash::sha256 ? string_view("&algorithm=SHA256") : string_view("&algorithm=SHA512"));
  }
  if (options.digits != 6) {
    w.text("&digits=");
    w.number(options.digits);
  }
  if (options.period != 30) {
    w.text("&period=");
    w.number(options.period);
  }
  if (w.size > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  return string_view(span<const char>(out.first(w.size)));
}

} // namespace reloco
