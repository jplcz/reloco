// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

/** @file tpm2.hpp
 * @brief Talks to a TPM 2.0: secrets that only this machine in this state gives back, keys that never leave the chip,
 * quotes, measurements (PCRs) and its non-volatile memory. Without I/O of its own and without allocation.
 *
 * @code
 * auto tpm = reloco::tpm2::client(transport, work, seed);       // transport(command, room) -> result<size_t>
 *
 * auto storage = tpm.create_primary(tpm2::owner, tpm2::auth::password({}), tpm2::key_template::storage());
 * tpm2::policy when;                                            // only while PCRs 0, 2 and 7 are as they are now
 * when.pcr(tpm2::pcr_set{0, 2, 7}, digest_of_these);
 * auto t = tpm2::key_template::sealed(when.digest());
 * auto blob = tpm.create(storage->who, tpm2::auth::password({}), t, {}, disk_key, room);   // keep it anywhere
 *
 * auto loaded = tpm.load(storage->who, tpm2::auth::password({}), blob);
 * auto s = tpm.start_policy();
 * tpm.policy_pcr(*s, tpm2::pcr_set{0, 2, 7});
 * auto secret = tpm.unseal(*loaded, tpm2::auth::by(*s), out);
 * tpm.flush(s->handle());
 * tpm.flush(loaded->handle);                                    // it has room for about three objects and sessions
 * @endcode
 *
 * The transport is a callable: `result<std::size_t>(span<const std::byte> command, span<std::byte> response)`. On Linux
 * it writes to `/dev/tpmrm0` and reads the answer; on a small device it drives the chip by SPI or I2C.
 *
 * - `work` holds a command in its first half and the answer in the other: 4096 bytes do for everything here, 2048 for
 *   all but the largest blobs. What was secret in it is wiped after each call.
 * - `seed` is 32 random bytes (`posix/entropy.hpp`): the nonces of sessions are made from it. Never use one twice.
 * - A failed call gives an `error`; `last_code()` has the TPM's own answer, which says more.
 * - Whoever listens on the wires between the TPM and the processor reads passwords and unsealed secrets. A session from
 *   `start_session` or `start_policy` that is *bound* to something with a password proves that both sides know it
 *   without sending it, and hides secrets (`hide`). That is only as good as the password: somebody who listened can try
 *   guesses at home. Sessions salted with a key of the TPM are not supported.
 * - Repeated wrong passwords lock the TPM's keys for a while (`busy`, code 0x921), except where `no_lockout` is set.
 *
 * Names and digests are SHA-256, and keys are on the curve P-256: what every TPM 2.0 has.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code makes the digests of sessions and policies. It is NOT
 * meant for security: nobody reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper
 * crypto library instead of that fallback (`digest.hpp`).
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "saturating.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>

namespace reloco::tpm2 {

/** @brief The hierarchies and other things that are always there. */
inline constexpr std::uint32_t owner = 0x40000001;
inline constexpr std::uint32_t null_hierarchy = 0x40000007;
inline constexpr std::uint32_t lockout = 0x4000000A;
inline constexpr std::uint32_t endorsement = 0x4000000B;
inline constexpr std::uint32_t platform = 0x4000000C;

/** @brief Commands, for `policy::command`. */
enum class command : std::uint32_t {
  evict_control = 0x120,
  undefine_space = 0x122,
  clear = 0x126,
  hierarchy_change_auth = 0x129,
  define_space = 0x12A,
  create_primary = 0x131,
  nv_increment = 0x134,
  nv_write = 0x137,
  lockout_reset = 0x139,
  pcr_reset = 0x13D,
  self_test = 0x143,
  startup = 0x144,
  shutdown = 0x145,
  stir_random = 0x146,
  nv_read = 0x14E,
  create = 0x153,
  load = 0x157,
  quote = 0x158,
  sign = 0x15D,
  unseal = 0x15E,
  flush_context = 0x165,
  nv_read_public = 0x169,
  policy_auth_value = 0x16B,
  policy_command_code = 0x16C,
  policy_or = 0x171,
  read_public = 0x173,
  start_auth_session = 0x176,
  get_capability = 0x17A,
  get_random = 0x17B,
  pcr_read = 0x17E,
  policy_pcr = 0x17F,
  policy_restart = 0x180,
  pcr_extend = 0x182,
  policy_get_digest = 0x189,
  policy_password = 0x18C,
};

/** @brief Some of the measurement registers 0 to 23. */
class pcr_set {
public:
  constexpr pcr_set() noexcept = default;
  constexpr pcr_set(std::initializer_list<unsigned> list) noexcept {
    for (const unsigned n : list) {
      add(n);
    }
  }
  constexpr void add(unsigned n) noexcept { bits_ |= n < 24 ? 1U << n : 0U; }
  [[nodiscard]] constexpr bool has(unsigned n) const noexcept { return n < 24 && (bits_ >> n & 1U) != 0; }
  [[nodiscard]] constexpr bool empty() const noexcept { return bits_ == 0; }
  /** @brief Bit N is register N. */
  [[nodiscard]] constexpr std::uint32_t bits() const noexcept { return bits_; }
  [[nodiscard]] static constexpr pcr_set of_bits(std::uint32_t bits) noexcept {
    pcr_set s;
    s.bits_ = bits & 0xFFFFFFU;
    return s;
  }
  friend constexpr bool operator==(pcr_set a, pcr_set b) noexcept { return a.bits_ == b.bits_; }
  friend constexpr bool operator!=(pcr_set a, pcr_set b) noexcept { return a.bits_ != b.bits_; }

private:
  std::uint32_t bits_{0};
};

/** @brief What an answer of a TPM means here. */
[[nodiscard]] constexpr error error_of(std::uint32_t code) noexcept {
  if ((code & 0x80U) != 0) { // about a handle, a session or a parameter, whose number is in the other bits
    switch (code & 0x3FU) {
    case 0x0E: // authorization failed
    case 0x10: // physical presence
    case 0x1D: // policy failed
    case 0x22: // wrong authorization
    case 0x23: // expired
    case 0x24: // not the command of the policy
      return error::permission_denied;
    case 0x0B:
      return error::not_found;
    case 0x1F: // it is not from this TPM, or was changed
    case 0x1B:
      return error::security_violation;
    default:
      return error::invalid_argument;
    }
  }
  switch (code) {
  case 0x100:
    return error::not_initialized;
  case 0x101:
    return error::io_error;
  case 0x120:
  case 0x143:
    return error::unsupported_operation;
  case 0x125:
  case 0x12F:
  case 0x148:
  case 0x149:
    return error::permission_denied;
  case 0x128:
    return error::invalid_state;
  case 0x146:
    return error::out_of_range;
  case 0x14A:
    return error::not_initialized;
  case 0x14B:
    return error::no_space;
  case 0x14C:
    return error::already_exists;
  case 0x902:
  case 0x903:
  case 0x904:
  case 0x905:
  case 0x906:
    return error::resource_exhausted;
  case 0x908:
  case 0x90A:
  case 0x922:
    return error::try_again;
  case 0x909:
    return error::operation_canceled;
  case 0x920:
  case 0x921:
  case 0x923:
    return error::busy;
  default:
    return code >= 0x910 && code <= 0x916 ? error::not_found : error::protocol_error;
  }
}

namespace detail {

/** @brief Writes numbers with the high byte first. Once something does not fit, `good()` is false. */
class RELOCO_POINTER writer {
public:
  explicit writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  [[nodiscard]] std::size_t size() const noexcept { return at_; }
  [[nodiscard]] bool good() const noexcept { return good_; }

  void raw(span<const std::byte> b) noexcept {
    if (!good_ || out_.size() - at_ < b.size()) {
      good_ = false;
      return;
    }
    out_.subspan(at_).first(b.size()).copy_from(b);
    at_ += b.size();
  }
  void u8(std::uint8_t v) noexcept {
    const array<std::byte, 1> b{static_cast<std::byte>(v)};
    raw(b.as_span());
  }
  void u16(std::uint16_t v) noexcept {
    u8(static_cast<std::uint8_t>(v >> 8U));
    u8(static_cast<std::uint8_t>(v & 0xFFU));
  }
  void u32(std::uint32_t v) noexcept {
    u16(static_cast<std::uint16_t>(v >> 16U));
    u16(static_cast<std::uint16_t>(v & 0xFFFFU));
  }
  /** @brief Bytes after their count. */
  void sized(span<const std::byte> b) noexcept {
    good_ = good_ && b.size() <= 0xFFFF;
    u16(static_cast<std::uint16_t>(b.size() & 0xFFFFU));
    raw(b);
  }
  void skip(std::size_t n) noexcept {
    if (!good_ || out_.size() - at_ < n) {
      good_ = false;
      return;
    }
    at_ += n;
  }
  /** @brief Leaves room for a count of two bytes; `end` fills it in. */
  [[nodiscard]] std::size_t begin() noexcept {
    u16(0);
    return at_;
  }
  void end(std::size_t from) noexcept {
    if (!good_ || from < 2 || from > at_ || at_ - from > 0xFFFF) {
      good_ = false;
      return;
    }
    writer w(out_.subspan(from - 2U).first(2));
    w.u16(static_cast<std::uint16_t>(at_ - from));
  }
  void pcrs(pcr_set s) noexcept {
    u32(1);
    u16(0x000B);
    u8(3);
    u8(static_cast<std::uint8_t>(s.bits() & 0xFFU));
    u8(static_cast<std::uint8_t>(s.bits() >> 8U & 0xFFU));
    u8(static_cast<std::uint8_t>(s.bits() >> 16U & 0xFFU));
  }

private:
  span<std::byte> out_;
  std::size_t at_{0};
  bool good_{true};
};

/** @brief Reads them. After the end everything is 0 and `good()` is false. */
class RELOCO_POINTER reader {
public:
  constexpr reader() noexcept = default;
  explicit reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  [[nodiscard]] bool good() const noexcept { return good_; }
  [[nodiscard]] bool at_end() const noexcept { return good_ && rest_.empty(); }
  [[nodiscard]] span<const std::byte> rest() const noexcept { return rest_; }

  [[nodiscard]] span<const std::byte> raw(std::size_t n) noexcept {
    if (!good_ || rest_.size() < n) {
      good_ = false;
      return {};
    }
    const span<const std::byte> b = rest_.first(n);
    rest_ = rest_.subspan(n);
    return b;
  }
  [[nodiscard]] std::uint64_t number(std::size_t n) noexcept {
    std::uint64_t v = 0;
    for (const std::byte b : raw(n)) {
      v = v << 8U | std::to_integer<std::uint64_t>(b);
    }
    return v;
  }
  [[nodiscard]] std::uint8_t u8() noexcept { return static_cast<std::uint8_t>(number(1)); }
  [[nodiscard]] std::uint16_t u16() noexcept { return static_cast<std::uint16_t>(number(2)); }
  [[nodiscard]] std::uint32_t u32() noexcept { return static_cast<std::uint32_t>(number(4)); }
  [[nodiscard]] span<const std::byte> sized() noexcept {
    const std::size_t n = u16();
    return raw(n);
  }
  /** @brief Exactly @p out bytes after their count. */
  void digest(sha256_digest &out) noexcept {
    const span<const std::byte> b = sized();
    if (b.size() != out.size()) {
      good_ = false;
      return;
    }
    out.as_span().copy_from(b);
  }
  /** @brief A number of the curve, which may come without its leading zeros. */
  void coordinate(span<std::byte> out) noexcept {
    const span<const std::byte> b = sized();
    if (b.size() > out.size()) {
      good_ = false;
      return;
    }
    const std::size_t zeros = out.size() - b.size();
    for (std::byte &z : out.first(zeros)) {
      z = std::byte{0};
    }
    out.subspan(zeros).copy_from(b);
  }
  /** @brief A selection of SHA-256 registers; others make it bad. An empty one may be left out. */
  [[nodiscard]] pcr_set pcrs() noexcept {
    std::uint32_t bits = 0;
    const std::uint32_t count = u32();
    good_ = good_ && count <= 1;
    for (std::uint32_t i = 0; good_ && i < count; ++i) {
      good_ = u16() == 0x000B && good_;
      const std::size_t n = u8();
      good_ = good_ && n <= 4;
      std::size_t shift = 0;
      for (const std::byte b : raw(good_ ? n : 0)) {
        bits |= std::to_integer<std::uint32_t>(b) << shift;
        shift += 8;
      }
    }
    good_ = good_ && bits <= 0xFFFFFFU;
    return pcr_set::of_bits(bits);
  }

private:
  span<const std::byte> rest_{};
  bool good_{true};
};

[[nodiscard]] inline array<std::byte, 4> bytes_of(std::uint32_t v) noexcept {
  return {static_cast<std::byte>(v >> 24U), static_cast<std::byte>(v >> 16U & 0xFFU),
          static_cast<std::byte>(v >> 8U & 0xFFU), static_cast<std::byte>(v & 0xFFU)};
}

/** @brief Mixes the stream KDFa(SHA-256, key, label, u, v) into @p data (TPM 2.0 part 1, 11.4.10.2). */
[[nodiscard]] RELOCO_NOINLINE inline result<void> mix_kdfa(span<const std::byte> key, string_view label,
                                                           span<const std::byte> u, span<const std::byte> v,
                                                           span<std::byte> data) noexcept {
  const auto bits = bytes_of(static_cast<std::uint32_t>(saturating_product(data.size(), 8U) & 0xFFFFFFFFU));
  const array<std::byte, 1> zero{};
  std::uint32_t counter = 0;
  while (!data.empty()) {
    const auto number = bytes_of(++counter);
    hmac_sha256_hasher h(key);
    h.update(number.as_span()).update(label).update(zero.as_span()).update(u).update(v).update(bits.as_span());
    RELOCO_ASSIGN_OR_RETURN(sha256_digest block, h.finish());
    const std::size_t n = data.size() < block.size() ? data.size() : block.size();
    for (std::size_t i = 0; i < n; ++i) {
      data[i] ^= block[i];
    }
    secure_wipe(block);
    data = data.subspan(n);
  }
  return {};
}

/** @brief A password as the TPM compares it: zeros at its end do not count. */
[[nodiscard]] inline span<const std::byte> trimmed(span<const std::byte> password RELOCO_LIFETIMEBOUND) noexcept {
  std::size_t n = password.size();
  while (n != 0 && password[n - 1U] == std::byte{0}) {
    --n;
  }
  return password.first(n);
}

} // namespace detail

/** @brief Something in the TPM: its handle, and its name, which says what is behind the handle and is part of what a
 * session proves. */
struct entity {
  constexpr entity() noexcept = default;
  /** @brief A hierarchy, a register or a session, whose name is the handle. For keys and memory use what `load`,
   * `find` and `nv_find` give. */
  entity(std::uint32_t h) noexcept : handle(h), name_size(4) {
    const auto b = detail::bytes_of(h);
    name.as_span().first(4).copy_from(b.as_span());
  }
  [[nodiscard]] span<const std::byte> name_bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return name.as_span().first(name_size);
  }
  /** @brief Something whose public part has this digest. */
  [[nodiscard]] static entity of_digest(std::uint32_t h, const sha256_digest &d) noexcept {
    entity e;
    e.handle = h;
    e.name[0] = std::byte{0};
    e.name[1] = std::byte{0x0B};
    e.name.as_span().subspan(2).copy_from(d.as_span());
    e.name_size = 34;
    return e;
  }

  std::uint32_t handle{0};
  std::uint8_t name_size{0};
  array<std::byte, 34> name{};
};

/** @brief A key of the TPM, on P-256: `point` is 4, x and y, as `ecdsa_p256_verifier` takes it. */
struct key {
  entity who{};
  array<std::byte, 65> point{};
};

/** @brief A conversation with the TPM that proves who asks. Give it back with `client::flush`. */
class session {
public:
  session(session &&) noexcept = default;
  session &operator=(session &&) noexcept = default;
  session(const session &) = delete;
  session &operator=(const session &) = delete;
  ~session() { secure_wipe(key_); }

  [[nodiscard]] std::uint32_t handle() const noexcept { return handle_; }
  /** @brief Whether secrets are hidden on the wires from now on. Only a bound session can. */
  [[nodiscard]] result<void> hide(bool on = true) noexcept {
    if (on && !bound_) {
      return reloco::unexpected(error::invalid_state);
    }
    hides_ = on;
    return {};
  }

private:
  template <typename Transport> friend class client;
  session() noexcept = default;

  enum class proof : std::uint8_t { hmac, none, value, password };

  std::uint32_t handle_{0};
  proof proof_{proof::hmac};
  bool policy_{false};
  bool bound_{false};
  bool hides_{false};
  sha256_digest key_{};
  sha256_digest theirs_{}; // the last nonce of the TPM
  entity bound_to_{};
  sha256_digest bound_with_{};
};

/** @brief How somebody may use something: by its password, or by a session. */
class RELOCO_POINTER auth {
public:
  /** @brief The password itself, which goes over the wires. An empty one is what a new TPM's hierarchies have. */
  [[nodiscard]] static auth password(span<const std::byte> value RELOCO_LIFETIMEBOUND) noexcept {
    auth a;
    a.value_ = value;
    a.given_ = true;
    return a;
  }
  /** @brief A session; with the password if the thing has one, which is not sent (unless `policy_password` asks). */
  [[nodiscard]] static auth by(session &s RELOCO_LIFETIMEBOUND,
                               span<const std::byte> value RELOCO_LIFETIMEBOUND = {}) noexcept {
    auth a;
    a.value_ = value;
    a.given_ = true;
    a.session_ = s;
    return a;
  }

private:
  template <typename Transport> friend class client;
  auth() noexcept = default;

  span<const std::byte> value_{};
  optional<session &> session_{};
  bool given_{false};
};

/** @brief What a session must have shown before something works, as a digest that can be made without the TPM. Give the
 * same steps in the same order to the session. */
class policy {
public:
  /** @brief Only while these registers have what @p digest is the SHA-256 of, one after another. */
  [[nodiscard]] result<void> pcr(pcr_set which, const sha256_digest &digest) noexcept {
    array<std::byte, 10> selection{};
    detail::writer w(selection.as_span());
    w.pcrs(which);
    return extend(command::policy_pcr, selection.as_span(), digest.as_span());
  }
  /** @brief Only with the password: `policy_auth_value` or `policy_password`. */
  [[nodiscard]] result<void> auth_value() noexcept { return extend(command::policy_auth_value, {}, {}); }
  /** @brief Only for this command. */
  [[nodiscard]] result<void> only(command c) noexcept {
    const auto code = detail::bytes_of(static_cast<std::uint32_t>(c));
    return extend(command::policy_command_code, code.as_span(), {});
  }
  /** @brief If one of 2 to 8 other policies holds, such as one for each version of the firmware. */
  [[nodiscard]] result<void> any_of(span<const sha256_digest> branches) noexcept {
    if (branches.size() < 2 || branches.size() > 8) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto code = detail::bytes_of(static_cast<std::uint32_t>(command::policy_or));
    const sha256_digest zero{};
    sha256_hasher h;
    h.update(zero.as_span()).update(code.as_span());
    for (const sha256_digest &b : branches) {
      h.update(b.as_span());
    }
    RELOCO_ASSIGN_OR_RETURN(digest_, h.finish());
    return {};
  }
  [[nodiscard]] const sha256_digest &digest() const noexcept RELOCO_LIFETIMEBOUND { return digest_; }

private:
  [[nodiscard]] result<void> extend(command c, span<const std::byte> a, span<const std::byte> b) noexcept {
    const auto code = detail::bytes_of(static_cast<std::uint32_t>(c));
    sha256_hasher h;
    h.update(digest_.as_span()).update(code.as_span()).update(a).update(b);
    RELOCO_ASSIGN_OR_RETURN(digest_, h.finish());
    return {};
  }

  sha256_digest digest_{};
};

/** @brief What kind of object to make. */
class key_template {
public:
  enum class use : std::uint8_t { storage, signing, attestation, sealed };

  /** @brief A key that others are kept under. The same every time for the same hierarchy: `create_primary` makes the
   * one that the TCG recommends, so other software finds the same. */
  [[nodiscard]] static key_template storage() noexcept { return key_template(use::storage); }
  /** @brief Signs any SHA-256 digest with ECDSA. */
  [[nodiscard]] static key_template signing() noexcept { return key_template(use::signing); }
  /** @brief Signs only what the TPM itself says, for `quote`. */
  [[nodiscard]] static key_template attestation() noexcept { return key_template(use::attestation); }
  /** @brief Up to 128 bytes of yours, with a password. */
  [[nodiscard]] static key_template sealed() noexcept { return key_template(use::sealed); }
  /** @brief The same, for whoever meets @p policy; a password alone does not do. */
  [[nodiscard]] static key_template sealed(const sha256_digest &policy) noexcept {
    return key_template(use::sealed).require(policy);
  }
  /** @brief Asks for a policy instead of the password. */
  [[nodiscard]] key_template require(const sha256_digest &policy) const noexcept {
    key_template t = *this;
    t.policy_ = policy;
    return t;
  }
  /** @brief Wrong passwords do not count: for passwords that cannot be guessed. */
  [[nodiscard]] key_template no_lockout() const noexcept {
    key_template t = *this;
    t.no_lockout_ = true;
    return t;
  }

private:
  template <typename Transport> friend class client;
  explicit key_template(use u) noexcept : use_(u) {}

  void write(detail::writer &w) const noexcept {
    const bool data = use_ == use::sealed;
    w.u16(data ? 0x0008 : 0x0023);
    w.u16(0x000B);
    std::uint32_t attributes = 0x12;    // stays in this TPM and under this parent
    attributes |= policy_ ? 0U : 0x40U; // the password does
    attributes |= no_lockout_ || use_ == use::storage ? 0x400U : 0U;
    attributes |= data ? 0U : 0x20U; // the TPM makes the secret
    attributes |= use_ == use::storage ? 0x30000U : use_ == use::attestation ? 0x50000U : data ? 0U : 0x40000U;
    w.u32(attributes);
    w.sized(policy_ ? policy_->as_span() : span<const std::byte>());
    if (data) {
      w.u16(0x0010);
      w.u16(0);
      return;
    }
    if (use_ == use::storage) {
      w.u16(0x0006); // AES-128 in CFB mode for what is kept under it
      w.u16(128);
      w.u16(0x0043);
      w.u16(0x0010);
    } else {
      w.u16(0x0010);
      w.u16(0x0018); // ECDSA with SHA-256
      w.u16(0x000B);
    }
    w.u16(0x0003); // P-256
    w.u16(0x0010);
    if (use_ == use::storage) { // the recommended template has zeros here (TCG EK credential profile, SRK of TPM 2.0)
      const array<std::byte, 32> zero{};
      w.sized(zero.as_span());
      w.sized(zero.as_span());
    } else {
      w.u16(0);
      w.u16(0);
    }
  }

  use use_;
  bool no_lockout_{false};
  optional<sha256_digest> policy_{};
};

/** @brief What a quote says. Check its signature first: `ecdsa_p256_verifier(point).verify(quote.said, signature)`. */
struct RELOCO_POINTER statement {
  /** @brief `bad_message` unless it is the quote of a TPM about SHA-256 registers. */
  [[nodiscard]] static result<statement> parse(span<const std::byte> said RELOCO_LIFETIMEBOUND) noexcept {
    detail::reader r(said);
    statement s;
    const bool quote = r.u32() == 0xFF544347U && r.u16() == 0x8018;
    s.signer = r.sized();
    s.nonce = r.sized();
    s.clock = r.number(8);
    s.resets = r.u32();
    s.restarts = r.u32();
    s.safe = r.u8() == 1;
    s.firmware = r.number(8);
    s.pcrs = r.pcrs();
    r.digest(s.pcr_digest);
    if (!quote || !r.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return s;
  }

  span<const std::byte> signer{};
  span<const std::byte> nonce{}; // yours: another one means that this is an old quote
  std::uint64_t clock{0};        // milliseconds the TPM has been powered
  std::uint32_t resets{0};
  std::uint32_t restarts{0};
  bool safe{false}; // the clock has not gone back
  std::uint64_t firmware{0};
  pcr_set pcrs{};
  sha256_digest pcr_digest{}; // of the registers one after another
};

/** @brief The answer of `client::quote`. */
struct RELOCO_POINTER signed_quote {
  span<const std::byte> said{};
  array<std::byte, 64> signature{}; // r and s, as `ecdsa_p256_verifier` takes it
};

/** @brief What `nv_define` makes. */
struct nv_area {
  std::uint32_t index{0};  // 0x01800000 to 0x01BFFFFF is for owners
  std::uint16_t size{0};   // ignored for a counter, which has 8
  bool counter{false};     // only goes up, even if it is removed and made again
  bool owner_reads{false}; // with the owner's password, besides its own
  bool owner_writes{false};
  bool no_lockout{true};
  optional<sha256_digest> policy{}; // instead of its password
};

/** @brief A part of non-volatile memory that `nv_find` found. */
struct nv_place {
  entity who{};
  std::uint16_t size{0};
  bool written{false};
  bool counter{false};
};

/** @brief Sends the commands. One thread at a time. */
template <typename Transport> class client {
public:
  /** @brief See the top of the file for @p work and @p seed. */
  client(Transport transport RELOCO_LIFETIMEBOUND, span<std::byte> work RELOCO_LIFETIMEBOUND,
         const array<std::byte, 32> &seed) noexcept
      : transport_(std::move(transport)), work_(work), seed_(seed) {}
  client(const client &) = delete;
  client &operator=(const client &) = delete;
  ~client() { secure_wipe(seed_); }

  /** @brief What the TPM answered last: 0 if it did what it should. */
  [[nodiscard]] std::uint32_t last_code() const noexcept { return code_; }

  // ---- The TPM ----

  /** @brief After power on, unless the firmware or the system did it; harmless then. @p resume goes on from
   * `shutdown(true)`. */
  [[nodiscard]] result<void> startup(bool resume = false) noexcept {
    const auto r = call({command::startup}, {}, nullptr_auth(), [&](detail::writer &w) { w.u16(resume ? 1 : 0); });
    if (!r && code_ == 0x100) {
      code_ = 0;
      return {};
    }
    return done(r);
  }
  /** @brief Before power off. Without it the TPM counts it as an attack. */
  [[nodiscard]] result<void> shutdown(bool keep_state = false) noexcept {
    return done(call({command::shutdown}, {}, nullptr_auth(), [&](detail::writer &w) { w.u16(keep_state ? 1 : 0); }));
  }
  [[nodiscard]] result<void> self_test(bool full = false) noexcept {
    return done(call({command::self_test}, {}, nullptr_auth(), [&](detail::writer &w) { w.u8(full ? 1 : 0); }));
  }
  /** @brief A property (`TPM_PT`), such as 0x105 for the maker or 0x10E for how many objects fit. */
  [[nodiscard]] result<std::uint32_t> property(std::uint32_t which) noexcept {
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::get_capability}, {}, nullptr_auth(), [&](detail::writer &w) {
                              w.u32(6);
                              w.u32(which);
                              w.u32(1);
                            }));
    (void)a.params.u8();
    const bool right = a.params.u32() == 6;
    const std::uint32_t count = a.params.u32();
    const bool none = count == 0;
    const bool same = !none && a.params.u32() == which; // it gives the next one if it does not know this
    const std::uint32_t value = none ? 0U : a.params.u32();
    if (!right || count > 1 || !a.params.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    if (!same) {
      return reloco::unexpected(error::not_found);
    }
    return value;
  }
  /** @brief Fills @p out from the TPM's generator. */
  [[nodiscard]] result<void> random(span<std::byte> out) noexcept {
    while (!out.empty()) {
      const std::size_t n = out.size() < 32 ? out.size() : 32;
      RELOCO_ASSIGN_OR_RETURN(answer a, call({command::get_random}, {}, nullptr_auth(),
                                             [&](detail::writer &w) { w.u16(static_cast<std::uint16_t>(n)); }));
      const span<const std::byte> b = a.params.sized();
      if (!a.params.at_end() || b.empty() || b.size() > n) {
        return reloco::unexpected(error::bad_message);
      }
      out.first(b.size()).copy_from(b);
      out = out.subspan(b.size());
    }
    return {};
  }
  /** @brief Mixes up to 128 bytes into its generator. */
  [[nodiscard]] result<void> stir(span<const std::byte> in) noexcept {
    return done(call({command::stir_random}, {}, nullptr_auth(), [&](detail::writer &w) { w.sized(in); }));
  }
  /** @brief Forgets that somebody tried wrong passwords. */
  [[nodiscard]] result<void> reset_lockout(const auth &by) noexcept {
    const array<entity, 1> on{entity(lockout)};
    return done(call({command::lockout_reset}, on.as_span(), by, [](detail::writer &) {}));
  }
  /** @brief Sets the password of a hierarchy, up to 32 bytes. */
  [[nodiscard]] result<void> change_password(std::uint32_t hierarchy, const auth &by,
                                             span<const std::byte> password) noexcept {
    const array<entity, 1> on{entity(hierarchy)};
    return done(call(
        {command::hierarchy_change_auth, true}, on.as_span(), by, [&](detail::writer &w) { w.sized(password); },
        detail::trimmed(password)));
  }

  // ---- Measurements ----

  [[nodiscard]] result<sha256_digest> pcr_read(unsigned n) noexcept {
    pcr_set one;
    one.add(n);
    if (one.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_ASSIGN_OR_RETURN(answer a,
                            call({command::pcr_read}, {}, nullptr_auth(), [&](detail::writer &w) { w.pcrs(one); }));
    (void)a.params.u32();
    const pcr_set got = a.params.pcrs();
    const std::uint32_t count = a.params.u32();
    if (a.params.good() && (got != one || count != 1)) {
      return reloco::unexpected(error::not_found); // it has no SHA-256 registers
    }
    sha256_digest d{};
    a.params.digest(d);
    if (!a.params.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return d;
  }
  /** @brief The digest of these as they are now, for `policy::pcr` and to compare with `statement::pcr_digest`. */
  [[nodiscard]] result<sha256_digest> pcr_digest(pcr_set which) noexcept {
    sha256_hasher h;
    for (unsigned n = 0; n < 24; ++n) {
      if (which.has(n)) {
        RELOCO_ASSIGN_OR_RETURN(const sha256_digest d, pcr_read(n));
        h.update(d.as_span());
      }
    }
    return h.finish();
  }
  /** @brief Measures: the register becomes the SHA-256 of what it had and @p digest. */
  [[nodiscard]] result<void> pcr_extend(unsigned n, const sha256_digest &digest) noexcept {
    const array<entity, 1> on{entity(n)};
    return done(call({command::pcr_extend}, on.as_span(), auth::password({}), [&](detail::writer &w) {
      w.u32(1);
      w.u16(0x000B);
      w.raw(digest.as_span());
    }));
  }
  /** @brief Only 16 and 23 can be reset by everybody. */
  [[nodiscard]] result<void> pcr_reset(unsigned n) noexcept {
    const array<entity, 1> on{entity(n)};
    return done(call({command::pcr_reset}, on.as_span(), auth::password({}), [](detail::writer &) {}));
  }

  // ---- Keys and secrets ----

  /** @brief Makes a key from the seed of a hierarchy: the same one every time, and not one more to keep. */
  [[nodiscard]] result<key> create_primary(std::uint32_t hierarchy, const auth &by, const key_template &t,
                                           span<const std::byte> password = {}) noexcept {
    if (t.use_ == key_template::use::sealed) {
      return reloco::unexpected(error::invalid_argument);
    }
    const array<entity, 1> on{entity(hierarchy)};
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::create_primary, true, false, true}, on.as_span(), by,
                                           [&](detail::writer &w) { creation(w, t, password, {}); }));
    const span<const std::byte> area = a.params.sized();
    return key_of(a.handle, area);
  }
  /** @brief Makes a key, or keeps @p secret (for `sealed`), under @p parent. What comes back, in @p out, is encrypted
   * for this TPM and may be kept anywhere; `load` takes it. Around 350 bytes. */
  [[nodiscard]] result<span<const std::byte>> create(const entity &parent, const auth &by, const key_template &t,
                                                     span<const std::byte> password, span<const std::byte> secret,
                                                     span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    if ((t.use_ == key_template::use::sealed) == secret.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    const array<entity, 1> on{parent};
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::create, true, true}, on.as_span(), by,
                                           [&](detail::writer &w) { creation(w, t, password, secret); }));
    const span<const std::byte> all = a.params.rest();
    (void)a.params.sized();
    (void)a.params.sized();
    if (!a.params.good()) {
      return reloco::unexpected(error::bad_message);
    }
    const std::size_t size = all.size() - a.params.rest().size();
    if (out.size() < size) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out.first(size).copy_from(all.first(size));
    return span<const std::byte>(out.first(size));
  }
  /** @brief `security_violation` if @p blob was changed or is of another TPM or parent. */
  [[nodiscard]] result<entity> load(const entity &parent, const auth &by, span<const std::byte> blob) noexcept {
    const array<entity, 1> on{parent};
    RELOCO_ASSIGN_OR_RETURN(
        answer a, call({command::load, true, true, true}, on.as_span(), by, [&](detail::writer &w) { w.raw(blob); }));
    const span<const std::byte> name = a.params.sized();
    entity e;
    if (!a.params.at_end() || name.size() != e.name.size()) {
      return reloco::unexpected(error::bad_message);
    }
    e.handle = a.handle;
    e.name.as_span().copy_from(name);
    e.name_size = static_cast<std::uint8_t>(e.name.size());
    return e;
  }
  /** @brief An object that is there already, such as a persistent one. */
  [[nodiscard]] result<entity> find(std::uint32_t handle) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> area, public_area(handle));
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest d, sha256(area));
    return entity::of_digest(handle, d);
  }
  /** @brief A key that is there already, with its public part. */
  [[nodiscard]] result<key> find_key(std::uint32_t handle) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const span<const std::byte> area, public_area(handle));
    return key_of(handle, area);
  }
  /** @brief The secret of a sealed object, in @p out. */
  [[nodiscard]] result<span<const std::byte>> unseal(const entity &what, const auth &by,
                                                     span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    const array<entity, 1> on{what};
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::unseal, false, true}, on.as_span(), by, [](detail::writer &) {}));
    const span<const std::byte> secret = a.params.sized();
    const bool good = a.params.at_end();
    const std::size_t size = secret.size();
    const bool fits = size <= out.size();
    if (good && fits) {
      out.first(size).copy_from(secret);
    }
    secure_wipe(work_);
    if (!good || !fits) {
      return reloco::unexpected(good ? error::capacity_exceeded : error::bad_message);
    }
    return span<const std::byte>(out.first(size));
  }
  /** @brief Signs a digest with a `signing` key: r and s. */
  [[nodiscard]] result<array<std::byte, 64>> sign(const entity &with, const auth &by,
                                                  const sha256_digest &digest) noexcept {
    const array<entity, 1> on{with};
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::sign, true}, on.as_span(), by, [&](detail::writer &w) {
                              w.sized(digest.as_span());
                              w.u16(0x0010);
                              w.u16(0x8024); // the digest is not one that the TPM made
                              w.u32(null_hierarchy);
                              w.u16(0);
                            }));
    return signature(a.params);
  }
  /** @brief What these registers have, signed with an `attestation` key, together with the @p nonce that whoever asks
   * chose (up to 32 bytes). In @p out. */
  [[nodiscard]] result<signed_quote> quote(const entity &with, const auth &by, span<const std::byte> nonce,
                                           pcr_set which, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
    const array<entity, 1> on{with};
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::quote, true, true}, on.as_span(), by, [&](detail::writer &w) {
                              w.sized(nonce);
                              w.u16(0x0010);
                              w.pcrs(which);
                            }));
    const span<const std::byte> said = a.params.sized();
    signed_quote q;
    RELOCO_ASSIGN_OR_RETURN(q.signature, signature(a.params));
    if (said.size() > out.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out.first(said.size()).copy_from(said);
    q.said = out.first(said.size());
    return q;
  }
  /** @brief Makes a loaded object stay as @p persistent (0x81000000 to 0x817FFFFF for the owner), or removes the
   * persistent one that @p what is. */
  [[nodiscard]] result<void> persist(const auth &owner_by, const entity &what, std::uint32_t persistent) noexcept {
    const array<entity, 2> on{entity(owner), what};
    return done(call({command::evict_control}, on.as_span(), owner_by, [&](detail::writer &w) { w.u32(persistent); }));
  }
  /** @brief Gives back the room of an object or a session. */
  [[nodiscard]] result<void> flush(std::uint32_t handle) noexcept {
    return done(call({command::flush_context}, {}, nullptr_auth(), [&](detail::writer &w) { w.u32(handle); }));
  }

  // ---- Sessions ----

  /** @brief A session that proves passwords without sending them. Bound to @p to, whose password is @p password, it can
   * also hide secrets. */
  [[nodiscard]] result<session> start_session(const entity &to = entity(null_hierarchy),
                                              span<const std::byte> password = {}) noexcept {
    return start(0, to, password);
  }
  /** @brief A session that meets a policy, step by step. */
  [[nodiscard]] result<session> start_policy(const entity &to = entity(null_hierarchy),
                                             span<const std::byte> password = {}) noexcept {
    return start(1, to, password);
  }
  /** @brief `permission_denied` when it is used and the registers have changed; `invalid_argument` now if @p expected
   * is given and is not what they have. */
  [[nodiscard]] result<void> policy_pcr(session &s, pcr_set which, optional<sha256_digest> expected = {}) noexcept {
    const array<entity, 1> on{entity(s.handle_)};
    return done(call({command::policy_pcr}, on.as_span(), nullptr_auth(), [&](detail::writer &w) {
      w.sized(expected ? expected->as_span() : span<const std::byte>());
      w.pcrs(which);
    }));
  }
  /** @brief The password must be given with the session, which proves it without sending it. */
  [[nodiscard]] result<void> policy_auth_value(session &s) noexcept {
    return step(s, command::policy_auth_value, session::proof::value);
  }
  /** @brief The same policy, but the password is sent. */
  [[nodiscard]] result<void> policy_password(session &s) noexcept {
    return step(s, command::policy_password, session::proof::password);
  }
  [[nodiscard]] result<void> policy_command(session &s, command only) noexcept {
    const array<entity, 1> on{entity(s.handle_)};
    return done(call({command::policy_command_code}, on.as_span(), nullptr_auth(),
                     [&](detail::writer &w) { w.u32(static_cast<std::uint32_t>(only)); }));
  }
  /** @brief The session has met one of these. */
  [[nodiscard]] result<void> policy_any_of(session &s, span<const sha256_digest> branches) noexcept {
    const array<entity, 1> on{entity(s.handle_)};
    return done(call({command::policy_or}, on.as_span(), nullptr_auth(), [&](detail::writer &w) {
      w.u32(static_cast<std::uint32_t>(branches.size() & 0xFFFFFFFFU));
      for (const sha256_digest &b : branches) {
        w.sized(b.as_span());
      }
    }));
  }
  /** @brief What the session has met so far. */
  [[nodiscard]] result<sha256_digest> policy_digest(const session &s) noexcept {
    const array<entity, 1> on{entity(s.handle_)};
    RELOCO_ASSIGN_OR_RETURN(answer a,
                            call({command::policy_get_digest}, on.as_span(), nullptr_auth(), [](detail::writer &) {}));
    sha256_digest d{};
    a.params.digest(d);
    if (!a.params.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return d;
  }
  /** @brief Starts the policy of the session anew, which is needed after each use. */
  [[nodiscard]] result<void> policy_restart(session &s) noexcept {
    return step(s, command::policy_restart, session::proof::none);
  }

  // ---- Non-volatile memory ----

  [[nodiscard]] result<void> nv_define(const auth &owner_by, const nv_area &area,
                                       span<const std::byte> password = {}) noexcept {
    const array<entity, 1> on{entity(owner)};
    return done(call({command::define_space, true}, on.as_span(), owner_by, [&](detail::writer &w) {
      w.sized(password);
      const std::size_t from = w.begin();
      w.u32(area.index);
      w.u16(0x000B);
      w.u32((area.policy ? 0x80008U : 0x40004U) | (area.owner_reads ? 0x20000U : 0U) | (area.owner_writes ? 2U : 0U) |
            (area.no_lockout ? 0x2000000U : 0U) | (area.counter ? 0x10U : 0U));
      w.sized(area.policy ? area.policy->as_span() : span<const std::byte>());
      w.u16(area.counter ? std::uint16_t{8} : area.size);
      w.end(from);
    }));
  }
  /** @brief Its name changes when it is written for the first time: find it again then. */
  [[nodiscard]] result<nv_place> nv_find(std::uint32_t index) noexcept {
    const array<entity, 1> on{entity(index)};
    RELOCO_ASSIGN_OR_RETURN(answer a,
                            call({command::nv_read_public}, on.as_span(), nullptr_auth(), [](detail::writer &) {}));
    const span<const std::byte> area = a.params.sized();
    const span<const std::byte> name = a.params.sized();
    detail::reader r(area);
    const bool right = r.u32() == index && r.u16() == 0x000B;
    const std::uint32_t attributes = r.u32();
    (void)r.sized();
    nv_place p;
    p.size = r.u16();
    p.written = (attributes & 0x20000000U) != 0;
    p.counter = (attributes >> 4U & 0xFU) == 1;
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest d, sha256(area));
    p.who = entity::of_digest(index, d);
    if (!right || !r.at_end() || !a.params.at_end() || !same(name, p.who.name_bytes())) {
      return reloco::unexpected(error::bad_message);
    }
    return p;
  }
  /** @brief Reads from @p offset. The right to it is that of the memory itself, or of `owner` in @p of. */
  [[nodiscard]] result<void> nv_read(const entity &place, const auth &by, std::uint16_t offset, span<std::byte> out,
                                     optional<entity> of = {}) noexcept {
    const array<entity, 2> on{of ? *of : place, place};
    std::size_t at = 0;
    while (at < out.size()) {
      const std::size_t n = out.size() - at < nv_piece ? out.size() - at : nv_piece;
      const std::size_t from = saturating_sum(std::size_t{offset}, at);
      if (from > 0xFFFF) {
        return reloco::unexpected(error::out_of_range);
      }
      RELOCO_ASSIGN_OR_RETURN(answer a, call({command::nv_read, false, true}, on.as_span(), by, [&](detail::writer &w) {
                                w.u16(static_cast<std::uint16_t>(n));
                                w.u16(static_cast<std::uint16_t>(from));
                              }));
      const span<const std::byte> b = a.params.sized();
      const bool good = a.params.at_end() && b.size() == n;
      if (good) {
        out.subspan(at).first(n).copy_from(b);
      }
      secure_wipe(work_);
      if (!good) {
        return reloco::unexpected(error::bad_message);
      }
      at += n;
    }
    return {};
  }
  [[nodiscard]] result<void> nv_write(const entity &place, const auth &by, std::uint16_t offset,
                                      span<const std::byte> in, optional<entity> of = {}) noexcept {
    const array<entity, 2> on{of ? *of : place, place};
    if (in.size() > nv_piece) { // the name may change after the first piece
      return reloco::unexpected(error::message_too_large);
    }
    return done(call({command::nv_write, true}, on.as_span(), by, [&](detail::writer &w) {
      w.sized(in);
      w.u16(offset);
    }));
  }
  /** @brief Adds one to a counter. The first time gives it a value that none here has had. */
  [[nodiscard]] result<void> nv_increment(const entity &place, const auth &by, optional<entity> of = {}) noexcept {
    const array<entity, 2> on{of ? *of : place, place};
    return done(call({command::nv_increment}, on.as_span(), by, [](detail::writer &) {}));
  }
  [[nodiscard]] result<std::uint64_t> nv_counter(const entity &place, const auth &by,
                                                 optional<entity> of = {}) noexcept {
    array<std::byte, 8> b{};
    RELOCO_RETURN_IF_ERROR(nv_read(place, by, 0, b.as_span(), of));
    detail::reader r(b.as_span());
    return r.number(8);
  }
  [[nodiscard]] result<void> nv_undefine(const auth &owner_by, const entity &place) noexcept {
    const array<entity, 2> on{entity(owner), place};
    return done(call({command::undefine_space}, on.as_span(), owner_by, [](detail::writer &) {}));
  }
  /** @brief The most that one `nv_write` takes. */
  static constexpr std::size_t nv_piece = 512;

private:
  struct shape {
    command code;
    bool takes_secret{false}; // the first parameter can be hidden
    bool gives_secret{false}; // the first of the answer can
    bool gives_handle{false};
  };
  struct RELOCO_POINTER answer {
    std::uint32_t handle{0};
    detail::reader params{};
  };
  struct proof_key {
    ~proof_key() { secure_wipe(bytes); }
    [[nodiscard]] span<const std::byte> view() const noexcept RELOCO_LIFETIMEBOUND {
      return bytes.as_span().first(size);
    }
    array<std::byte, 64> bytes{};
    std::size_t size{0};
  };

  [[nodiscard]] static auth nullptr_auth() noexcept { return auth(); }
  [[nodiscard]] static bool same(span<const std::byte> a, span<const std::byte> b) noexcept {
    return a.size() == b.size() && ct_eq(a, b).declassify();
  }
  [[nodiscard]] static result<void> done(const result<answer> &r) noexcept {
    if (!r) {
      return reloco::unexpected(r.error());
    }
    return {};
  }

  /** @brief The parameters of Create and CreatePrimary. */
  static void creation(detail::writer &w, const key_template &t, span<const std::byte> password,
                       span<const std::byte> secret) noexcept {
    const std::size_t sensitive = w.begin();
    w.sized(password);
    w.sized(secret);
    w.end(sensitive);
    const std::size_t area = w.begin();
    t.write(w);
    w.end(area);
    w.u16(0); // nothing of yours in the creation data, and no registers
    w.u32(0);
  }
  [[nodiscard]] RELOCO_NOINLINE static result<key> key_of(std::uint32_t handle, span<const std::byte> area) noexcept {
    detail::reader r(area);
    const bool ecc = r.u16() == 0x0023 && r.u16() == 0x000B;
    (void)r.u32();
    (void)r.sized();
    if (r.u16() != 0x0010) { // the cipher of a storage key
      (void)r.u32();
    }
    if (r.u16() != 0x0010) { // how it signs
      (void)r.u16();
    }
    const bool p256 = r.u16() == 0x0003 && r.u16() == 0x0010;
    key k;
    k.point[0] = std::byte{4};
    r.coordinate(k.point.as_span().subspan(1).first(32));
    r.coordinate(k.point.as_span().subspan(33));
    if (!ecc || !p256 || !r.at_end()) {
      return reloco::unexpected(r.good() ? error::unsupported_operation : error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest d, sha256(area));
    k.who = entity::of_digest(handle, d);
    return k;
  }
  [[nodiscard]] static result<array<std::byte, 64>> signature(detail::reader &r) noexcept {
    const bool ecdsa = r.u16() == 0x0018 && r.u16() == 0x000B;
    array<std::byte, 64> s{};
    r.coordinate(s.as_span().first(32));
    r.coordinate(s.as_span().subspan(32));
    if (!ecdsa || !r.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    return s;
  }
  [[nodiscard]] result<span<const std::byte>> public_area(std::uint32_t handle) noexcept RELOCO_LIFETIMEBOUND {
    const array<entity, 1> on{entity(handle)};
    RELOCO_ASSIGN_OR_RETURN(answer a,
                            call({command::read_public}, on.as_span(), nullptr_auth(), [](detail::writer &) {}));
    const span<const std::byte> area = a.params.sized();
    const span<const std::byte> name = a.params.sized();
    (void)a.params.sized();
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest d, sha256(area));
    if (!a.params.at_end() || !same(name, entity::of_digest(handle, d).name_bytes())) {
      return reloco::unexpected(error::bad_message);
    }
    return area;
  }
  [[nodiscard]] result<void> step(session &s, command c, session::proof then) noexcept {
    const array<entity, 1> on{entity(s.handle_)};
    RELOCO_RETURN_IF_ERROR(done(call({c}, on.as_span(), nullptr_auth(), [](detail::writer &) {})));
    s.proof_ = then;
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<sha256_digest> next_nonce() noexcept {
    ++nonces_;
    const auto high = detail::bytes_of(static_cast<std::uint32_t>(nonces_ >> 32U));
    const auto low = detail::bytes_of(static_cast<std::uint32_t>(nonces_ & 0xFFFFFFFFU));
    hmac_sha256_hasher h(seed_.as_span());
    return h.update(high.as_span()).update(low.as_span()).finish();
  }
  [[nodiscard]] result<session> start(std::uint8_t type, const entity &to, span<const std::byte> password) noexcept {
    password = detail::trimmed(password);
    const bool bound = to.handle != null_hierarchy;
    if (password.size() > 32) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest ours, next_nonce());
    const array<entity, 2> on{entity(null_hierarchy), entity(to.handle)};
    RELOCO_ASSIGN_OR_RETURN(answer a, call({command::start_auth_session, false, false, true}, on.as_span(),
                                           nullptr_auth(), [&](detail::writer &w) {
                                             w.sized(ours.as_span());
                                             w.u16(0); // no salt
                                             w.u8(type);
                                             if (bound) {
                                               w.u16(0x000A); // secrets are hidden by XOR with a stream of HMACs
                                             } else {
                                               w.u16(0x0010);
                                             }
                                             w.u16(0x000B); // for either: SHA-256, then the end
                                             if (bound) {
                                               w.u16(0x000B);
                                             }
                                           }));
    session s;
    s.handle_ = a.handle;
    s.policy_ = type != 0;
    s.proof_ = type != 0 ? session::proof::none : session::proof::hmac;
    a.params.digest(s.theirs_);
    if (!a.params.at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    if (bound) {
      s.bound_ = true;
      s.bound_to_ = to;
      s.bound_with_.as_span().first(password.size()).copy_from(password);
      RELOCO_RETURN_IF_ERROR(detail::mix_kdfa(password, "ATH", s.theirs_.as_span(), ours.as_span(), s.key_.as_span()));
    }
    return s;
  }

  /** @brief The key of a session for one use: its own, and the password unless @p proving and the session is bound to
   * the same thing with the same password. */
  static void make_key(proof_key &k, const session &s, const entity &on, span<const std::byte> value,
                       bool proving) noexcept {
    detail::writer w(k.bytes.as_span());
    if (s.bound_) {
      w.raw(s.key_.as_span());
    }
    bool with_value = true;
    if (proving && s.policy_) {
      with_value = s.proof_ == session::proof::value;
    } else if (proving && s.bound_ && same(on.name_bytes(), s.bound_to_.name_bytes())) {
      sha256_digest padded{};
      padded.as_span().first(value.size()).copy_from(value);
      with_value = !same(padded.as_span(), s.bound_with_.as_span());
      secure_wipe(padded);
    }
    if (with_value) {
      w.raw(value);
    }
    k.size = w.size();
  }
  [[nodiscard]] RELOCO_NOINLINE static result<sha256_digest>
  digest_of(span<const std::byte> head, span<const entity> handles, span<const std::byte> body) noexcept {
    sha256_hasher h;
    h.update(head);
    for (const entity &e : handles) {
      h.update(e.name_bytes());
    }
    return h.update(body).finish();
  }
  [[nodiscard]] RELOCO_NOINLINE static result<sha256_digest>
  prove(const session &s, const entity &on, span<const std::byte> value, const sha256_digest &what,
        const sha256_digest &newer, const sha256_digest &older, std::uint8_t attributes) noexcept {
    proof_key k;
    make_key(k, s, on, value, true);
    const array<std::byte, 1> last{static_cast<std::byte>(attributes)};
    hmac_sha256_hasher h(k.view());
    h.update(what.as_span()).update(newer.as_span()).update(older.as_span()).update(last.as_span());
    return h.finish();
  }
  /** @brief Hides or shows the first parameter, which has its size before it. */
  [[nodiscard]] RELOCO_NOINLINE static result<void> hide(const session &s, const entity &on,
                                                         span<const std::byte> value, const sha256_digest &newer,
                                                         const sha256_digest &older, span<std::byte> params) noexcept {
    detail::reader r(params);
    const std::size_t n = r.u16();
    if (!r.good() || n > r.rest().size()) {
      return reloco::unexpected(error::bad_message);
    }
    proof_key k;
    make_key(k, s, on, value, false);
    return detail::mix_kdfa(k.view(), "XOR", newer.as_span(), older.as_span(), params.subspan(2).first(n));
  }

  /** @brief Sends a command, checks the answer and gives its parameters. If it changes the password, the answer proves
   * @p after, the new one. */
  template <typename Params>
  [[nodiscard]] result<answer> call(const shape &what, span<const entity> handles, const auth &by, Params &&params,
                                    optional<span<const std::byte>> after = {}) noexcept RELOCO_LIFETIMEBOUND {
    const function_ref<void(detail::writer &)> write(params);
    return exchange(what, handles, by, write, after);
  }
  /** @brief The proof that goes with a command, whose parameters are @p body. */
  [[nodiscard]] RELOCO_NOINLINE static result<sha256_digest>
  prove_command(const session &s, span<const std::byte> code, span<const entity> handles, span<const std::byte> value,
                const sha256_digest &ours, std::uint8_t attributes, span<const std::byte> body) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest asked, digest_of(code, handles, body));
    return prove(s, handles[0], value, asked, ours, s.theirs_, attributes);
  }
  /** @brief The one that has to come with the answer. */
  [[nodiscard]] RELOCO_NOINLINE static result<sha256_digest>
  prove_answer(const session &s, span<const std::byte> code, const entity &on, span<const std::byte> value,
               const sha256_digest &ours, std::uint8_t attributes, span<const std::byte> body) noexcept {
    array<std::byte, 8> head{};
    head.as_span().subspan(4).copy_from(code);
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest told, digest_of(head.as_span(), {}, body));
    return prove(s, on, value, told, s.theirs_, ours, attributes);
  }
  [[nodiscard]] RELOCO_NOINLINE result<answer>
  exchange(const shape &what, span<const entity> handles, const auth &by, function_ref<void(detail::writer &)> params,
           optional<span<const std::byte>> after) noexcept RELOCO_LIFETIMEBOUND {
    code_ = 0;
    const std::size_t half = work_.size() / 2U;
    const span<const std::byte> value = detail::trimmed(by.value_);
    const bool by_session = by.session_.has_value();
    if (value.size() > (by_session ? 32U : 64U) || (after && after->size() > 32) || (by.given_ && handles.empty())) {
      return reloco::unexpected(error::invalid_argument);
    }
    sha256_digest ours{};
    std::uint8_t attributes = 1; // the session goes on
    std::size_t proof_size = value.size();
    if (by_session) {
      const session &s = *by.session_;
      RELOCO_ASSIGN_OR_RETURN(ours, next_nonce());
      attributes |= s.hides_ && what.takes_secret ? std::uint8_t{0x20} : std::uint8_t{0};
      attributes |= s.hides_ && what.gives_secret ? std::uint8_t{0x40} : std::uint8_t{0};
      // A policy that asks for no password, in a session without a key, leaves nothing to prove.
      const bool nothing = s.policy_ && s.proof_ == session::proof::none && !s.bound_;
      proof_size = s.proof_ == session::proof::password ? value.size() : nothing ? 0U : 32U;
    }

    const auto code = detail::bytes_of(static_cast<std::uint32_t>(what.code));
    detail::writer w(work_.first(half));
    w.u16(by.given_ ? 0x8002 : 0x8001);
    w.skip(4);
    w.raw(code.as_span());
    for (const entity &e : handles) {
      w.u32(e.handle);
    }
    const std::size_t auth_at = w.size();
    if (by.given_) {
      w.skip(saturating_sum(std::size_t{4 + 4 + 2 + 1 + 2}, by_session ? 32U : 0U, proof_size));
    }
    const std::size_t params_at = w.size();
    params(w);
    const std::size_t size = w.size();
    if (!w.good()) {
      secure_wipe(work_);
      return reloco::unexpected(error::capacity_exceeded);
    }
    {
      detail::writer head(work_.subspan(2).first(4));
      head.u32(static_cast<std::uint32_t>(size & 0xFFFFFFFFU));
    }
    sha256_digest proof{};
    if (by_session) {
      const session &s = *by.session_;
      const span<std::byte> body = work_.first(size).subspan(params_at);
      if ((attributes & 0x20U) != 0) {
        RELOCO_RETURN_IF_ERROR(hide(s, handles[0], value, ours, s.theirs_, body));
      }
      RELOCO_ASSIGN_OR_RETURN(proof, prove_command(s, code.as_span(), handles, value, ours, attributes, body));
    }
    if (by.given_) {
      const bool plain = !by_session || by.session_->proof_ == session::proof::password;
      detail::writer a(work_.first(params_at).subspan(auth_at));
      a.u32(static_cast<std::uint32_t>((params_at - auth_at - 4U) & 0xFFFFFFFFU));
      a.u32(by_session ? by.session_->handle_ : 0x40000009U);
      a.sized(by_session ? span<const std::byte>(ours.as_span()) : span<const std::byte>());
      a.u8(attributes);
      a.sized(plain ? value : span<const std::byte>(proof.as_span().first(proof_size)));
    }

    const result<std::size_t> got = transport_(span<const std::byte>(work_.first(size)), work_.subspan(half));
    secure_wipe(work_.first(size));
    if (!got) {
      return reloco::unexpected(got.error());
    }
    if (*got > work_.size() - half) {
      return reloco::unexpected(error::bad_message);
    }
    const span<std::byte> back = work_.subspan(half).first(*got);
    detail::reader r(back);
    const std::uint16_t tag = r.u16();
    const std::uint32_t said = r.u32();
    const std::uint32_t result_code = r.u32();
    if (!r.good() || said != back.size()) {
      return reloco::unexpected(error::bad_message);
    }
    code_ = result_code;
    if (code_ != 0) {
      return reloco::unexpected(error_of(code_));
    }
    if (tag != (by.given_ ? 0x8002 : 0x8001)) {
      return reloco::unexpected(error::bad_message);
    }
    answer out;
    out.handle = what.gives_handle ? r.u32() : 0U;
    if (!by.given_) {
      if (!r.good()) {
        return reloco::unexpected(error::bad_message);
      }
      out.params = detail::reader(r.rest());
      return out;
    }
    const std::size_t params_size = r.u32();
    const span<const std::byte> body = r.raw(params_size);
    const span<const std::byte> nonce = r.sized();
    const std::uint8_t their_attributes = r.u8();
    const span<const std::byte> their_proof = r.sized();
    if (!r.at_end() || nonce.size() != (by_session ? 32U : 0U)) {
      return reloco::unexpected(error::bad_message);
    }
    if (by_session) {
      session &s = *by.session_;
      s.theirs_.as_span().copy_from(nonce);
      const bool proves = proof_size != 0 && s.proof_ != session::proof::password;
      if (proves) {
        RELOCO_ASSIGN_OR_RETURN(
            const sha256_digest right,
            prove_answer(s, code.as_span(), handles[0], after.value_or(value), ours, their_attributes, body));
        if (their_attributes != attributes || !same(their_proof, right.as_span())) {
          return reloco::unexpected(error::security_violation); // somebody else answered
        }
      }
      const session::proof was = s.proof_;
      s.proof_ = s.policy_ ? session::proof::none : was; // a policy has to be met again for the next use
      if ((attributes & 0x40U) != 0) {
        const std::size_t from = what.gives_handle ? 18 : 14;
        RELOCO_RETURN_IF_ERROR(hide(s, handles[0], value, s.theirs_, ours, back.subspan(from).first(params_size)));
      }
    }
    out.params = detail::reader(body);
    return out;
  }

  Transport transport_;
  span<std::byte> work_;
  array<std::byte, 32> seed_;
  std::uint64_t nonces_{0};
  std::uint32_t code_{0};
};

} // namespace reloco::tpm2
