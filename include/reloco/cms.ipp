// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file cms.ipp
 * @brief Out-of-line bodies for `cms.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS`. Never included directly.
 */

namespace detail::cms {
/** @brief 1.2.840.113549.1.7, of which 1 is data and 2 signed data. */
inline constexpr array<std::uint8_t, 8> types{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x07};
/** @brief 1.2.840.113549.1.9, of which 3 is the content type, 4 the message digest, and 5 the signing time. */
inline constexpr array<std::uint8_t, 9> content_type{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x03};
inline constexpr array<std::uint8_t, 9> message_digest{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x04};
inline constexpr array<std::uint8_t, 9> signing_time{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x09, 0x05};
inline constexpr array<std::uint8_t, 3> key_identifier{0x55, 0x1D, 0x0E};

template <std::size_t N> [[nodiscard]] array<std::byte, N> bytes_of(const array<std::uint8_t, N> &oid) noexcept {
  array<std::byte, N> out{};
  for (std::size_t i = 0; i < N; ++i) {
    out[i] = static_cast<std::byte>(oid[i]);
  }
  return out;
}

/** @brief The signature that a signer names. PKCS #7 has the hash of RSA only with the digest. */
[[nodiscard]] RELOCO_NOINLINE inline result<x509_signature_kind> signature_kind(span<const std::byte> in,
                                                                                cms_digest_kind digest) noexcept {
  using kind = x509_signature_kind;
  const auto a = detail::x509::read_algorithm(in);
  if (!a) {
    return reloco::unexpected(a.error());
  }
  if (detail::x509::last_of(a->oid, detail::x509::pkcs1).value_or(0U) != 1) {
    return detail::x509::signature_kind(*a);
  }
  switch (digest) {
  case cms_digest_kind::sha256:
    return kind::rsa_sha256;
  case cms_digest_kind::sha384:
    return kind::rsa_sha384;
  case cms_digest_kind::sha512:
    return kind::rsa_sha512;
  case cms_digest_kind::unknown:
    break;
  }
  return kind::unknown;
}
/** @brief Whether @p in holds values of @p t only. */
[[nodiscard]] inline bool consists_of(der::reader in, der::tag t) noexcept {
  while (!in.at_end()) {
    if (!in.next(t)) {
      return false;
    }
  }
  return true;
}
} // namespace detail::cms

// ---- signers ------------------------------------------------------------------------------------------------------

RELOCO_API bool cms_signer::read(span<const std::byte> in) noexcept {
  der::reader all(in);
  const auto version = all.integer();
  if (!version || (*version != 1 && *version != 3) || !read_id(all)) {
    return false;
  }
  if (issuer_.has_value() != (*version == 1)) {
    return false;
  }
  const auto digest = all.next(der::tag::sequence);
  const auto attributes = all.maybe(der::context(0, true));
  const auto algorithm = all.next(der::tag::sequence);
  const auto signature = all.octets();
  if (!digest || !attributes || !algorithm || !signature || !read_kinds(digest->whole, algorithm->whole)) {
    return false;
  }
  signature_ = *signature;
  if (attributes->has_value()) {
    signed_ = (*attributes)->whole;
    if ((*attributes)->content.empty() ||
        !detail::cms::consists_of(der::reader((*attributes)->content), der::tag::sequence)) {
      return false;
    }
  }
  const auto others = all.maybe(der::context(1, true));
  if (!others || !all.at_end()) {
    return false;
  }
  if (others->has_value()) {
    unsigned_ = (*others)->whole;
  }
  return true;
}
RELOCO_API bool cms_signer::read_id(der::reader &in) noexcept {
  if (in.next_is(der::context(0, false))) {
    const auto id = in.next();
    if (!id || id->content.empty()) {
      return false;
    }
    id_ = id->content;
    return true;
  }
  auto both = in.enter(der::tag::sequence);
  if (!both) {
    return false;
  }
  const auto name = both->next(der::tag::sequence);
  const auto serial = both->next(der::tag::integer);
  if (!name || !serial || serial->content.empty() || !both->at_end()) {
    return false;
  }
  const auto issuer = x509_name::parse(name->whole);
  if (!issuer) {
    return false;
  }
  issuer_ = *issuer;
  id_ = serial->content;
  return true;
}
RELOCO_API bool cms_signer::read_kinds(span<const std::byte> digest, span<const std::byte> signature) noexcept {
  der::reader in(digest);
  digest_kind_ = static_cast<cms_digest_kind>(detail::x509::sha2_kind(in));
  const auto kind = detail::cms::signature_kind(signature, digest_kind_);
  signature_kind_ = kind.value_or(x509_signature_kind::unknown);
  return kind.has_value();
}

RELOCO_API result<der::value> cms_signer::attribute(span<const std::byte> in, span<const std::byte> oid) noexcept {
  if (in.empty()) {
    return reloco::unexpected(error::not_found);
  }
  optional<der::value> found;
  der::reader outer(in);
  const auto content = outer.next();
  der::reader all = content ? der::reader(content->content) : der::reader();
  while (!all.at_end()) {
    auto one = all.enter(der::tag::sequence);
    if (!one) {
      return reloco::unexpected(error::bad_message);
    }
    const auto type = one->oid();
    auto values = one->enter(der::tag::set);
    if (!type || !values || !one->at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    if (!type->equals(oid)) {
      continue;
    }
    const auto v = values->next();
    if (!v || !values->at_end() || found.has_value()) {
      return reloco::unexpected(error::bad_message);
    }
    found = *v;
  }
  if (!found) {
    return reloco::unexpected(error::not_found);
  }
  return *found;
}
RELOCO_API result<civil_time> cms_signer::signing_time() const noexcept {
  const auto oid = detail::cms::bytes_of(detail::cms::signing_time);
  const auto v = signed_attribute(oid.as_span());
  if (!v) {
    return reloco::unexpected(v.error());
  }
  return der::reader(v->whole).time();
}
RELOCO_API result<span<const std::byte>> cms_signer::message_digest() const noexcept {
  const auto oid = detail::cms::bytes_of(detail::cms::message_digest);
  const auto v = signed_attribute(oid.as_span());
  if (!v) {
    return reloco::unexpected(v.error());
  }
  if (v->kind != der::tag::octet_string) {
    return reloco::unexpected(error::bad_message);
  }
  return v->content;
}
RELOCO_API bool cms_signer::has_content_type() const noexcept {
  const auto oid = detail::cms::bytes_of(detail::cms::content_type);
  const auto v = signed_attribute(oid.as_span());
  return v && v->kind == der::tag::object_identifier && v->content.equals(type_);
}
RELOCO_API bool cms_signer::has_certificate(const x509_certificate &c) const noexcept {
  if (issuer_.has_value()) {
    return c.issuer() == *issuer_ && c.serial().equals(id_);
  }
  const auto oid = detail::cms::bytes_of(detail::cms::key_identifier);
  const auto e = c.extension(oid.as_span());
  if (!e) {
    return false;
  }
  const auto id = der::reader(e->value).octets();
  return id && id->equals(id_);
}

// ---- messages -----------------------------------------------------------------------------------------------------

RELOCO_API result<cms_signed_data> cms_signed_data::parse(span<const std::byte> in) noexcept {
  cms_signed_data out;
  if (const auto ok = out.read(in); !ok) {
    return reloco::unexpected(ok.error());
  }
  return out;
}
RELOCO_API result<void> cms_signed_data::read(span<const std::byte> in) noexcept {
  const auto bad = []() noexcept { return reloco::unexpected(error::bad_message); };
  der::reader all(in);
  auto outer = all.enter(der::tag::sequence);
  if (!outer || !all.at_end()) {
    return bad();
  }
  const auto type = outer->oid();
  if (!type) {
    return bad();
  }
  if (detail::x509::last_of(*type, detail::cms::types).value_or(0U) != 2) {
    return reloco::unexpected(error::unsupported_operation);
  }
  auto inner = outer->enter(der::context(0, true));
  auto message = inner ? inner->enter(der::tag::sequence) : result<der::reader>(bad());
  if (!message || !inner->at_end() || !outer->at_end()) {
    return bad();
  }
  const auto version = message->integer();
  if (!version || *version < 1 || *version > 5) {
    return bad();
  }
  if (!message->next(der::tag::set) || !read_content(*message)) { // the hashes of all signers
    return bad();
  }
  if (message->next_is(der::context(0, true))) {
    const auto v = message->next();
    if (!v) {
      return bad();
    }
    certificates_ = der::reader(v->content);
  }
  if (!message->maybe(der::context(1, true))) { // revocations
    return bad();
  }
  const auto signers = message->enter(der::tag::set);
  if (!signers || !message->at_end() || !detail::cms::consists_of(*signers, der::tag::sequence)) {
    return bad();
  }
  signers_ = *signers;
  return {};
}
RELOCO_API bool cms_signed_data::read_content(der::reader &in) noexcept {
  auto both = in.enter(der::tag::sequence);
  if (!both) {
    return false;
  }
  const auto type = both->oid();
  if (!type) {
    return false;
  }
  type_ = *type;
  if (both->at_end()) {
    return true;
  }
  auto outer = both->enter(der::context(0, true));
  if (!outer || !both->at_end()) {
    return false;
  }
  const auto v = outer->next(); // PKCS #7 has other types than OCTET STRING here; it signs what is in them, too
  if (!v || !outer->at_end()) {
    return false;
  }
  content_ = v->content;
  return true;
}
RELOCO_API bool cms_signed_data::is_data() const noexcept {
  return detail::x509::last_of(type_, detail::cms::types).value_or(0U) == 1;
}
RELOCO_API result<optional<cms_signer>> cms_signed_data::next_signer(der::reader &signers) const noexcept {
  if (signers.at_end()) {
    return optional<cms_signer>();
  }
  const auto v = signers.next(der::tag::sequence);
  cms_signer s;
  if (!v || !s.read(v->content)) {
    return reloco::unexpected(error::bad_message);
  }
  s.type_ = type_;
  return optional<cms_signer>(s);
}
RELOCO_API result<cms_signer> cms_signed_data::first_signer() const noexcept {
  der::reader all = signers_;
  if (all.at_end()) {
    return reloco::unexpected(error::not_found);
  }
  const auto v = all.next(der::tag::sequence);
  cms_signer s;
  if (!v || !s.read(v->content)) {
    return reloco::unexpected(error::bad_message);
  }
  s.type_ = type_;
  return s;
}
RELOCO_API result<x509_certificate> cms_signed_data::find_certificate(const cms_signer &signer) const noexcept {
  der::reader all = certificates_;
  while (!all.at_end()) {
    const auto v = all.next();
    if (!v) {
      return reloco::unexpected(error::bad_message);
    }
    if (v->kind != der::tag::sequence) {
      continue; // other kinds, which nobody uses
    }
    if (const auto c = x509_certificate::parse(v->whole); c && signer.has_certificate(*c)) {
      return *c;
    }
  }
  return reloco::unexpected(error::not_found);
}
