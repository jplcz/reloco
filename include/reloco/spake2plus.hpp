// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file spake2plus.hpp
 * @brief SPAKE2+ (RFC 9383, and the draft that Matter has): two devices that know the same short code, such as the one
 * on a label, get a strong common key from it. Whoever listens learns nothing about the code, and whoever plays one
 * side can try one code per connection, but none afterwards at home.
 *
 * @code
 * // in the factory or at the first setup: the device keeps a record, from which the code cannot be read
 * RELOCO_ASSIGN_OR_RETURN(const auto key, reloco::spake2plus_key::from_password(code, salt, 10000));
 * RELOCO_ASSIGN_OR_RETURN(const reloco::spake2plus_record record, key.record());
 *
 * // the one who types the code               // the device
 * spake2plus_prover p(key, names, random);    spake2plus_verifier v(record, names, random);
 * auto x = p.begin();            // ---> x
 *                                             auto r = v.answer(x);           // <--- r.share, r.proof
 * auto mine = p.finish(r.share, r.proof);     // ---> mine
 *                                             auto ok = v.finish(mine);
 * p.shared_key();                             v.shared_key();                  // the same 32 bytes
 * @endcode
 *
 * - @p names says what the connection is for and who is on it. Both sides must say the same, or they do not agree.
 * - @p random is 40 bytes from a source fit for keys (`posix/entropy.hpp`, a hardware generator), new ones each time.
 * - A wrong code, another name or a changed message is `security_violation`, and the object is of no more use.
 * - **Count the failures**: a device lets somebody try only a few times (Matter: 20), or a code of eight digits is soon
 *   found. This does not count.
 * - Whoever steals the record can play the device, and can try codes at home as fast as PBKDF2 lets them, but cannot
 *   play the other side before the code is found. Take as many iterations as the slower side can bear.
 * - Derive the keys that you use from the shared key (`hkdf.hpp`), one for each direction.
 *
 * For Matter, say `spake2plus_schedule::matter`: it took the draft, whose shared key has 16 bytes. Its password is the
 * setup passcode as four bytes, lowest first; its names are empty; its context is the SHA-256 of "CHIP PAKE V1
 * Commissioning" and the two messages before.
 *
 * P-256, SHA-256, HKDF and HMAC; points as in `signature.hpp` (4, x, y). The library is chosen as for `digest.hpp`,
 * whose table has the macros. There is no code of reloco's own for the curve, so this needs one of: OpenSSL, Mbed TLS 2
 * or 3, Botan 3.12, wolfSSL with `WOLFSSL_PUBLIC_MP`, libgcrypt. With another it does not compile, if it is used.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/ec_engine.hpp"
#include "detail/crypto/pk_secret.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hkdf.hpp"
#include "lifetime.hpp"
#include "password.hpp"
#include "secret.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief Whether the crypto library that was chosen can do this. */
inline constexpr bool spake2plus_is_available = detail::ec_engine::available;

using spake2plus_share = array<std::byte, detail::ec_point_size>; ///< What each side sends first.
using spake2plus_proof = sha256_digest;                           ///< That a side got the same key.
/** @brief What the device keeps: a number made from the code, and a point. Keep it secret. */
using spake2plus_record = secret<array<std::byte, detail::ec_scalar_size + detail::ec_point_size>>;

inline constexpr std::size_t spake2plus_random_size = 40;   ///< Of what each side takes from a generator.
inline constexpr std::size_t spake2plus_material_size = 80; ///< Of what a key is made from.

/** @brief How the keys are made from what both sides have. */
enum class spake2plus_schedule : std::uint8_t {
  rfc9383, ///< A shared key of 32 bytes.
  matter,  ///< As draft-bar-cfrg-spake2plus-02: a shared key of 16 bytes.
};

/** @brief What both sides must agree on. */
struct RELOCO_POINTER spake2plus_names {
  span<const std::byte> context{};  ///< The protocol and its version, and what was said before.
  span<const std::byte> prover{};   ///< Who knows the code; may be empty.
  span<const std::byte> verifier{}; ///< Who has the record; may be empty.
  spake2plus_schedule schedule{spake2plus_schedule::rfc9383};
};

namespace detail {

using ec_point = array<std::byte, ec_point_size>;
using ec_scalar = array<std::byte, ec_scalar_size>;

/** @brief The point that generates the curve. */
inline constexpr array<std::uint8_t, ec_point_size> p256_generator{
    0x04, 0x6B, 0x17, 0xD1, 0xF2, 0xE1, 0x2C, 0x42, 0x47, 0xF8, 0xBC, 0xE6, 0xE5, 0x63, 0xA4, 0x40, 0xF2,
    0x77, 0x03, 0x7D, 0x81, 0x2D, 0xEB, 0x33, 0xA0, 0xF4, 0xA1, 0x39, 0x45, 0xD8, 0x98, 0xC2, 0x96, 0x4F,
    0xE3, 0x42, 0xE2, 0xFE, 0x1A, 0x7F, 0x9B, 0x8E, 0xE7, 0xEB, 0x4A, 0x7C, 0x0F, 0x9E, 0x16, 0x2B, 0xCE,
    0x33, 0x57, 0x6B, 0x31, 0x5E, 0xCE, 0xCB, 0xB6, 0x40, 0x68, 0x37, 0xBF, 0x51, 0xF5};
/** @brief M and N of RFC 9383, section 4: points of which nobody knows how often the generator they are. */
inline constexpr array<std::uint8_t, ec_point_size> spake2plus_m{
    0x04, 0x88, 0x6E, 0x2F, 0x97, 0xAC, 0xE4, 0x6E, 0x55, 0xBA, 0x9D, 0xD7, 0x24, 0x25, 0x79, 0xF2, 0x99,
    0x3B, 0x64, 0xE1, 0x6E, 0xF3, 0xDC, 0xAB, 0x95, 0xAF, 0xD4, 0x97, 0x33, 0x3D, 0x8F, 0xA1, 0x2F, 0x5F,
    0xF3, 0x55, 0x16, 0x3E, 0x43, 0xCE, 0x22, 0x4E, 0x0B, 0x0E, 0x65, 0xFF, 0x02, 0xAC, 0x8E, 0x5C, 0x7B,
    0xE0, 0x94, 0x19, 0xC7, 0x85, 0xE0, 0xCA, 0x54, 0x7D, 0x55, 0xA1, 0x2E, 0x2D, 0x20};
inline constexpr array<std::uint8_t, ec_point_size> spake2plus_n{
    0x04, 0xD8, 0xBB, 0xD6, 0xC6, 0x39, 0xC6, 0x29, 0x37, 0xB0, 0x4D, 0x99, 0x7F, 0x38, 0xC3, 0x77, 0x07,
    0x19, 0xC6, 0x29, 0xD7, 0x01, 0x4D, 0x49, 0xA2, 0x4B, 0x4F, 0x98, 0xBA, 0xA1, 0x29, 0x2B, 0x49, 0x07,
    0xD6, 0x0A, 0xA6, 0xBF, 0xAD, 0xE4, 0x50, 0x08, 0xA6, 0x36, 0x33, 0x7F, 0x51, 0x68, 0xC6, 0x4D, 0x9B,
    0xD3, 0x60, 0x34, 0x80, 0x8C, 0xD5, 0x64, 0x49, 0x0B, 0x1E, 0x65, 0x6E, 0xDB, 0xE7};

/** @brief The order of the curve, its lowest 32 bits first. */
inline constexpr array<std::uint32_t, 8> p256_order_words{0xFC632551U, 0xF3B9CAC2U, 0xA7179E84U, 0xBCE6FAADU,
                                                          0xFFFFFFFFU, 0xFFFFFFFFU, 0x00000000U, 0xFFFFFFFFU};

/**
 * @brief The remainder of a number of 40 bytes by the order of the curve, bit by bit, in a time that does not depend on
 * it. 64 bits more than the order has make every remainder as likely as any other, but for one part in 2^64.
 */
inline void p256_reduce(span<const std::byte> in, ec_scalar &out) noexcept {
  array<std::uint32_t, 8> value{};
  array<std::uint32_t, 8> less{};
  for (const std::byte b : in) {
    for (unsigned bit = 8; bit-- != 0;) {
      std::uint64_t carry = (std::to_integer<std::uint64_t>(b) >> bit) & 1U;
      for (std::uint32_t &word : value) { // twice, and the next bit
        carry |= std::uint64_t{word} << 1U;
        word = static_cast<std::uint32_t>(carry);
        carry >>= 32U;
      }
      std::uint64_t borrow = 0;
      for (std::size_t i = 0; i < value.size(); ++i) {
        const std::uint64_t d = std::uint64_t{value[i]} - p256_order_words[i] - borrow;
        less[i] = static_cast<std::uint32_t>(d);
        borrow = ct_hide(d >> 63U);
      }
      const ct_bool fits = ct_bool(carry != 0) | ct_bool(borrow == 0);
      for (std::size_t i = 0; i < value.size(); ++i) {
        value[i] = ct_select(fits, less[i], value[i]);
      }
    }
  }
  for (std::size_t i = 0; i < out.size(); ++i) {
    out[out.size() - 1U - i] = static_cast<std::byte>(value[i / 4U] >> (i % 4U * 8U));
  }
  secure_wipe(value);
  secure_wipe(less);
}
/** @brief The order less @p in, which is from 1 to the order less 1. */
inline void p256_negate(span<const std::byte> in, ec_scalar &out) noexcept {
  std::uint32_t borrow = 0;
  for (std::size_t i = out.size(); i-- != 0;) {
    const std::uint32_t d = std::uint32_t{p256_order[i]} - std::to_integer<std::uint32_t>(in[i]) - borrow;
    out[i] = static_cast<std::byte>(d);
    borrow = (d >> 8U) & 1U;
  }
}

/** @brief `out = scalar * point + other`. */
template <typename Engine>
[[nodiscard]] bool ec_multiply_add(span<const std::byte> scalar, span<const std::byte> point,
                                   span<const std::byte> other, ec_point &out) noexcept {
  Engine engine;
  ec_point product{};
  const bool good =
      engine.multiply(scalar, point, product.as_span()) && engine.add(product.as_span(), other, out.as_span());
  secure_wipe(product);
  return good;
}
template <typename Engine>
[[nodiscard]] bool ec_multiply(span<const std::byte> scalar, span<const std::byte> point, ec_point &out) noexcept {
  Engine engine;
  return engine.multiply(scalar, point, out.as_span());
}

/** @brief What both sides do in the same way: the transcript, and the keys from it. */
class spake2plus_common {
public:
  explicit spake2plus_common(const spake2plus_names &names) noexcept : schedule_(names.schedule) {
    put(names.context);
    put(names.prover);
    put(names.verifier);
    put(span<const std::uint8_t>(spake2plus_m).as_bytes());
    put(span<const std::uint8_t>(spake2plus_n).as_bytes());
  }
  spake2plus_common(const spake2plus_common &) = delete;
  spake2plus_common &operator=(const spake2plus_common &) = delete;
  ~spake2plus_common() {
    secure_wipe(shared_);
    secure_wipe(confirm_);
  }

  void put(span<const std::byte> part) noexcept {
    array<std::byte, 8> size{};
    std::uint64_t rest = part.size();
    for (std::byte &b : size) {
      b = static_cast<std::byte>(rest);
      rest >>= 8U;
    }
    transcript_.update(size.as_span()).update(part);
  }
  /** @brief After both shares, Z, V and w0. */
  [[nodiscard]] result<void> conclude() noexcept {
    auto whole = transcript_.finish();
    if (!whole) {
      return reloco::unexpected(whole.error());
    }
    result<void> made;
    if (schedule_ == spake2plus_schedule::matter) { // its first half for the proofs, and the other is the key
      made = expand(whole->as_span().first(half));
      shared_.as_span().first(half).copy_from(whole->as_span().subspan(half));
    } else {
      made = expand(whole->as_span());
      if (made) {
        made = hkdf_sha256({}, whole->as_span(), string_view("SharedKey").as_bytes(), shared_.as_span());
      }
    }
    secure_wipe(*whole);
    return made;
  }
  /** @brief What the prover sends to show that it has the key, for the share of the other side. */
  [[nodiscard]] result<spake2plus_proof> prover_proof(const spake2plus_share &theirs) const noexcept {
    return hmac_sha256(confirm_.as_span().first(key_size()), theirs.as_span());
  }
  [[nodiscard]] result<spake2plus_proof> verifier_proof(const spake2plus_share &theirs) const noexcept {
    return hmac_sha256(confirm_.as_span().subspan(key_size(), key_size()), theirs.as_span());
  }
  [[nodiscard]] span<const std::byte> shared_key() const noexcept RELOCO_LIFETIMEBOUND {
    return shared_.as_span().first(key_size());
  }

private:
  static constexpr std::size_t half = 16;

  [[nodiscard]] std::size_t key_size() const noexcept { return schedule_ == spake2plus_schedule::matter ? half : 32U; }
  [[nodiscard]] result<void> expand(span<const std::byte> key) noexcept {
    return hkdf_sha256({}, key, string_view("ConfirmationKeys").as_bytes(), confirm_.as_span().first(2U * key_size()));
  }

  sha256_hasher transcript_;
  array<std::byte, 64> confirm_{};
  array<std::byte, 32> shared_{};
  spake2plus_schedule schedule_;
};

/** @brief Where a side is. */
enum class spake2plus_stage : std::uint8_t { fresh, waits, done, broken };

/** @brief See `spake2plus_key`. */
template <typename Engine> class spake2plus_key_of {
  static_assert(Engine::available,
                "SPAKE2+ needs a crypto library that calculates with points of P-256: see spake2plus.hpp");

public:
  /**
   * @brief From what a function for passwords gave, of `spake2plus_material_size` bytes: two numbers, whose remainders
   * by the order of the curve are w0 and w1. RFC 9383, section 3.2, has scrypt or Argon2 for that. `invalid_argument`
   * if a remainder is 0, which does not happen by chance, or the size is wrong.
   */
  [[nodiscard]] static result<spake2plus_key_of> from_material(span<const std::byte> material) noexcept {
    if (material.size() != spake2plus_material_size) {
      return reloco::unexpected(error::invalid_argument);
    }
    spake2plus_key_of made;
    p256_reduce(material.first(spake2plus_material_size / 2U), made.w0_.expose_mut());
    p256_reduce(material.subspan(spake2plus_material_size / 2U), made.w1_.expose_mut());
    if (!is_ecdsa_secret(made.w0(), p256_order) || !is_ecdsa_secret(made.w1(), p256_order)) {
      return reloco::unexpected(error::invalid_argument);
    }
    return made;
  }
  /** @brief By PBKDF2 with SHA-256, as Matter does it. The salt is no secret, but another one for each device. */
  [[nodiscard]] static result<spake2plus_key_of>
  from_password(span<const std::byte> password, span<const std::byte> salt, std::uint32_t iterations) noexcept {
    array<std::byte, spake2plus_material_size> material{};
    const auto r = pbkdf2_sha256(password, salt, iterations, material.as_span());
    if (!r) {
      return reloco::unexpected(r.error());
    }
    auto made = from_material(material.as_span());
    secure_wipe(material);
    return made;
  }

  /** @brief What the device gets. */
  [[nodiscard]] result<spake2plus_record> record() const noexcept {
    spake2plus_record made;
    auto &bytes = made.expose_mut();
    ec_point point{};
    if (!ec_multiply<Engine>(w1(), span<const std::uint8_t>(p256_generator).as_bytes(), point)) {
      return reloco::unexpected(error::unsupported_operation);
    }
    bytes.as_span().first(ec_scalar_size).copy_from(w0());
    bytes.as_span().subspan(ec_scalar_size).copy_from(point.as_span());
    secure_wipe(point);
    return made;
  }

  [[nodiscard]] span<const std::byte> w0() const noexcept RELOCO_LIFETIMEBOUND { return w0_.expose().as_span(); }
  [[nodiscard]] span<const std::byte> w1() const noexcept RELOCO_LIFETIMEBOUND { return w1_.expose().as_span(); }

private:
  spake2plus_key_of() noexcept = default;

  secret<ec_scalar> w0_;
  secret<ec_scalar> w1_;
};

/** @brief See `spake2plus_prover`. */
template <typename Engine> class spake2plus_prover_of {
  static_assert(Engine::available,
                "SPAKE2+ needs a crypto library that calculates with points of P-256: see spake2plus.hpp");

public:
  /** @brief Copies what it needs of all three. @p random has `spake2plus_random_size` bytes. */
  spake2plus_prover_of(const spake2plus_key_of<Engine> &key, const spake2plus_names &names,
                       span<const std::byte> random) noexcept
      : common_(names) {
    RELOCO_ASSERT(random.size() == spake2plus_random_size, "spake2plus: wrong size of random bytes");
    w0_.expose_mut().as_span().copy_from(key.w0());
    w1_.expose_mut().as_span().copy_from(key.w1());
    p256_reduce(random, x_.expose_mut());
  }

  /** @brief The first message. */
  [[nodiscard]] result<spake2plus_share> begin() noexcept {
    if (stage_ != spake2plus_stage::fresh) {
      return reloco::unexpected(error::invalid_state);
    }
    stage_ = spake2plus_stage::broken;
    const auto x = x_.expose().as_span();
    ec_point blind{};
    if (!is_ecdsa_secret(x, p256_order)) {
      return reloco::unexpected(error::invalid_argument);
    }
    const bool good =
        ec_multiply<Engine>(w0_.expose().as_span(), span<const std::uint8_t>(spake2plus_m).as_bytes(), blind) &&
        ec_multiply_add<Engine>(x, span<const std::uint8_t>(p256_generator).as_bytes(), blind.as_span(), share_);
    secure_wipe(blind);
    if (!good) {
      return reloco::unexpected(error::unsupported_operation);
    }
    stage_ = spake2plus_stage::waits;
    return share_;
  }
  /** @brief The last message, for the answer of the device. `security_violation` if that does not know the code. */
  [[nodiscard]] result<spake2plus_proof> finish(const spake2plus_share &theirs,
                                                const spake2plus_proof &proof) noexcept {
    if (stage_ != spake2plus_stage::waits) {
      return reloco::unexpected(error::invalid_state);
    }
    stage_ = spake2plus_stage::broken;
    common_.put(share_.as_span());
    common_.put(theirs.as_span());
    secret<ec_scalar> minus;
    secret<ec_point> blind;
    secret<ec_point> point; // theirs without what hides it
    p256_negate(w0_.expose().as_span(), minus.expose_mut());
    Engine engine;
    if (!engine.multiply(minus.expose().as_span(), span<const std::uint8_t>(spake2plus_n).as_bytes(),
                         blind.expose_mut().as_span()) ||
        !engine.add(theirs.as_span(), blind.expose().as_span(), point.expose_mut().as_span())) {
      return reloco::unexpected(error::security_violation);
    }
    if (!put_product(engine, x_, point, common_) || !put_product(engine, w1_, point, common_)) {
      return reloco::unexpected(error::security_violation);
    }
    common_.put(w0_.expose().as_span());
    RELOCO_RETURN_IF_ERROR(common_.conclude());
    RELOCO_ASSIGN_OR_RETURN(const spake2plus_proof expected, common_.verifier_proof(share_));
    if (!ct_eq(expected.as_span(), proof.as_span()).declassify()) {
      return reloco::unexpected(error::security_violation);
    }
    RELOCO_ASSIGN_OR_RETURN(const spake2plus_proof mine, common_.prover_proof(theirs));
    stage_ = spake2plus_stage::done;
    return mine;
  }
  /** @brief After `finish`; else empty. */
  [[nodiscard]] span<const std::byte> shared_key() const noexcept RELOCO_LIFETIMEBOUND {
    return stage_ == spake2plus_stage::done ? common_.shared_key() : span<const std::byte>();
  }

private:
  /** @brief Z and V of the transcript: @p point so many times. */
  [[nodiscard]] static bool put_product(Engine &engine, const secret<ec_scalar> &times, const secret<ec_point> &point,
                                        spake2plus_common &common) noexcept {
    secret<ec_point> product;
    const bool good =
        engine.multiply(times.expose().as_span(), point.expose().as_span(), product.expose_mut().as_span());
    if (good) {
      common.put(product.expose().as_span());
    }
    return good;
  }

  spake2plus_common common_;
  secret<ec_scalar> w0_;
  secret<ec_scalar> w1_;
  secret<ec_scalar> x_;
  spake2plus_share share_{};
  spake2plus_stage stage_{spake2plus_stage::fresh};
};

/** @brief See `spake2plus_verifier`. */
template <typename Engine> class spake2plus_verifier_of {
  static_assert(Engine::available,
                "SPAKE2+ needs a crypto library that calculates with points of P-256: see spake2plus.hpp");

public:
  /** @brief What the device answers. */
  struct reply {
    spake2plus_share share{};
    spake2plus_proof proof{};
  };

  /** @brief Copies what it needs of all three. @p random has `spake2plus_random_size` bytes. */
  spake2plus_verifier_of(const spake2plus_record &record, const spake2plus_names &names,
                         span<const std::byte> random) noexcept
      : common_(names), record_(record.clone()) {
    RELOCO_ASSERT(random.size() == spake2plus_random_size, "spake2plus: wrong size of random bytes");
    p256_reduce(random, y_.expose_mut());
  }

  /** @brief For the first message. `security_violation` if that is no point; `invalid_argument` if the record is none.
   * A wrong code shows only in `finish`. */
  [[nodiscard]] result<reply> answer(const spake2plus_share &theirs) noexcept {
    if (stage_ != spake2plus_stage::fresh) {
      return reloco::unexpected(error::invalid_state);
    }
    stage_ = spake2plus_stage::broken;
    const span<const std::byte> w0 = record_.expose().as_span().first(ec_scalar_size);
    const span<const std::byte> registered = record_.expose().as_span().subspan(ec_scalar_size);
    const span<const std::byte> y = y_.expose().as_span();
    if (!is_ecdsa_secret(w0, p256_order) || !is_ecdsa_secret(y, p256_order)) {
      return reloco::unexpected(error::invalid_argument);
    }
    reply made;
    secret<ec_scalar> minus;
    secret<ec_point> z;
    secret<ec_point> v;
    secret<ec_point> blind;
    p256_negate(w0, minus.expose_mut());
    if (!ec_multiply<Engine>(y, registered, v.expose_mut())) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (!ec_multiply<Engine>(w0, span<const std::uint8_t>(spake2plus_n).as_bytes(), blind.expose_mut()) ||
        !ec_multiply_add<Engine>(y, span<const std::uint8_t>(p256_generator).as_bytes(), blind.expose().as_span(),
                                 made.share)) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (!ec_multiply_add<Engine>(minus.expose().as_span(), span<const std::uint8_t>(spake2plus_m).as_bytes(),
                                 theirs.as_span(), blind.expose_mut()) ||
        !ec_multiply<Engine>(y, blind.expose().as_span(), z.expose_mut())) {
      return reloco::unexpected(error::security_violation);
    }
    common_.put(theirs.as_span());
    common_.put(made.share.as_span());
    common_.put(z.expose().as_span());
    common_.put(v.expose().as_span());
    common_.put(w0);
    RELOCO_RETURN_IF_ERROR(common_.conclude());
    RELOCO_ASSIGN_OR_RETURN(made.proof, common_.verifier_proof(theirs));
    RELOCO_ASSIGN_OR_RETURN(expected_, common_.prover_proof(made.share));
    stage_ = spake2plus_stage::waits;
    return made;
  }
  /** @brief For the last message. `security_violation` if the other side does not know the code: count that. Until this
   * is good, send nothing that the other side should not have. */
  [[nodiscard]] result<void> finish(const spake2plus_proof &proof) noexcept {
    if (stage_ != spake2plus_stage::waits) {
      return reloco::unexpected(error::invalid_state);
    }
    const bool good = ct_eq(expected_.as_span(), proof.as_span()).declassify();
    stage_ = good ? spake2plus_stage::done : spake2plus_stage::broken;
    if (!good) {
      return reloco::unexpected(error::security_violation);
    }
    return {};
  }
  /** @brief After `finish`; else empty. */
  [[nodiscard]] span<const std::byte> shared_key() const noexcept RELOCO_LIFETIMEBOUND {
    return stage_ == spake2plus_stage::done ? common_.shared_key() : span<const std::byte>();
  }

private:
  spake2plus_common common_;
  spake2plus_record record_;
  secret<ec_scalar> y_;
  spake2plus_proof expected_{};
  spake2plus_stage stage_{spake2plus_stage::fresh};
};

} // namespace detail

/** @brief What the code becomes for the side that knows it. See the file comment. */
using spake2plus_key = detail::spake2plus_key_of<detail::ec_engine>;
/** @brief The side that knows the code, for one connection. It stays where it is made. */
using spake2plus_prover = detail::spake2plus_prover_of<detail::ec_engine>;
/** @brief The side that has the record, for one connection. It stays where it is made. */
using spake2plus_verifier = detail::spake2plus_verifier_of<detail::ec_engine>;

} // namespace reloco
