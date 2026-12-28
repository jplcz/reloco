// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file password.hpp
 * @brief Stores passwords so that a thief of the list cannot read them, and makes keys from passwords: scrypt (RFC
 * 7914) and PBKDF2 with HMAC-SHA-256 (RFC 8018), by the crypto library of your choice.
 *
 * @code
 * reloco::array<std::byte, 16> salt = random_bytes();                     // new ones for each password, not secret
 * reloco::array<char, reloco::password_hash_size> out{};
 * auto stored = reloco::hash_password(password, salt.as_span(), reloco::scrypt_cost{}, out.as_span());
 * // "$scrypt$ln=15,r=8,p=3$c2FsdA...$aGFzaA...": keep this
 *
 * if (reloco::verify_password(password, *stored)) let_them_in();          // result<void>; security_violation if wrong
 * if (reloco::needs_rehash(*stored, reloco::scrypt_cost{})) ...           // store a new one while the password is here
 *
 * (void)reloco::pbkdf2_sha256(password, salt.as_span(), 600000, key.as_span());   // a key for a file
 * @endcode
 *
 * - Both are slow on purpose, and scrypt also takes much memory: 128 * r * 2^ln bytes. That is what makes guessing
 *   expensive, so take as much as you can bear. The default takes 32 MiB, `pbkdf2_cost` hardly any.
 * - The strings are those of the PHC format, which other languages also read and write.
 * - `verify_password` refuses strings that would take more than `password_limits`: `out_of_range`.
 * - Passwords have at most 1024 bytes. Two ways to write the same letter are two passwords: normalize them before.
 * - Slow down who tries many passwords: this does not.
 *
 * Not every library has scrypt: `password_has_scrypt` says it, and the functions give `unsupported_operation`.
 *
 * | Library | PBKDF2 | scrypt |
 * |---|---|---|
 * | OpenSSL, Botan | yes | yes |
 * | wolfSSL | yes | with `HAVE_SCRYPT`, and r up to 8 |
 * | libgcrypt | yes | with r = 8 |
 * | Mbed TLS, with PSA or without; Windows CNG; CommonCrypto | yes | no |
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does this. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback (see `digest.hpp`). It is never used in place of something that the chosen library does not have. It takes
 * its memory from the caller: give `scrypt_work_size(cost)` bytes as `work`.
 */

#include "array.hpp"
#include "base64.hpp"
#include "constant_time.hpp"
#include "detail/compat.hpp"
#include "detail/crypto/kdf_engine.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How expensive scrypt is made. Others as good as the default: 16, 8, 2 and 17, 8, 1. */
struct scrypt_cost {
  std::uint32_t log2_n{15}; ///< One more doubles the memory and the time.
  std::uint32_t r{8};       ///< Memory: 8 is right for nearly everything.
  std::uint32_t p{3};       ///< Time only.

  friend constexpr bool operator==(const scrypt_cost &a, const scrypt_cost &b) noexcept {
    return a.log2_n == b.log2_n && a.r == b.r && a.p == b.p;
  }
  friend constexpr bool operator!=(const scrypt_cost &a, const scrypt_cost &b) noexcept { return !(a == b); }
};
/** @brief How expensive PBKDF2 is made. */
struct pbkdf2_cost {
  std::uint32_t iterations{600000};

  friend constexpr bool operator==(const pbkdf2_cost &a, const pbkdf2_cost &b) noexcept {
    return a.iterations == b.iterations;
  }
  friend constexpr bool operator!=(const pbkdf2_cost &a, const pbkdf2_cost &b) noexcept { return !(a == b); }
};

/** @brief The most that `verify_password` does for a string, whoever wrote it. */
struct password_limits {
  std::uint64_t scrypt_memory{std::uint64_t{1} << 28U}; ///< In bytes, times p.
  std::uint32_t iterations{10000000};
};

/** @brief Enough for any string of `hash_password`, with a salt of up to 32 bytes. */
inline constexpr std::size_t password_hash_size = 128;
/** @brief Whether there is scrypt; see `password.hpp`. */
inline constexpr bool password_has_scrypt = detail::kdf_engine::has_scrypt;

/** @brief How much `work` scrypt needs. 0 if the crypto library has memory of its own, or if it is too much. */
[[nodiscard]] constexpr std::size_t scrypt_work_size(const scrypt_cost &cost) noexcept {
  if (!detail::kdf_engine::needs_work || cost.log2_n > 40 || cost.r > 1024 || cost.p > 1024) {
    return 0;
  }
  const std::uint64_t size =
      128 * static_cast<std::uint64_t>(cost.r) * ((std::uint64_t{1} << cost.log2_n) + cost.p + 2);
  return size > ~std::size_t{0} ? 0 : static_cast<std::size_t>(size);
}

/** @brief Fills @p out from a password. `invalid_argument` without a salt, iterations or a place, or if one of them
 * is too large; `unsupported_operation` if the library refuses it. @p out is all zeros after an error. */
[[nodiscard]] inline result<void> pbkdf2_sha256(span<const std::byte> password, span<const std::byte> salt,
                                                std::uint32_t iterations, span<std::byte> out) noexcept {
  if (password.size() > detail::kdf_max_input || salt.size() > detail::kdf_max_input || salt.empty() || out.empty() ||
      out.size() > (std::size_t{1} << 20U) || iterations == 0 || iterations > 0x7FFFFFFFU) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (!detail::kdf_engine::pbkdf2_sha256(password, salt, iterations, out)) {
    secure_wipe(out);
    return reloco::unexpected(error::unsupported_operation);
  }
  return {};
}
[[nodiscard]] inline result<void> pbkdf2_sha256(string_view password, span<const std::byte> salt,
                                                std::uint32_t iterations, span<std::byte> out) noexcept {
  return pbkdf2_sha256(password.as_bytes(), salt, iterations, out);
}

/** @brief As `pbkdf2_sha256`, with scrypt. `capacity_exceeded` if it needs more @p work; `unsupported_operation` also
 * if the library has no memory for it. */
[[nodiscard]] inline result<void> scrypt(span<const std::byte> password, span<const std::byte> salt,
                                         const scrypt_cost &cost, span<std::byte> out,
                                         span<std::byte> work = {}) noexcept {
  if (password.size() > detail::kdf_max_input || salt.size() > detail::kdf_max_input || salt.empty() || out.empty() ||
      out.size() > (std::size_t{1} << 20U) || cost.log2_n == 0 || cost.log2_n > 40 || cost.r == 0 || cost.r > 1024 ||
      cost.p == 0 || cost.p > 1024 || cost.log2_n >= 16 * cost.r) {
    return reloco::unexpected(error::invalid_argument);
  }
  if constexpr (!password_has_scrypt) {
    (void)work;
    return reloco::unexpected(error::unsupported_operation);
  } else {
    const std::size_t needed = scrypt_work_size(cost);
    if (detail::kdf_engine::needs_work && (needed == 0 || work.size() < needed)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const detail::scrypt_parameters p{std::uint64_t{1} << cost.log2_n, cost.r, cost.p};
    if (!detail::kdf_engine::scrypt(password, salt, p, out, work.first(needed))) {
      secure_wipe(out);
      return reloco::unexpected(error::unsupported_operation);
    }
    return {};
  }
}
[[nodiscard]] inline result<void> scrypt(string_view password, span<const std::byte> salt, const scrypt_cost &cost,
                                         span<std::byte> out, span<std::byte> work = {}) noexcept {
  return scrypt(password.as_bytes(), salt, cost, out, work);
}

namespace detail {

inline constexpr std::size_t password_key_size = 32;

/** @brief A stored string taken apart. */
struct RELOCO_POINTER stored_password {
  bool is_scrypt{false};
  scrypt_cost scrypt{};
  pbkdf2_cost pbkdf2{};
  string_view salt{};
  string_view key{};
};

/** @brief Takes `name=number` and what comes after it, up to @p end, from the front of @p s. */
[[nodiscard]] inline bool take_cost(string_view &s, string_view name, char end, std::uint32_t &value) noexcept {
  if (!s.starts_with(name)) {
    return false;
  }
  s = s.substr(name.size());
  std::size_t n = 0;
  std::uint32_t v = 0;
  while (n < s.size() && s[n] >= '0' && s[n] <= '9') {
    if (n == 9 || (n == 1 && v == 0)) { // too large, or not the way that everybody writes it
      return false;
    }
    v = v * 10 + static_cast<std::uint32_t>(s[n] - '0');
    ++n;
  }
  if (n == 0 || n == s.size() || s[n] != end) {
    return false;
  }
  s = s.substr(n + 1);
  value = v;
  return true;
}

[[nodiscard]] RELOCO_NOINLINE inline result<stored_password>
read_stored_password(string_view s RELOCO_LIFETIMEBOUND) noexcept {
  constexpr string_view scrypt_name = "$scrypt$";
  constexpr string_view pbkdf2_name = "$pbkdf2-sha256$";
  stored_password out;
  bool ok = false;
  if (s.starts_with(scrypt_name)) {
    s = s.substr(scrypt_name.size());
    out.is_scrypt = true;
    ok = take_cost(s, "ln=", ',', out.scrypt.log2_n) && take_cost(s, "r=", ',', out.scrypt.r) &&
         take_cost(s, "p=", '$', out.scrypt.p);
  } else if (s.starts_with(pbkdf2_name)) {
    s = s.substr(pbkdf2_name.size());
    std::uint32_t length = password_key_size;
    ok = take_cost(s, "i=", s.find(',') == string_view::npos ? '$' : ',', out.pbkdf2.iterations) &&
         (!s.starts_with("l=") || take_cost(s, "l=", '$', length)) && length == password_key_size;
  } else {
    return reloco::unexpected(error::unsupported_operation);
  }
  const std::size_t middle = s.find('$');
  if (!ok || middle == string_view::npos) {
    return reloco::unexpected(error::bad_message);
  }
  out.salt = s.substr(0, middle);
  out.key = s.substr(middle + 1);
  return out;
}

/** @brief The same without views. */
struct decoded_password {
  scrypt_cost scrypt{};
  pbkdf2_cost pbkdf2{};
  bool is_scrypt{false};
  std::size_t salt_size{0};
  array<std::byte, 32> salt{};
  array<std::byte, password_key_size> key{};
};
[[nodiscard]] RELOCO_NOINLINE inline result<decoded_password> decode_password(string_view stored) noexcept {
  const auto s = read_stored_password(stored);
  if (!s) {
    return reloco::unexpected(s.error());
  }
  result<decoded_password> out{decoded_password{}};
  const auto salt_size = base64_decode(s->salt, out->salt.as_span(), base64_variant::standard_unpadded);
  const auto key_size = base64_decode(s->key, out->key.as_span(), base64_variant::standard_unpadded);
  if (!salt_size || !key_size || *key_size != password_key_size || *salt_size < 8) {
    return reloco::unexpected(error::bad_message);
  }
  out->scrypt = s->scrypt;
  out->pbkdf2 = s->pbkdf2;
  out->is_scrypt = s->is_scrypt;
  out->salt_size = *salt_size;
  return out;
}

/** @brief Writes text into a place of a fixed size. */
class RELOCO_POINTER password_writer {
public:
  explicit password_writer(span<char> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}
  void text(string_view s) noexcept {
    ok_ = ok_ && s.size() <= out_.size() - size_;
    if (ok_) {
      for (const char c : s) {
        out_[size_++] = c;
      }
    }
  }
  void number(std::uint32_t v) noexcept {
    array<char, 10> digits{};
    std::size_t n = digits.size();
    do {
      digits[--n] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v != 0);
    text(string_view(digits.as_span().subspan(n)));
  }
  void base64(span<const std::byte> v) noexcept {
    const auto n = ok_ ? base64_encode(v, out_.subspan(size_), base64_variant::standard_unpadded)
                       : result<std::size_t>(std::size_t{0});
    ok_ = ok_ && n.has_value();
    size_ += n.value_or(0);
  }
  [[nodiscard]] result<string_view> finish() const noexcept {
    return ok_ ? result<string_view>(string_view(span<const char>(out_.first(size_))))
               : reloco::unexpected(error::capacity_exceeded);
  }

private:
  span<char> out_;
  std::size_t size_{0};
  bool ok_{true};
};

/** @brief The salt has to be right for a stored password: from 8 bytes on, which none is by mistake. */
[[nodiscard]] constexpr bool good_password_salt(span<const std::byte> salt) noexcept {
  return salt.size() >= 8 && salt.size() <= 32;
}

} // namespace detail

/**
 * @brief The string to store for @p password, in @p out, of `password_hash_size` characters.
 *
 * @p salt is 8 to 32 random bytes, better 16 or more, and new for each password: `invalid_argument` if not. For
 * @p work see `scrypt`.
 */
[[nodiscard]] inline result<string_view> hash_password(string_view password, span<const std::byte> salt,
                                                       const scrypt_cost &cost, span<char> out RELOCO_LIFETIMEBOUND,
                                                       span<std::byte> work = {}) noexcept {
  if (!detail::good_password_salt(salt)) {
    return reloco::unexpected(error::invalid_argument);
  }
  array<std::byte, detail::password_key_size> key{};
  if (auto ok = scrypt(password, salt, cost, key.as_span(), work); !ok) {
    return reloco::unexpected(ok.error());
  }
  detail::password_writer w(out);
  w.text("$scrypt$ln=");
  w.number(cost.log2_n);
  w.text(",r=");
  w.number(cost.r);
  w.text(",p=");
  w.number(cost.p);
  w.text("$");
  w.base64(salt);
  w.text("$");
  w.base64(key.as_span());
  return w.finish();
}
/** @brief With PBKDF2, for devices without the memory for scrypt, or where a rule asks for it. */
[[nodiscard]] inline result<string_view> hash_password(string_view password, span<const std::byte> salt,
                                                       const pbkdf2_cost &cost,
                                                       span<char> out RELOCO_LIFETIMEBOUND) noexcept {
  if (!detail::good_password_salt(salt)) {
    return reloco::unexpected(error::invalid_argument);
  }
  array<std::byte, detail::password_key_size> key{};
  if (auto ok = pbkdf2_sha256(password, salt, cost.iterations, key.as_span()); !ok) {
    return reloco::unexpected(ok.error());
  }
  detail::password_writer w(out);
  w.text("$pbkdf2-sha256$i=");
  w.number(cost.iterations);
  w.text(",l=32$");
  w.base64(salt);
  w.text("$");
  w.base64(key.as_span());
  return w.finish();
}

/**
 * @brief Whether @p password is the one that @p stored was made from: `security_violation` if not.
 *
 * `bad_message` if it is no such string, `unsupported_operation` for another algorithm, or one that the library does
 * not have, `out_of_range` if it would take more than @p limits. For @p work see `scrypt`.
 */
[[nodiscard]] inline result<void> verify_password(string_view password, string_view stored, span<std::byte> work = {},
                                                  const password_limits &limits = {}) noexcept {
  const auto s = detail::decode_password(stored);
  if (!s) {
    return reloco::unexpected(s.error());
  }
  const span<const std::byte> with = s->salt.as_span().first(s->salt_size);
  array<std::byte, detail::password_key_size> actual{};
  result<void> ok;
  if (s->is_scrypt) {
    const scrypt_cost &c = s->scrypt;
    if (c.log2_n > 40 || c.r > 1024 || c.p > 1024 ||
        128 * static_cast<std::uint64_t>(c.r) * c.p > limits.scrypt_memory >> c.log2_n) {
      return reloco::unexpected(error::out_of_range);
    }
    ok = scrypt(password, with, c, actual.as_span(), work);
  } else {
    if (s->pbkdf2.iterations > limits.iterations) {
      return reloco::unexpected(error::out_of_range);
    }
    ok = pbkdf2_sha256(password, with, s->pbkdf2.iterations, actual.as_span());
  }
  if (!ok) {
    return ok.error() == error::invalid_argument && password.size() <= detail::kdf_max_input
               ? reloco::unexpected(error::bad_message)
               : ok;
  }
  return ct_eq(actual.as_span(), s->key.as_span()).declassify() ? result<void>()
                                                                : reloco::unexpected(error::security_violation);
}

/** @brief Whether @p stored was made in another way than @p cost says, also if it is damaged: then make a new one the
 * next time that somebody gives the right password. */
[[nodiscard]] inline bool needs_rehash(string_view stored, const scrypt_cost &cost) noexcept {
  const auto s = detail::read_stored_password(stored);
  return !s || !s->is_scrypt || s->scrypt != cost;
}
[[nodiscard]] inline bool needs_rehash(string_view stored, const pbkdf2_cost &cost) noexcept {
  const auto s = detail::read_stored_password(stored);
  return !s || s->is_scrypt || s->pbkdf2 != cost;
}

} // namespace reloco
