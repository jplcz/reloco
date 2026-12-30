// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file suit.hpp
 * @brief Manifests for updates (IETF SUIT, draft-ietf-suit-manifest-36): signed instructions which say what image is
 * for which device, where to get it, how to install and check it, and how to start it.
 *
 * @code
 * struct my_device : reloco::suit_device {                     // what your device can do; the rest is refused
 *   bool has(const reloco::suit_component &c) noexcept { return c.is("app"); }
 *   bool is(reloco::suit_identity what, reloco::span<const std::byte> id) noexcept;  // our vendor, our class?
 *   reloco::result<void> fetch(const reloco::suit_component &to, const reloco::suit_parameters &p) noexcept;
 *   reloco::result<void> read(const reloco::suit_component &c, std::uint64_t at, reloco::span<std::byte> out) noexcept;
 * };
 *
 * reloco::ecdsa_p256_verifier maker(built_in_key);
 * auto manifest = reloco::suit_open(received, maker, last_sequence);   // checks the signature and the number
 * reloco::suit_processor<my_device> steps(*manifest, work.as_span());
 * auto done = steps.run(device, reloco::suit_procedure::update);
 * if (done) remember(manifest->sequence());                           // the last_sequence of the next time
 * @endcode
 *
 * - `suit_open` is the only way to a `suit_manifest`, so nothing is used before its signature was checked. Signatures
 *   are those of `cose.hpp`; with several, one by the given key is enough.
 * - `received` has to stay, unchanged, as long as the manifest is used: check a copy in RAM, not one in a flash memory
 *   that others can write.
 * - Every procedure begins without parameters, and runs the shared sequence before each section. Unless a check of
 *   the vendor and one of the class passed in it, nothing else runs: `security_violation`.
 * - `fetch`, `copy`, `write`, `swap` and `invoke` may give `try_again`: `run` then gives it too, and `resume` asks for
 *   the same again. So a download needs no thread of its own.
 * - An image counts only after the manifest compared its digest (`suit-condition-image-match`), which reads it back
 *   through `work`; the larger that is, the faster. A manifest that never does so is as good as its author.
 * - Conditions that fail select the next alternative of a `try-each`; a directive that fails ends the procedure.
 *
 * To have the program start only when it is whole, also after a loss of power, let `fetch` write into the
 * `firmware_slots` of `firmware_update.hpp`: `docs/firmware-update.md` shows it.
 *
 * On the machine that builds, `write_suit_update` makes the manifest for one image, and `suit_sign` signs any.
 *
 * Digests are SHA-256, which every device has to support; others are `unsupported_operation`. Encrypted payloads,
 * dependencies and the other extensions in drafts of their own are not here.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro, reloco's own code does the cryptography. It is NOT meant for security:
 * nobody reviewed it, and it is not hardened. Whatever needs to be secure must choose a proper crypto library instead
 * of that fallback (see `digest.hpp`).
 */

#include "array.hpp"
#include "cbor_item.hpp"
#include "constant_time.hpp"
#include "cose.hpp"
#include "detail/compat.hpp"
#include "detail/text_arg.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief The parts of a manifest that have commands. */
enum class suit_section : std::uint8_t {
  shared = 4,
  validate = 7,
  load = 8,
  invoke = 9,
  fetch = 16,
  install = 20,
};

/** @brief What a device asks a manifest to do. */
enum class suit_procedure : std::uint8_t {
  update, ///< `fetch`, `install` and `validate`, as far as they are there.
  boot,   ///< `validate`, `load` and `invoke`.
};

/** @brief Who a manifest is for; the numbers are those of the conditions. */
enum class suit_identity : std::uint8_t { vendor = 1, device_class = 2, device = 24 };

enum class suit_command : std::uint8_t {
  vendor_identifier = 1,
  class_identifier = 2,
  image_match = 3,
  component_slot = 5,
  check_content = 6,
  set_component_index = 12,
  abort = 14,
  try_each = 15,
  write = 18,
  override_parameters = 20,
  fetch = 21,
  copy = 22,
  invoke = 23,
  device_identifier = 24,
  swap = 31,
  run_sequence = 32,
};

/** @brief A part of the device that a manifest is about, such as an image: a name of several pieces. */
struct RELOCO_POINTER suit_component {
  std::size_t index{0};         ///< In the manifest.
  span<const std::byte> name{}; ///< CBOR: strings of bytes, one after the other.

  /** @brief Whether the name is these pieces: `c.is("usr", "bin", "env")`. */
  template <typename... Pieces> [[nodiscard]] bool is(const Pieces &...pieces) const noexcept {
    cbor_item_reader r(name);
    return (piece_is(r, detail::text_arg(pieces).as_bytes()) && ...) && r.at_end();
  }
  /** @brief Whether the name is one piece, these bytes. */
  [[nodiscard]] bool is_bytes(span<const std::byte> piece) const noexcept {
    cbor_item_reader r(name);
    return piece_is(r, piece) && r.at_end();
  }

private:
  [[nodiscard]] static bool piece_is(cbor_item_reader &r, span<const std::byte> wanted) noexcept {
    const auto b = r.bytes();
    return b && b->size() == wanted.size() && b->starts_with(wanted);
  }
};

/** @brief What the commands so far said about one component. Views into the manifest; empty if nothing. */
struct RELOCO_POINTER suit_parameters {
  span<const std::byte> vendor{};       ///< 16 bytes
  span<const std::byte> device_class{}; ///< 16 bytes
  span<const std::byte> device{};       ///< 16 bytes
  span<const std::byte> digest{};       ///< SHA-256 of the image: 32 bytes
  optional<std::uint64_t> size{};       ///< Of the image.
  optional<std::uint64_t> slot{};
  optional<std::uint64_t> source{}; ///< The component to copy from.
  optional<span<const std::byte>> content{};
  string_view uri{};
  span<const std::byte> fetch_arguments{};
  span<const std::byte> invoke_arguments{};
};

/** @brief What happened to one command, for `suit_device::report`. */
struct suit_record {
  suit_section section{suit_section::shared};
  std::int64_t command{0}; ///< A `suit_command`, or a negative number: one of your own.
  std::size_t component{0};
  std::uint64_t policy{0}; ///< What the manifest wants to have reported: bits 0 success, 1 failure, 2 and 3 with more.
  optional<error> failure{};
};

/**
 * @brief What a device can do. Derive from it, and define those functions again that it has: a manifest which needs
 * another ends with `unsupported_operation`. They are not virtual: `suit_processor` knows your type.
 */
struct suit_device {
  /** @brief Whether this component exists here. A manifest with others is `not_found`. */
  [[nodiscard]] bool has(const suit_component & /*c*/) noexcept { return false; }
  /** @brief Whether this is the vendor, class or device that @p id (16 bytes) says. */
  [[nodiscard]] bool is(suit_identity /*what*/, span<const std::byte> /*id*/) noexcept { return false; }
  /** @brief Whether the component is, or will be, in this slot. */
  [[nodiscard]] result<bool> is_slot(const suit_component & /*c*/, std::uint64_t /*slot*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief How large the component is now, where the manifest does not say it. */
  [[nodiscard]] result<std::uint64_t> size(const suit_component & /*c*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief What is in the component from @p at on, for the checks. An error means that the check fails. */
  [[nodiscard]] result<void> read(const suit_component & /*c*/, std::uint64_t /*at*/,
                                  span<std::byte> /*out*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief Gets `p.uri`, of `p.size` bytes, into the component. It may also be in the envelope: `payload`. */
  [[nodiscard]] result<void> fetch(const suit_component & /*to*/, const suit_parameters & /*p*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  [[nodiscard]] result<void> copy(const suit_component & /*to*/, const suit_component & /*from*/,
                                  const suit_parameters & /*p*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  [[nodiscard]] result<void> swap(const suit_component & /*a*/, const suit_component & /*b*/,
                                  const suit_parameters & /*p*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief Makes the component these bytes. */
  [[nodiscard]] result<void> write(const suit_component & /*to*/, span<const std::byte> /*content*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief Starts the component. May return if that is something which comes to an end. */
  [[nodiscard]] result<void> invoke(const suit_component & /*c*/, const suit_parameters & /*p*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief A command of your own, with a negative number. */
  [[nodiscard]] result<void> custom(const suit_component & /*c*/, std::int64_t /*command*/,
                                    const cbor_item & /*argument*/) noexcept {
    return reloco::unexpected(error::unsupported_operation);
  }
  /** @brief Called after each command. */
  void report(const suit_record & /*what*/) noexcept {}
};

class suit_manifest;
namespace detail::suit {
/** @brief What is in a list or a map, @p kind, that is wrapped in bytes. */
[[nodiscard]] RELOCO_NOINLINE inline result<span<const std::byte>>
open_wrapped(span<const std::byte> wrapped RELOCO_LIFETIMEBOUND, cbor_kind kind) noexcept {
  cbor_item_reader r(wrapped);
  auto inner = r.wrapped();
  if (!inner) {
    return reloco::unexpected(inner.error());
  }
  const auto list = inner->next(kind);
  if (!list || !inner->at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  return list->content;
}
[[nodiscard]] inline result<suit_manifest> read_envelope(span<const std::byte> envelope,
                                                         std::uint64_t lowest_sequence) noexcept;
} // namespace detail::suit

/** @brief A manifest whose signature is good; see `suit_open`. Refers to the bytes that it was read from. */
class RELOCO_POINTER suit_manifest {
public:
  /** @brief Higher is newer. */
  [[nodiscard]] std::uint64_t sequence() const noexcept { return sequence_; }
  [[nodiscard]] std::size_t component_count() const noexcept { return count_; }
  /** @brief `out_of_range` if there are not so many. */
  [[nodiscard]] result<suit_component> component(std::size_t index) const noexcept {
    result<suit_component> out{suit_component()};
    cbor_item_reader r(components_);
    for (std::size_t i = 0; index < count_ && !r.at_end(); ++i) {
      const auto c = r.array();
      if (c && i == index) {
        out->index = index;
        out->name = c->rest();
        return out;
      }
    }
    out = reloco::unexpected(error::out_of_range);
    return out;
  }
  /** @brief The commands of a section; empty if it has none. `not_found` if it was cut off to send less. */
  [[nodiscard]] result<span<const std::byte>> commands(suit_section s) const noexcept {
    const auto label = static_cast<std::int64_t>(s);
    span<const std::byte> from = item(s == suit_section::shared ? common_ : body_, label);
    if (from.empty()) {
      return span<const std::byte>();
    }
    if (is_severed(from) && (s == suit_section::fetch || s == suit_section::install)) {
      from = item(envelope_, label); // its digest was checked
      if (from.empty()) {
        return reloco::unexpected(error::not_found);
      }
    }
    return detail::suit::open_wrapped(from, cbor_kind::array);
  }
  /** @brief Bytes that came in the same envelope, for a `uri` such as "#app". They are **not signed**: the check of
   * the digest in the manifest is what makes them good. */
  [[nodiscard]] optional<span<const std::byte>> payload(string_view uri) const noexcept {
    cbor_item_reader r(envelope_);
    while (!r.at_end()) {
      const auto p = r.pair();
      if (!p) {
        break;
      }
      if (p->key.kind == cbor_kind::text && p->value.kind == cbor_kind::bytes && p->key.content.size() == uri.size() &&
          p->key.content.starts_with(uri.as_bytes())) {
        return p->value.content;
      }
    }
    return nullopt;
  }
  /** @brief The pairs of the manifest as they are, for `cbor_find`: also what is not here. */
  [[nodiscard]] span<const std::byte> body() const noexcept { return body_; }

private:
  friend result<suit_manifest> detail::suit::read_envelope(span<const std::byte> envelope,
                                                           std::uint64_t lowest_sequence) noexcept;
  suit_manifest() noexcept = default;

  /** The value for @p label as it is in the input; empty if there is none. */
  [[nodiscard]] RELOCO_NOINLINE static span<const std::byte> item(span<const std::byte> map RELOCO_LIFETIMEBOUND,
                                                                  std::int64_t label) noexcept {
    const auto found = cbor_find(map, label);
    return found ? found->whole : span<const std::byte>();
  }
  /** Whether a section is only a digest, and itself elsewhere. */
  [[nodiscard]] static bool is_severed(span<const std::byte> section) noexcept {
    return cbor_item_reader(section).next_is(cbor_kind::array);
  }
  [[nodiscard]] result<void> read_field(std::int64_t label, const cbor_item &v) noexcept;
  [[nodiscard]] result<void> read_components() noexcept;
  [[nodiscard]] result<void> fill(span<const std::byte> envelope RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  std::uint64_t lowest_sequence) noexcept;

  span<const std::byte> envelope_{}; // the pairs in it
  span<const std::byte> body_{};     // the pairs of the manifest
  span<const std::byte> common_{};   // the pairs of suit-common
  span<const std::byte> components_{};
  std::uint64_t sequence_{0};
  std::size_t count_{0};
  bool has_version_{false};
  bool has_sequence_{false};
};

namespace detail::suit {

inline constexpr std::int64_t authentication = 2;
inline constexpr std::int64_t manifest = 3;
inline constexpr std::uint64_t envelope_tag = 107;
inline constexpr std::int64_t sha256_number = -16;

/** @brief The bytes of a SUIT_Digest, in @p in. */
[[nodiscard]] inline result<span<const std::byte>> read_digest(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
  cbor_item_reader all(in);
  auto list = all.array();
  if (!list || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto algorithm = list->integer();
  const auto bytes = list->bytes();
  if (!algorithm || !bytes) {
    return reloco::unexpected(error::bad_message);
  }
  if (*algorithm != sha256_number) {
    return reloco::unexpected(error::unsupported_operation);
  }
  if (bytes->size() != sizeof(sha256_digest)) {
    return reloco::unexpected(error::bad_message);
  }
  return *bytes;
}

[[nodiscard]] RELOCO_NOINLINE inline result<void> check_digest(span<const std::byte> of,
                                                               span<const std::byte> expected) noexcept {
  const auto actual = sha256(of);
  if (!actual) {
    return reloco::unexpected(actual.error());
  }
  return ct_eq(actual->as_span(), expected).declassify() ? result<void>()
                                                         : reloco::unexpected(error::security_violation);
}

/** @brief Whether one of the pairs in @p pairs has this key. */
[[nodiscard]] RELOCO_NOINLINE inline bool has_key(span<const std::byte> pairs, span<const std::byte> key) noexcept {
  cbor_item_reader r(pairs);
  while (!r.at_end()) {
    const auto p = r.pair();
    if (!p || (p->key.whole.size() == key.size() && p->key.whole.starts_with(key))) {
      return true;
    }
  }
  return false;
}
/** @brief Whether every key is there once: otherwise this and another reader could see different things. */
[[nodiscard]] RELOCO_NOINLINE inline bool keys_are_unique(span<const std::byte> pairs) noexcept {
  cbor_item_reader r(pairs);
  while (!r.at_end()) {
    const std::size_t before = pairs.size() - r.rest().size();
    const auto p = r.pair();
    if (!p || has_key(pairs.first(before), p->key.whole)) {
      return false;
    }
  }
  return true;
}

/** @brief The pairs of an envelope, which may have a tag. */
[[nodiscard]] RELOCO_NOINLINE inline result<span<const std::byte>>
open_envelope(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
  cbor_item_reader all(in);
  if (all.next_is(cbor_kind::tag)) {
    const auto tag = all.tag();
    if (!tag || *tag != envelope_tag) {
      return reloco::unexpected(error::bad_message);
    }
  }
  const auto map = all.map();
  if (!map) {
    return reloco::unexpected(map.error());
  }
  if (!all.at_end() || !keys_are_unique(map->rest())) {
    return reloco::unexpected(error::bad_message);
  }
  return map->rest();
}

/** @brief The signed parts of an envelope. */
struct RELOCO_POINTER envelope_parts {
  cbor_item_reader blocks{};        ///< The signatures.
  span<const std::byte> digest{};   ///< Signed.
  span<const std::byte> manifest{}; ///< With the head of its bytes, as the digest has it.
};
[[nodiscard]] RELOCO_NOINLINE inline result<span<const std::byte>>
wrapped_in(span<const std::byte> envelope RELOCO_LIFETIMEBOUND, std::int64_t label) noexcept {
  const auto found = cbor_find(envelope, label);
  if (!found || found->kind != cbor_kind::bytes) {
    return reloco::unexpected(error::bad_message);
  }
  return found->whole;
}
[[nodiscard]] RELOCO_NOINLINE inline result<envelope_parts>
take_apart(span<const std::byte> envelope RELOCO_LIFETIMEBOUND) noexcept {
  const auto pairs = open_envelope(envelope);
  if (!pairs) {
    return reloco::unexpected(pairs.error());
  }
  const auto auth = wrapped_in(*pairs, authentication);
  const auto body = wrapped_in(*pairs, manifest);
  if (!auth || !body) {
    return reloco::unexpected(error::bad_message);
  }
  const auto list = open_wrapped(*auth, cbor_kind::array);
  if (!list) {
    return reloco::unexpected(list.error());
  }
  envelope_parts out;
  out.manifest = *body;
  out.blocks = cbor_item_reader(*list);
  const auto digest = out.blocks.bytes();
  if (!digest) {
    return reloco::unexpected(digest.error());
  }
  out.digest = *digest;
  return out;
}

/** @brief Whether the digest in the envelope is that of the manifest, and @p check, which gets one signature and the
 * digest, takes one of the signatures. */
template <typename Check>
[[nodiscard]] result<void> authenticate(span<const std::byte> envelope, Check &check) noexcept {
  auto parts = take_apart(envelope);
  if (!parts) {
    return reloco::unexpected(parts.error());
  }
  error why = error::security_violation;
  bool good = false;
  while (!parts->blocks.at_end() && !good) {
    const auto block = parts->blocks.bytes();
    if (!block) {
      return reloco::unexpected(block.error());
    }
    const result<void> ok = check(*block, parts->digest);
    good = ok.has_value();
    if (!ok && ok.error() == error::capacity_exceeded) {
      why = ok.error(); // not a wrong signature: there was not enough room to check it
    }
  }
  if (!good) {
    return reloco::unexpected(why);
  }
  const auto expected = read_digest(parts->digest);
  return expected ? check_digest(parts->manifest, *expected) : reloco::unexpected(expected.error());
}

template <typename Verifier> struct check_sign1 {
  Verifier &key;
  span<std::byte> work;
  [[nodiscard]] RELOCO_NOINLINE result<void> operator()(span<const std::byte> block,
                                                        span<const std::byte> digest) noexcept {
    const auto m = cose_message::parse(block);
    if (!m) {
      return reloco::unexpected(m.error());
    }
    if (!m->is_detached()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto ok = cose_verify1(*m, key, work, {}, digest);
    return ok ? result<void>() : reloco::unexpected(ok.error());
  }
};

struct check_mac0 {
  span<const std::byte> key;
  [[nodiscard]] RELOCO_NOINLINE result<void> operator()(span<const std::byte> block,
                                                        span<const std::byte> digest) noexcept {
    const auto m = cose_message::parse(block);
    if (!m) {
      return reloco::unexpected(m.error());
    }
    if (!m->is_detached()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto ok = cose_verify_mac0(*m, key, {}, digest);
    return ok ? result<void>() : reloco::unexpected(ok.error());
  }
};

} // namespace detail::suit

RELOCO_NOINLINE inline result<void> suit_manifest::read_field(std::int64_t label, const cbor_item &v) noexcept {
  switch (label) {
  case 1:
    has_version_ = v.kind == cbor_kind::unsigned_integer && v.value == 1;
    return has_version_ ? result<void>() : reloco::unexpected(error::unsupported_operation);
  case 2:
    sequence_ = v.value;
    has_sequence_ = v.kind == cbor_kind::unsigned_integer;
    return has_sequence_ ? result<void>() : reloco::unexpected(error::bad_message);
  case 3: {
    const auto common = detail::suit::open_wrapped(v.whole, cbor_kind::map);
    if (!common) {
      return reloco::unexpected(common.error());
    }
    common_ = *common;
    return {};
  }
  case 16:
  case 20:
  case 23: {
    const auto severed = is_severed(v.whole) ? item(envelope_, label) : span<const std::byte>();
    if (severed.empty()) {
      return {}; // it is here, or was left out
    }
    const auto expected = detail::suit::read_digest(v.whole);
    return expected ? detail::suit::check_digest(severed, *expected) : reloco::unexpected(expected.error());
  }
  default:
    return {};
  }
}

RELOCO_NOINLINE inline result<void> suit_manifest::read_components() noexcept {
  cbor_item_reader all(item(common_, 2));
  if (all.at_end()) {
    return {};
  }
  const auto list = all.next(cbor_kind::array);
  if (!list) {
    return reloco::unexpected(list.error());
  }
  components_ = list->content;
  count_ = static_cast<std::size_t>(list->value); // each has a byte at least
  cbor_item_reader c(components_);
  while (!c.at_end()) {
    auto name = c.array();
    if (!name) {
      return reloco::unexpected(name.error());
    }
    while (!name->at_end()) {
      if (const auto piece = name->bytes(); !piece) {
        return reloco::unexpected(piece.error());
      }
    }
  }
  return {};
}

RELOCO_NOINLINE inline result<void> suit_manifest::fill(span<const std::byte> envelope,
                                                        std::uint64_t lowest_sequence) noexcept {
  const auto pairs = detail::suit::open_envelope(envelope);
  if (!pairs) {
    return reloco::unexpected(pairs.error());
  }
  envelope_ = *pairs;
  const auto map = detail::suit::open_wrapped(item(envelope_, detail::suit::manifest), cbor_kind::map);
  if (!map) {
    return reloco::unexpected(map.error());
  }
  body_ = *map;
  cbor_item_reader r(body_);
  std::int64_t before = 0;
  while (!r.at_end()) {
    const auto label = r.integer();
    if (!label || *label <= before) { // in order, so each is there once
      return reloco::unexpected(error::bad_message);
    }
    before = *label;
    const auto value = r.next();
    if (!value) {
      return reloco::unexpected(value.error());
    }
    if (auto ok = read_field(before, *value); !ok) {
      return ok;
    }
  }
  if (!has_version_ || !has_sequence_) {
    return reloco::unexpected(error::bad_message);
  }
  if (sequence_ < lowest_sequence) {
    return reloco::unexpected(error::permission_denied);
  }
  return read_components();
}

namespace detail::suit {
[[nodiscard]] inline result<suit_manifest> read_envelope(span<const std::byte> envelope RELOCO_LIFETIMEBOUND,
                                                         std::uint64_t lowest_sequence) noexcept {
  result<suit_manifest> out{suit_manifest()};
  if (auto ok = out->fill(envelope, lowest_sequence); !ok) {
    out = reloco::unexpected(ok.error());
  }
  return out;
}
} // namespace detail::suit

/** @brief How many bytes of `work` it takes to check or make a signature with Ed25519; ECDSA needs none. */
inline constexpr std::size_t suit_work_size = cose_work_size(40);

/**
 * @brief The manifest in @p envelope, if it is signed by the owner of @p key (a verifier of `signature.hpp`).
 *
 * `security_violation` if it is not; `permission_denied` if its sequence number is lower than @p lowest_sequence: give
 * the one of the manifest that was installed last. `bad_message` and `unsupported_operation` for what is no manifest,
 * or not one for this code. @p work is `suit_work_size` bytes, for Ed25519.
 */
template <typename Verifier>
[[nodiscard]] result<suit_manifest> suit_open(span<const std::byte> envelope RELOCO_LIFETIMEBOUND, Verifier &key,
                                              std::uint64_t lowest_sequence, span<std::byte> work = {}) noexcept {
  detail::suit::check_sign1<Verifier> check{key, work};
  if (auto ok = detail::suit::authenticate(envelope, check); !ok) {
    return reloco::unexpected(ok.error());
  }
  return detail::suit::read_envelope(envelope, lowest_sequence);
}

/** @brief As `suit_open`, for a manifest with an HMAC-SHA-256 by the secret @p key: who can check it can also make it.
 */
[[nodiscard]] inline result<suit_manifest> suit_open_mac(span<const std::byte> envelope RELOCO_LIFETIMEBOUND,
                                                         span<const std::byte> key,
                                                         std::uint64_t lowest_sequence) noexcept {
  detail::suit::check_mac0 check{key};
  if (auto ok = detail::suit::authenticate(envelope, check); !ok) {
    return reloco::unexpected(ok.error());
  }
  return detail::suit::read_envelope(envelope, lowest_sequence);
}

/**
 * @brief Does what a manifest says, on a @p Device (see `suit_device`).
 *
 * It has the parameters of @p Components components, about 200 bytes each, and the place in @p Depth sequences within
 * each other; a manifest that needs more is `capacity_exceeded`. No recursion, no allocation.
 */
template <typename Device, std::size_t Components = 1, std::size_t Depth = 4> class RELOCO_POINTER suit_processor {
  static_assert(Components > 0 && Components <= 255 && Depth > 0 && Depth <= 255, "suit_processor: 1 to 255 of each");

public:
  /** @brief @p work is for the checks of images, of any size but 0. */
  suit_processor(const suit_manifest &manifest, span<std::byte> work RELOCO_LIFETIMEBOUND) noexcept
      : manifest_(manifest), work_(work) {}

  /** @brief Does @p what from its start. After `try_again`, `resume`; after any other error, it is over. */
  [[nodiscard]] result<void> run(Device &device, suit_procedure what) noexcept {
    procedure_ = what;
    step_ = 0;
    depth_ = 0;
    params_ = {};
    if (auto ok = check_components(device); !ok) {
      return ok;
    }
    running_ = true;
    return resume(device);
  }
  /** @brief Goes on after `try_again`. `invalid_state` if there is nothing to go on with. */
  [[nodiscard]] result<void> resume(Device &device) noexcept {
    if (!running_) {
      return reloco::unexpected(error::invalid_state);
    }
    running_ = false;
    for (;;) {
      if (depth_ == 0) {
        const auto more = next_section();
        if (!more) {
          return reloco::unexpected(more.error());
        }
        if (!*more) {
          return {};
        }
        continue;
      }
      if (auto ok = one_command(device); !ok) {
        running_ = ok.error() == error::try_again && depth_ != 0;
        return ok;
      }
    }
  }
  /** @brief What was running last: with an error, the section where it happened. */
  [[nodiscard]] suit_section section() const noexcept { return section_; }

private:
  // To which components the commands apply.
  enum class pick : std::uint8_t { none, one, all, list };
  struct selection {
    pick what{pick::none};
    std::size_t index{0};
    span<const std::byte> list{};
  };
  enum class origin : std::uint8_t { section, run, attempt };
  struct frame {
    span<const std::byte> rest{}; // commands to come
    selection chosen{};           // for these
    std::size_t position{0};      // in `chosen`, for the command that comes next
    origin from{origin::section};
    bool soft{false};               // a condition that fails ends only this sequence
    std::size_t started{0};         // the component it began with
    span<const std::byte> others{}; // the alternatives after this one
  };

  [[nodiscard]] result<void> check_components(Device &device) const noexcept {
    const std::size_t n = manifest_.component_count();
    if (n == 0) {
      return reloco::unexpected(error::bad_message);
    }
    if (n > Components) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < n; ++i) {
      const auto c = manifest_.component(i);
      if (!c) {
        return reloco::unexpected(c.error());
      }
      if (!device.has(*c)) {
        return reloco::unexpected(error::not_found);
      }
    }
    return {};
  }

  /** The next section with something in it, or false. Each comes after the shared one, and starts anew. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> next_section() noexcept {
    constexpr array<suit_section, 6> plan{{suit_section::fetch, suit_section::install, suit_section::validate,
                                           suit_section::validate, suit_section::load, suit_section::invoke}};
    for (; step_ < 6; ++step_) {
      const suit_section wanted = plan[(procedure_ == suit_procedure::boot ? 3U : 0U) + step_ / 2];
      const bool shared = step_ % 2 == 0;
      const auto own = manifest_.commands(wanted);
      if (!own) {
        section_ = wanted;
        return reloco::unexpected(own.error());
      }
      if (own->empty()) {
        continue;
      }
      if (!shared && !(is_vendor_ && is_class_)) {
        return reloco::unexpected(error::security_violation);
      }
      section_ = shared ? suit_section::shared : wanted;
      if (shared) {
        params_ = {};
        is_vendor_ = false;
        is_class_ = false;
      }
      const auto commands = shared ? manifest_.commands(suit_section::shared) : own;
      if (!commands) {
        return reloco::unexpected(commands.error());
      }
      ++step_;
      frame f;
      f.rest = *commands;
      if (manifest_.component_count() == 1) {
        f.chosen.what = pick::one;
      }
      frames_[0] = f;
      depth_ = 1;
      return true;
    }
    return false;
  }

  [[nodiscard]] frame &top() noexcept RELOCO_LIFETIMEBOUND { return frames_[depth_ - 1]; }

  /** The component that the next command is for; empty after the last. */
  [[nodiscard]] RELOCO_NOINLINE result<optional<std::size_t>> current() const noexcept {
    const selection &s = frames_[depth_ - 1].chosen;
    const std::size_t at = frames_[depth_ - 1].position;
    const std::size_t count = manifest_.component_count();
    switch (s.what) {
    case pick::one:
      return at == 0 ? optional<std::size_t>(s.index) : optional<std::size_t>();
    case pick::all:
      return at < count ? optional<std::size_t>(at) : optional<std::size_t>();
    case pick::list: {
      cbor_item_reader r(s.list);
      for (std::size_t i = 0; !r.at_end(); ++i) {
        const auto v = r.unsigned_integer();
        if (!v || *v >= count) {
          return reloco::unexpected(error::bad_message);
        }
        if (i == at) {
          return optional<std::size_t>(static_cast<std::size_t>(*v));
        }
      }
      return optional<std::size_t>();
    }
    case pick::none:
      break;
    }
    return reloco::unexpected(error::bad_message); // no component was set, and there are several
  }

  /** Does the next command for one component, or ends the sequence. */
  [[nodiscard]] RELOCO_NOINLINE result<void> one_command(Device &device) noexcept {
    if (top().rest.empty()) {
      --depth_;
      return {};
    }
    cbor_item_reader r(top().rest);
    const auto command = r.integer();
    if (!command) {
      return reloco::unexpected(command.error());
    }
    const auto argument = r.next();
    if (!argument) {
      return reloco::unexpected(argument.error());
    }
    if (*command == static_cast<std::int64_t>(suit_command::set_component_index)) {
      top().rest = r.rest();
      return choose(*argument);
    }
    const auto index = current();
    if (!index) {
      return reloco::unexpected(index.error());
    }
    if (!*index) { // it was done for all
      top().position = 0;
      top().rest = r.rest();
      return {};
    }
    if (*command == static_cast<std::int64_t>(suit_command::run_sequence)) {
      ++top().position;
      return enter(origin::run, argument->whole, {}, **index);
    }
    if (*command == static_cast<std::int64_t>(suit_command::try_each)) {
      ++top().position;
      if (argument->kind != cbor_kind::array || argument->value < 2) {
        return reloco::unexpected(error::bad_message);
      }
      return attempt(argument->content, **index);
    }
    return simple(device, *command, *argument, **index);
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> choose(const cbor_item &argument) noexcept {
    selection s;
    if (argument.kind == cbor_kind::unsigned_integer) {
      if (argument.value >= manifest_.component_count()) {
        return reloco::unexpected(error::bad_message);
      }
      s.what = pick::one;
      s.index = static_cast<std::size_t>(argument.value);
    } else if (argument.kind == cbor_kind::array) {
      // No more than there are: a small manifest shall not run for ever.
      if (argument.value == 0 || argument.value > manifest_.component_count()) {
        return reloco::unexpected(error::bad_message);
      }
      s.what = pick::list;
      s.list = argument.content;
    } else if (argument.kind == cbor_kind::simple && argument.value == 21) {
      s.what = pick::all;
    } else {
      return reloco::unexpected(error::bad_message);
    }
    top().chosen = s;
    top().position = 0;
    return {};
  }

  /** Starts the sequence in @p wrapped, bytes that are a list. */
  [[nodiscard]] RELOCO_NOINLINE result<void> enter(origin from,
                                                   span<const std::byte> wrapped RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                   span<const std::byte> others RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                   std::size_t index) noexcept {
    if (depth_ == Depth) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    cbor_item_reader r(wrapped);
    auto inner = r.wrapped();
    if (!inner) {
      return reloco::unexpected(inner.error());
    }
    const auto list = inner->array();
    if (!list || !inner->at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    frame &f = frames_[depth_];
    f = frame();
    f.rest = list->rest();
    f.chosen.what = pick::one;
    f.chosen.index = index;
    f.started = index;
    f.from = from;
    f.soft = from == origin::attempt;
    f.others = others;
    ++depth_;
    return {};
  }
  /** Starts the first of @p alternatives. */
  [[nodiscard]] result<void> attempt(span<const std::byte> alternatives RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                     std::size_t index) noexcept {
    cbor_item_reader r(alternatives);
    const auto one = r.next();
    if (!one) {
      return reloco::unexpected(one.error());
    }
    if (one->is_null()) { // do nothing, and go on
      return r.finish();
    }
    return enter(origin::attempt, one->whole, r.rest(), index);
  }
  /** A condition failed: ends sequences, up to one that can bear it. */
  [[nodiscard]] result<void> failed(error why) noexcept {
    while (depth_ > 1) {
      const origin from = top().from;
      const bool soft = top().soft;
      const std::size_t started = top().started;
      const span<const std::byte> others = top().others;
      --depth_;
      if (from == origin::run) {
        if (soft) {
          return {};
        }
        continue; // the sequence around it fails as well
      }
      if (!soft) {
        break; // the author wants no other alternative
      }
      if (!others.empty()) {
        return attempt(others, started);
      }
    }
    depth_ = 0;
    return reloco::unexpected(why);
  }

  /** A command that has no sequences in it. */
  [[nodiscard]] RELOCO_NOINLINE result<void> simple(Device &device, std::int64_t number, const cbor_item &argument,
                                                    std::size_t index) noexcept {
    if (number == static_cast<std::int64_t>(suit_command::override_parameters)) {
      if (argument.kind != cbor_kind::map) {
        return reloco::unexpected(error::bad_message);
      }
      ++top().position;
      return set_parameters(argument.content, index);
    }
    if (number > 0 && argument.kind != cbor_kind::unsigned_integer) {
      return reloco::unexpected(error::bad_message);
    }
    const auto c = manifest_.component(index);
    if (!c) {
      return reloco::unexpected(c.error());
    }
    const bool condition = is_condition(number);
    const result<void> done =
        condition ? check(device, static_cast<suit_command>(number), *c) : act(device, number, argument, *c);
    if (!done && !condition && done.error() == error::try_again) {
      return done; // `resume` comes here again
    }
    suit_record record;
    record.section = section_;
    record.command = number;
    record.component = index;
    record.policy = number > 0 ? argument.value : 0;
    if (!done) {
      record.failure = done.error();
    }
    device.report(record);
    ++top().position;
    return done || !condition ? done : failed(done.error());
  }

  [[nodiscard]] static constexpr bool is_condition(std::int64_t number) noexcept {
    return number == 1 || number == 2 || number == 3 || number == 5 || number == 6 || number == 14 || number == 24;
  }

  [[nodiscard]] RELOCO_NOINLINE result<void> set_parameters(span<const std::byte> map RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                                            std::size_t index) noexcept {
    cbor_item_reader r(map);
    while (!r.at_end()) {
      const auto pair = r.pair();
      const auto label = pair ? pair->key.as_integer() : result<std::int64_t>(reloco::unexpected(pair.error()));
      if (!label) {
        return reloco::unexpected(label.error());
      }
      if (*label < 0) {
        continue; // the author's own: a hint, which standard commands do not need
      }
      if (auto ok = set_parameter(*label, pair->value, index); !ok) {
        return ok;
      }
    }
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void>
  set_parameter(std::int64_t label, const cbor_item &v RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t index) noexcept {
    const bool bytes = v.kind == cbor_kind::bytes;
    const bool number = v.kind == cbor_kind::unsigned_integer;
    const bool truth = v.kind == cbor_kind::simple && (v.value == 20 || v.value == 21);
    bool good = false;
    switch (label) {
    case 1:
      if (v.kind == cbor_kind::tag) {
        return reloco::unexpected(error::unsupported_operation); // a number of an enterprise instead of a UUID
      }
      params_[index].vendor = v.content;
      good = bytes && v.content.size() == 16;
      break;
    case 2:
      params_[index].device_class = v.content;
      good = bytes && v.content.size() == 16;
      break;
    case 24:
      params_[index].device = v.content;
      good = bytes && v.content.size() == 16;
      break;
    case 3: {
      const auto digest = detail::suit::read_digest(v.content);
      if (!bytes || !digest) {
        return reloco::unexpected(bytes ? digest.error() : error::bad_message);
      }
      params_[index].digest = *digest;
      good = true;
      break;
    }
    case 5:
      params_[index].slot = v.value;
      good = number;
      break;
    case 12: // strict order: this always does one after the other
      good = truth;
      break;
    case 13:
      good = truth && depth_ > 1;
      top().soft = v.value == 21;
      break;
    case 14:
      params_[index].size = v.value;
      good = number;
      break;
    case 18:
      params_[index].content = v.content;
      good = bytes;
      break;
    case 21: {
      cbor_item_reader r(v.whole);
      const auto uri = r.text();
      if (!uri) {
        return reloco::unexpected(uri.error());
      }
      params_[index].uri = *uri;
      good = true;
      break;
    }
    case 22:
      params_[index].source = v.value;
      good = number && v.value < manifest_.component_count();
      break;
    case 23:
      params_[index].invoke_arguments = v.content;
      good = bytes;
      break;
    case 25:
      params_[index].fetch_arguments = v.content;
      good = bytes;
      break;
    default:
      return reloco::unexpected(error::unsupported_operation);
    }
    return good ? result<void>() : reloco::unexpected(error::bad_message);
  }

  /** A condition: why it failed, if it did. */
  [[nodiscard]] result<void> check(Device &device, suit_command what, const suit_component &c) noexcept {
    const suit_parameters &p = params_[c.index];
    switch (what) {
    case suit_command::vendor_identifier:
      return check_identity(device, suit_identity::vendor, p.vendor);
    case suit_command::class_identifier:
      return check_identity(device, suit_identity::device_class, p.device_class);
    case suit_command::device_identifier:
      return check_identity(device, suit_identity::device, p.device);
    case suit_command::component_slot: {
      const auto here = p.slot ? device.is_slot(c, *p.slot) : result<bool>(false);
      if (!here) {
        return reloco::unexpected(here.error());
      }
      return *here ? result<void>() : reloco::unexpected(error::not_found);
    }
    case suit_command::image_match:
      return check_image(device, c, p);
    case suit_command::check_content:
      return check_content(device, c, p);
    default:
      return reloco::unexpected(error::operation_canceled); // suit-condition-abort
    }
  }
  [[nodiscard]] result<void> check_identity(Device &device, suit_identity what, span<const std::byte> id) noexcept {
    if (id.empty() || !device.is(what, id)) {
      return reloco::unexpected(error::no_such_device);
    }
    is_vendor_ = is_vendor_ || what == suit_identity::vendor;
    is_class_ = is_class_ || what == suit_identity::device_class;
    return {};
  }
  /** Reads a piece for a check, which does not wait. */
  [[nodiscard]] static result<void> read(Device &device, const suit_component &c, std::uint64_t at,
                                         span<std::byte> out) noexcept {
    const result<void> ok = device.read(c, at, out);
    return ok || ok.error() != error::try_again ? ok : reloco::unexpected(error::io_error);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> check_image(Device &device, const suit_component &c,
                                                         const suit_parameters &p) const noexcept {
    if (p.digest.empty()) {
      return reloco::unexpected(error::security_violation);
    }
    if (work_.empty()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const auto size = p.size ? result<std::uint64_t>(*p.size) : device.size(c);
    if (!size) {
      return reloco::unexpected(size.error());
    }
    sha256_hasher hash;
    for (std::uint64_t at = 0; at < *size;) {
      const span<std::byte> piece =
          work_.first(static_cast<std::size_t>(std::min<std::uint64_t>(work_.size(), *size - at)));
      if (auto ok = read(device, c, at, piece); !ok) {
        return ok;
      }
      hash.update(piece);
      at += piece.size();
    }
    const auto digest = hash.finish();
    if (!digest) {
      return reloco::unexpected(digest.error());
    }
    return ct_eq(digest->as_span(), p.digest).declassify() ? result<void>()
                                                           : reloco::unexpected(error::security_violation);
  }
  /** Compares all of it, whatever is found: how long it takes tells nothing. */
  [[nodiscard]] RELOCO_NOINLINE result<void> check_content(Device &device, const suit_component &c,
                                                           const suit_parameters &p) const noexcept {
    if (!p.content) {
      return reloco::unexpected(error::security_violation);
    }
    if (work_.empty()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const span<const std::byte> wanted = *p.content;
    const auto size = device.size(c);
    bool same = size ? *size == wanted.size() : size.error() == error::unsupported_operation;
    for (std::size_t at = 0; at < wanted.size();) {
      const span<std::byte> piece = work_.first(std::min(work_.size(), wanted.size() - at));
      if (auto ok = read(device, c, at, piece); !ok) {
        return ok;
      }
      const bool equal = ct_eq(piece, wanted.subspan(at, piece.size())).declassify();
      same = same && equal;
      at += piece.size();
    }
    return same ? result<void>() : reloco::unexpected(error::security_violation);
  }

  /** A directive for the device. */
  [[nodiscard]] result<void> act(Device &device, std::int64_t number, const cbor_item &argument,
                                 const suit_component &c) noexcept {
    if (section_ == suit_section::shared) {
      return reloco::unexpected(error::bad_message); // nobody asked yet whether this is the right device
    }
    if (number < 0) {
      return device.custom(c, number, argument);
    }
    const suit_parameters &p = params_[c.index];
    switch (static_cast<suit_command>(number)) {
    case suit_command::fetch:
      return p.uri.empty() ? reloco::unexpected(error::bad_message) : device.fetch(c, p);
    case suit_command::write:
      return p.content ? device.write(c, *p.content) : reloco::unexpected(error::bad_message);
    case suit_command::copy:
    case suit_command::swap:
      return act_on_two(device, number == static_cast<std::int64_t>(suit_command::copy), c, p);
    case suit_command::invoke:
      return device.invoke(c, p);
    default:
      return reloco::unexpected(error::unsupported_operation);
    }
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> act_on_two(Device &device, bool copy, const suit_component &to,
                                                        const suit_parameters &p) const noexcept {
    if (!p.source) {
      return reloco::unexpected(error::bad_message);
    }
    const auto from = manifest_.component(static_cast<std::size_t>(*p.source));
    if (!from) {
      return reloco::unexpected(from.error());
    }
    return copy ? device.copy(to, *from, p) : device.swap(to, *from, p);
  }

  suit_manifest manifest_;
  span<std::byte> work_;
  array<suit_parameters, Components> params_{};
  array<frame, Depth> frames_{};
  std::size_t depth_{0};
  std::size_t step_{0};
  suit_procedure procedure_{suit_procedure::update};
  suit_section section_{suit_section::shared};
  bool running_{false};
  bool is_vendor_{false};
  bool is_class_{false};
};

/** @brief One image for one kind of device; see `write_suit_update`. */
struct RELOCO_POINTER suit_update {
  std::uint64_t sequence{0};            ///< Higher than that of the last one.
  span<const std::byte> vendor{};       ///< 16 bytes: `uuid::from_name(uuid_namespace::dns, "example.com")`
  span<const std::byte> device_class{}; ///< 16 bytes: `uuid::from_name(vendor, "thermostat 2")`
  string_view component{};              ///< Its name on the device.
  sha256_digest digest{};               ///< Of the image.
  std::uint64_t size{0};                ///< Of the image.
  string_view uri{};                    ///< Where to get it; "#app" for one in the envelope.
  bool invoke{false};                   ///< It is also to be started by this manifest.
};

/** @brief The manifest that has a device fetch one image, and check it. For `suit_sign`. */
[[nodiscard]] inline result<span<const std::byte>>
write_suit_update(const suit_update &u, span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept {
  if (u.vendor.size() != 16 || u.device_class.size() != 16 || u.uri.empty() || u.component.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  cbor_item_writer w(out);
  w.map(u.invoke ? 6 : 5).integer(1).integer(1).integer(2).integer(u.sequence).integer(3);
  const std::size_t common = w.size();
  w.map(2).integer(2).array(1).array(1).bytes(u.component.as_bytes()).integer(4);
  const std::size_t shared = w.size();
  w.array(6).integer(20).map(4).integer(1).bytes(u.vendor).integer(2).bytes(u.device_class).integer(3);
  const std::size_t digest = w.size();
  w.array(2).integer(detail::suit::sha256_number).bytes(u.digest.as_span());
  w.wrap(digest).integer(14).integer(u.size);
  w.integer(1).integer(15).integer(2).integer(15).wrap(shared).wrap(common);
  w.integer(7);
  const std::size_t validate = w.size();
  w.array(2).integer(3).integer(15).wrap(validate);
  if (u.invoke) {
    w.integer(9);
    const std::size_t invoke = w.size();
    w.array(2).integer(23).integer(2).wrap(invoke);
  }
  w.integer(20);
  const std::size_t install = w.size();
  w.array(6).integer(20).map(1).integer(21).text(u.uri).integer(21).integer(2).integer(3).integer(15).wrap(install);
  return w.finish();
}

namespace detail::suit {
/** @brief Of the manifest as it is in the envelope, with the head of its bytes. */
[[nodiscard]] RELOCO_NOINLINE inline result<sha256_digest> digest_of(span<const std::byte> manifest_bytes) noexcept {
  sha256_hasher hash;
  const cbor_head head(cbor_kind::bytes, manifest_bytes.size());
  hash.update(head.as_span()).update(manifest_bytes);
  return hash.finish();
}
/** @brief The envelope; @p sign gets the digest and a place, and gives the signature that it put there. */
template <typename Sign>
[[nodiscard]] result<span<const std::byte>> seal(span<const std::byte> manifest_bytes,
                                                 span<std::byte> out RELOCO_LIFETIMEBOUND, string_view uri,
                                                 span<const std::byte> payload, Sign &sign) noexcept {
  const auto digest = digest_of(manifest_bytes);
  if (!digest) {
    return reloco::unexpected(digest.error());
  }
  cbor_item_writer w(out);
  w.tag(envelope_tag).map(uri.empty() ? 2 : 3).integer(authentication);
  const std::size_t auth = w.size();
  w.array(2);
  const std::size_t wrapped = w.size();
  w.array(2).integer(sha256_number).bytes(digest->as_span());
  const std::size_t digest_size = w.size() - wrapped;
  w.wrap(wrapped);
  const auto so_far = w.finish();
  if (!so_far) {
    return so_far;
  }
  const std::size_t at = w.size();
  const auto block = sign(span<const std::byte>(out.subspan(at - digest_size, digest_size)), out.subspan(at));
  if (!block) {
    return reloco::unexpected(block.error());
  }
  (void)w.take(*block); // where it is already
  w.wrap(at).wrap(auth);
  w.integer(manifest).bytes(manifest_bytes);
  if (!uri.empty()) {
    w.text(uri).bytes(payload);
  }
  return w.finish();
}
} // namespace detail::suit

/**
 * @brief The envelope with @p manifest and its signature by @p key, a signer of `signature.hpp`: what is sent.
 *
 * With @p uri, @p payload goes along in it (see `suit_manifest::payload`). @p work is `suit_work_size` bytes, for
 * Ed25519. `capacity_exceeded` if @p out is too small: about 180 bytes more than what goes in.
 */
template <typename Signer>
[[nodiscard]] result<span<const std::byte>>
suit_sign(span<const std::byte> manifest, Signer &key, span<std::byte> out RELOCO_LIFETIMEBOUND,
          span<std::byte> work = {}, string_view uri = {}, span<const std::byte> payload = {}) noexcept {
  cose_options options;
  options.detached = true;
  auto sign = [&](span<const std::byte> digest, span<std::byte> to) noexcept -> result<std::size_t> {
    const auto done = cose_sign1(key, digest, to, work, options);
    return done ? result<std::size_t>(done->size()) : reloco::unexpected(done.error());
  };
  return detail::suit::seal(manifest, out, uri, payload, sign);
}
/** @brief As `suit_sign`, with the secret that `suit_open_mac` needs. */
[[nodiscard]] inline result<span<const std::byte>>
suit_sign_mac(span<const std::byte> manifest, span<const std::byte> key, span<std::byte> out RELOCO_LIFETIMEBOUND,
              string_view uri = {}, span<const std::byte> payload = {}) noexcept {
  cose_options options;
  options.detached = true;
  auto sign = [&](span<const std::byte> digest, span<std::byte> to) noexcept -> result<std::size_t> {
    const auto done = cose_mac0(key, digest, to, options);
    return done ? result<std::size_t>(done->size()) : reloco::unexpected(done.error());
  };
  return detail::suit::seal(manifest, out, uri, payload, sign);
}

} // namespace reloco
