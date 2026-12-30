// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lms.hpp
 * @brief Checks LMS and HSS signatures (RFC 8554, NIST SP 800-208), which rely on nothing but SHA-256: no quantum
 * computer forges them, and there is little to get wrong. Made for the firmware that a boot loader starts.
 *
 * @code
 * reloco::lms_verifier v(key, signature);       // the 60 or 52 bytes of an HSS public key
 * v.update(first).update(second);               // the firmware, in pieces of any size
 * if (!v.finish()) ...                          // security_violation: do not start it
 * @endcode
 *
 * - Nothing is allocated. Key and signature stay where they are, such as in flash; a signature has 1 to 9 KiB for each
 *   level.
 * - SHA-256 with 32 bytes and cut to 24, all heights and widths; not SHAKE. A bare LMS key without the levels of HSS
 *   is an HSS key without its first four bytes, and so is its signature: see `lms_verifier::bare`.
 * - It checks only. Whoever signs must never use a part of the secret key twice, which needs a device that counts for
 *   certain: a hardware security module, not a file that a backup may bring back.
 * - It takes up to 255 hashes for each of the 26 to 265 parts of a signature, so some ms at each level on a small
 *   processor with a hash unit, and some 100 ms without.
 * - It needs some 2 KiB of stack, most of it for the hash of the library.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does the hashing. It is NOT meant for security: nobody
 * reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead of that
 * fallback (see digest.hpp).
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "constant_time.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {
namespace detail::lms {

/** @brief What an LMS and an LM-OTS type say. */
struct parameters {
  std::size_t size;   // of a hash
  unsigned height;    // of the tree
  unsigned width;     // bits of a digit
  std::size_t digits; // with those of the checksum
  unsigned shift;     // of the checksum
};
[[nodiscard]] inline result<parameters> find_parameters(std::uint32_t tree, std::uint32_t ots) noexcept {
  const bool cut = tree >= 10;
  if (tree < 5 || tree > 14 || ots < 1 || ots > 8 || cut != (ots >= 5)) {
    return reloco::unexpected(error::unsupported_operation);
  }
  constexpr array<std::uint16_t, 8> digits{265, 133, 67, 34, 200, 101, 51, 26};
  constexpr array<std::uint8_t, 8> shift{7, 6, 4, 0, 8, 6, 4, 0};
  return parameters{cut ? 24U : 32U, 5U * (tree - (cut ? 9U : 4U)), 1U << ((ots - 1U) % 4U), digits[ots - 1],
                    shift[ots - 1]};
}

struct RELOCO_POINTER public_key {
  span<const std::byte> whole;
  std::uint32_t tree{0};
  std::uint32_t ots{0};
  span<const std::byte> id;
  span<const std::byte> root;
};
[[nodiscard]] inline result<public_key> read_key(byte_reader &in) noexcept {
  const span<const std::byte> all = in.remaining_bytes();
  public_key k;
  RELOCO_ASSIGN_OR_RETURN(k.tree, in.try_read_be<std::uint32_t>());
  RELOCO_ASSIGN_OR_RETURN(k.ots, in.try_read_be<std::uint32_t>());
  RELOCO_ASSIGN_OR_RETURN(const parameters p, find_parameters(k.tree, k.ots));
  RELOCO_ASSIGN_OR_RETURN(k.id, in.try_read_bytes(16));
  RELOCO_ASSIGN_OR_RETURN(k.root, in.try_read_bytes(p.size));
  k.whole = all.first(all.size() - in.remaining_bytes().size());
  return k;
}

/** @brief The signature of one tree. */
struct RELOCO_POINTER one_signature {
  std::uint32_t leaf{0};
  span<const std::byte> random;
  span<const std::byte> chains;
  span<const std::byte> path;
};
[[nodiscard]] inline result<one_signature> read_signature(byte_reader &in, std::uint32_t tree,
                                                          std::uint32_t ots) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const parameters p, find_parameters(tree, ots));
  one_signature s;
  RELOCO_ASSIGN_OR_RETURN(s.leaf, in.try_read_be<std::uint32_t>());
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t used_ots, in.try_read_be<std::uint32_t>());
  RELOCO_ASSIGN_OR_RETURN(s.random, in.try_read_bytes(p.size));
  RELOCO_ASSIGN_OR_RETURN(s.chains, in.try_read_bytes(p.size * p.digits));
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t used_tree, in.try_read_be<std::uint32_t>());
  RELOCO_ASSIGN_OR_RETURN(s.path, in.try_read_bytes(p.size * p.height));
  if (used_ots != ots || used_tree != tree || s.leaf >> p.height != 0) {
    return reloco::unexpected(error::bad_message);
  }
  return s;
}

/** @brief What every hash begins with: the tree, a number, and what the hash is for. */
inline void begin(sha256_hasher &h, span<const std::byte> id, std::uint32_t number, std::uint16_t purpose) noexcept {
  array<std::byte, 6> head{};
  for (std::size_t i = 0; i < 4; ++i) {
    head[i] = static_cast<std::byte>(number >> (24U - 8U * i) & 0xFFU);
  }
  head[4] = static_cast<std::byte>(purpose >> 8U);
  head[5] = static_cast<std::byte>(purpose & 0xFFU);
  h.update(id).update(head.as_span());
}
inline constexpr std::uint16_t for_key = 0x8080;
inline constexpr std::uint16_t for_message = 0x8181;
inline constexpr std::uint16_t for_leaf = 0x8282;
inline constexpr std::uint16_t for_node = 0x8383;

/** @brief Digit @p i of @p width bits, the first in the highest bits. */
[[nodiscard]] inline unsigned digit(span<const std::byte> of, std::size_t i, unsigned width) noexcept {
  const std::size_t in_byte = 8U / width;
  const auto shift = static_cast<unsigned>(in_byte - 1U - i % in_byte) * width;
  return std::to_integer<unsigned>(of[i / in_byte]) >> shift & ((1U << width) - 1U);
}

/** @brief Hashes @p value, its first @p size bytes, from step @p from of chain @p i to the end of that. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> run_chain(span<const std::byte> id, std::uint32_t leaf, std::size_t i,
                                                            unsigned from, unsigned end, std::size_t size,
                                                            sha256_digest &value) noexcept {
  for (unsigned j = from; j < end; ++j) {
    sha256_hasher h;
    begin(h, id, leaf, static_cast<std::uint16_t>(i));
    const array<std::byte, 1> step{static_cast<std::byte>(j)};
    h.update(step.as_span()).update(value.as_span().first(size));
    RELOCO_ASSIGN_OR_RETURN(value, h.finish());
  }
  return {};
}
/** @brief The hash of the one-time key that made @p s for the message with the hash @p digest. */
[[nodiscard]] RELOCO_NOINLINE inline result<sha256_digest> one_time_key(const parameters &p, span<const std::byte> id,
                                                                        const one_signature &s,
                                                                        const sha256_digest &digest) noexcept {
  const std::size_t of_digest = p.size * 8U / p.width;
  const unsigned end = (1U << p.width) - 1U;
  unsigned sum = 0;
  for (std::size_t i = 0; i < of_digest; ++i) {
    sum += end - digit(digest.as_span(), i, p.width);
  }
  sum <<= p.shift;
  const array<std::byte, 2> checksum{static_cast<std::byte>(sum >> 8U & 0xFFU), static_cast<std::byte>(sum & 0xFFU)};
  sha256_hasher key;
  begin(key, id, s.leaf, for_key);
  for (std::size_t i = 0; i < p.digits; ++i) {
    sha256_digest value{};
    value.as_span().first(p.size).copy_from(s.chains.nth_chunk(i, p.size));
    const unsigned from =
        i < of_digest ? digit(digest.as_span(), i, p.width) : digit(checksum.as_span(), i - of_digest, p.width);
    RELOCO_RETURN_IF_ERROR(run_chain(id, s.leaf, i, from, end, p.size, value));
    key.update(value.as_span().first(p.size));
  }
  return key.finish();
}
/** @brief Whether the way from the leaf with @p value goes to the root. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> check_path(const parameters &p, const public_key &key,
                                                             const one_signature &s, sha256_digest value) noexcept {
  std::uint32_t node = (std::uint32_t{1} << p.height) + s.leaf;
  {
    sha256_hasher h;
    begin(h, key.id, node, for_leaf);
    RELOCO_ASSIGN_OR_RETURN(value, h.update(value.as_span().first(p.size)).finish());
  }
  for (std::size_t i = 0; i < p.height; ++i) {
    const span<const std::byte> other = s.path.nth_chunk(i, p.size);
    sha256_hasher h;
    begin(h, key.id, node / 2, for_node);
    if (node % 2 != 0) {
      h.update(other).update(value.as_span().first(p.size));
    } else {
      h.update(value.as_span().first(p.size)).update(other);
    }
    RELOCO_ASSIGN_OR_RETURN(value, h.finish());
    node /= 2;
  }
  if (!ct_eq(value.as_span().first(p.size), key.root).declassify()) {
    return reloco::unexpected(error::security_violation);
  }
  return {};
}
/** @brief Whether @p s is a signature by @p key of the message with the hash @p digest. */
[[nodiscard]] inline result<void> check(const public_key &key, const one_signature &s,
                                        const sha256_digest &digest) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const parameters p, find_parameters(key.tree, key.ots));
  RELOCO_ASSIGN_OR_RETURN(const sha256_digest one_time, one_time_key(p, key.id, s, digest));
  return check_path(p, key, s, one_time);
}
inline void begin_message(sha256_hasher &h, const public_key &key, const one_signature &s) noexcept {
  begin(h, key.id, s.leaf, for_message);
  h.update(s.random);
}
[[nodiscard]] RELOCO_NOINLINE inline result<void> check_key(const public_key &key, const one_signature &s,
                                                            span<const std::byte> next) noexcept {
  sha256_digest digest{};
  {
    sha256_hasher h;
    begin_message(h, key, s);
    RELOCO_ASSIGN_OR_RETURN(digest, h.update(next).finish());
  }
  return check(key, s, digest);
}

} // namespace detail::lms

/** @brief Checks one signature of a message that comes in pieces; see `lms.hpp`. It stays where it is made. */
class RELOCO_POINTER lms_verifier {
public:
  static constexpr std::uint32_t max_levels = 8;

  /** @brief With an HSS public key and an HSS signature, both as in RFC 8554. What is wrong with them, `finish`
   * says. */
  lms_verifier(span<const std::byte> key RELOCO_LIFETIMEBOUND,
               span<const std::byte> signature_bytes RELOCO_LIFETIMEBOUND) noexcept
      : lms_verifier(key, signature_bytes, true) {}
  /** @brief With an LMS public key and an LMS signature, without the levels of HSS. */
  [[nodiscard]] static lms_verifier bare(span<const std::byte> key RELOCO_LIFETIMEBOUND,
                                         span<const std::byte> signature_bytes RELOCO_LIFETIMEBOUND) noexcept {
    return lms_verifier(key, signature_bytes, false);
  }
  lms_verifier(const lms_verifier &) = delete;
  lms_verifier &operator=(const lms_verifier &) = delete;
  ~lms_verifier() = default;

  /** @brief Adds @p data to the message. Not after `finish`. */
  lms_verifier &update(span<const std::byte> data) & noexcept RELOCO_LIFETIMEBOUND {
    message_.update(data);
    return *this;
  }
  /**
   * @brief Whether the owner of the key signed the message, once: `security_violation` if not, `bad_message` if key or
   * signature are damaged or do not belong together, `unsupported_operation` for SHAKE and what is unknown.
   */
  [[nodiscard]] result<void> finish() & noexcept {
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest digest, message_.finish());
    if (!opened_) {
      return reloco::unexpected(opened_.error());
    }
    byte_reader rest(signatures_);
    detail::lms::public_key key = key_;
    for (std::uint32_t i = 1; i < levels_; ++i) {
      RELOCO_ASSIGN_OR_RETURN(const auto s, detail::lms::read_signature(rest, key.tree, key.ots));
      RELOCO_ASSIGN_OR_RETURN(const auto next, detail::lms::read_key(rest));
      RELOCO_RETURN_IF_ERROR(detail::lms::check_key(key, s, next.whole));
      key = next;
    }
    RELOCO_ASSIGN_OR_RETURN(const auto last, detail::lms::read_signature(rest, key.tree, key.ots));
    return detail::lms::check(key, last, digest);
  }

private:
  lms_verifier(span<const std::byte> key RELOCO_LIFETIMEBOUND,
               span<const std::byte> signature_bytes RELOCO_LIFETIMEBOUND, bool levels) noexcept
      : key_(), signatures_(signature_bytes), opened_(open(key, levels)) {}

  /** @brief Reads all of it, and begins with the message at the last level. */
  [[nodiscard]] result<void> open(span<const std::byte> key RELOCO_LIFETIME_CAPTURE_BY_THIS, bool levels) noexcept {
    byte_reader key_in(key);
    byte_reader in(signatures_);
    if (levels) {
      const auto n = key_in.try_read_be<std::uint32_t>();
      const auto more = in.try_read_be<std::uint32_t>();
      if (!n || !more || *n < 1 || *n > max_levels || *more != *n - 1) {
        return reloco::unexpected(error::bad_message);
      }
      levels_ = *n;
      signatures_ = signatures_.subspan(4);
    }
    const auto first = detail::lms::read_key(key_in);
    if (!first || !key_in.at_end()) {
      return reloco::unexpected(first ? error::bad_message : why(first.error()));
    }
    key_ = *first;
    detail::lms::public_key k = key_;
    for (std::uint32_t i = 1;; ++i) {
      const auto s = detail::lms::read_signature(in, k.tree, k.ots);
      if (!s) {
        return reloco::unexpected(why(s.error()));
      }
      if (i == levels_) {
        detail::lms::begin_message(message_, k, *s);
        break;
      }
      const auto next = detail::lms::read_key(in);
      if (!next) {
        return reloco::unexpected(why(next.error()));
      }
      k = *next;
    }
    if (!in.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return {};
  }
  [[nodiscard]] static error why(error e) noexcept {
    return e == error::unsupported_operation ? e : error::bad_message; // a signature that ends early
  }

  detail::lms::public_key key_;
  span<const std::byte> signatures_;
  std::uint32_t levels_{1};
  sha256_hasher message_{};
  result<void> opened_;
};

/** @brief Whether @p signature_bytes is an HSS signature of @p message by the owner of @p key; see `lms_verifier`. */
[[nodiscard]] inline result<void> lms_verify(span<const std::byte> key, span<const std::byte> message,
                                             span<const std::byte> signature_bytes) noexcept {
  lms_verifier v(key, signature_bytes);
  return v.update(message).finish();
}

} // namespace reloco
