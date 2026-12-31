// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file x509.ipp
 * @brief Out-of-line bodies for `x509.hpp`. Included from it inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS`. Never included directly.
 */

namespace detail::x509 {

struct RELOCO_POINTER algorithm {
  span<const std::byte> oid{};
  optional<der::value> parameters{};
};
[[nodiscard]] inline result<algorithm> read_algorithm(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept {
  der::reader all(in);
  auto parts = all.enter(der::tag::sequence);
  if (!parts || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  algorithm out;
  const auto oid = parts->oid();
  if (!oid) {
    return reloco::unexpected(oid.error());
  }
  out.oid = *oid;
  if (!parts->at_end()) {
    const auto p = parts->next();
    if (!p || !parts->at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    out.parameters = *p;
  }
  return out;
}

/** @brief The last byte of @p oid if it is @p head and one more. */
template <std::size_t N>
[[nodiscard]] constexpr optional<unsigned> last_of(span<const std::byte> oid,
                                                   const array<std::uint8_t, N> &head) noexcept {
  if (oid.size() != N + 1U || !der::is_oid(oid.first(N), head)) {
    return nullopt;
  }
  return std::to_integer<unsigned>(oid[N]);
}
inline constexpr array<std::uint8_t, 8> pkcs1{0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01};
inline constexpr array<std::uint8_t, 2> edwards{0x2B, 0x65};
inline constexpr array<std::uint8_t, 7> ec_key{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01};
inline constexpr array<std::uint8_t, 7> ecdsa_sha2{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03};
inline constexpr array<std::uint8_t, 8> p256{0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07};
inline constexpr array<std::uint8_t, 4> certicom{0x2B, 0x81, 0x04, 0x00};
inline constexpr array<std::uint8_t, 2> extensions{0x55, 0x1D};
inline constexpr array<std::uint8_t, 2> attributes{0x55, 0x04};
inline constexpr array<std::uint8_t, 7> purposes{0x2B, 0x06, 0x01, 0x05, 0x05, 0x07, 0x03};
inline constexpr array<std::uint8_t, 4> any_purpose{0x55, 0x1D, 0x25, 0x00};

inline constexpr array<std::uint8_t, 8> sha2{0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02};

/** @brief 1 for SHA-256, 2 for SHA-384, 3 for SHA-512, and 0 for all else, also with parameters that it has not. */
[[nodiscard]] inline unsigned sha2_kind(der::reader &in) noexcept {
  const auto v = in.next(der::tag::sequence);
  const auto a = v ? read_algorithm(v->whole) : result<algorithm>(reloco::unexpected(v.error()));
  if (!a || (a->parameters.has_value() && a->parameters->kind != der::tag::null)) {
    return 0;
  }
  const unsigned which = last_of(a->oid, sha2).value_or(0U);
  return which <= 3 ? which : 0U;
}
/** @brief The parameters of PSS: [0] the hash, [1] MGF1 with a hash, [2] the size of the salt. */
[[nodiscard]] RELOCO_NOINLINE inline x509_signature_kind pss_kind(const der::value &parameters) noexcept {
  constexpr auto other = x509_signature_kind::rsa_pss;
  if (parameters.kind != der::tag::sequence) {
    return other;
  }
  der::reader all(parameters.content);
  auto first = all.enter(der::context(0, true));
  auto second = all.enter(der::context(1, true));
  auto third = all.enter(der::context(2, true));
  if (!first || !second || !third || !all.at_end()) { // the defaults of what may be left out are SHA-1
    return other;
  }
  auto mask = second->enter(der::tag::sequence);
  const auto mgf1 = mask ? mask->oid() : result<span<const std::byte>>(reloco::unexpected(mask.error()));
  const auto salt = third->integer();
  if (!mgf1 || last_of(*mgf1, pkcs1).value_or(0U) != 8 || !salt) {
    return other;
  }
  const unsigned hash = sha2_kind(*first);
  if (hash == 0 || sha2_kind(*mask) != hash || !first->at_end() || !mask->at_end() || !second->at_end() ||
      !third->at_end() || *salt != 16 + 16 * static_cast<std::int64_t>(hash)) {
    return other;
  }
  return hash == 1   ? x509_signature_kind::rsa_pss_sha256
         : hash == 2 ? x509_signature_kind::rsa_pss_sha384
                     : x509_signature_kind::rsa_pss_sha512;
}

[[nodiscard]] inline result<x509_signature_kind> signature_kind(const algorithm &a) noexcept {
  using kind = x509_signature_kind;
  const auto rsa = last_of(a.oid, pkcs1);
  if (rsa.has_value() && *rsa >= 11 && *rsa <= 13) {
    if (a.parameters.has_value() && (a.parameters->kind != der::tag::null || !a.parameters->content.empty())) {
      return reloco::unexpected(error::bad_message);
    }
    return *rsa == 11 ? kind::rsa_sha256 : *rsa == 12 ? kind::rsa_sha384 : kind::rsa_sha512;
  }
  if (rsa.has_value() && *rsa == 10) {
    return a.parameters.has_value() ? pss_kind(*a.parameters) : kind::rsa_pss;
  }
  kind out = kind::unknown;
  if (const auto ec = last_of(a.oid, ecdsa_sha2); ec.has_value()) {
    out = *ec == 2 ? kind::ecdsa_sha256 : *ec == 3 ? kind::ecdsa_sha384 : *ec == 4 ? kind::ecdsa_sha512 : out;
  } else if (const auto ed = last_of(a.oid, edwards); ed.has_value()) {
    out = *ed == 0x70 ? kind::ed25519 : *ed == 0x71 ? kind::ed448 : out;
  }
  if (out != kind::unknown && a.parameters.has_value()) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}

[[nodiscard]] inline x509_key_kind key_kind(const algorithm &a) noexcept {
  using kind = x509_key_kind;
  if (const auto rsa = last_of(a.oid, pkcs1); rsa.has_value() && *rsa == 1) {
    return kind::rsa;
  }
  if (const auto ed = last_of(a.oid, edwards); ed.has_value() && !a.parameters.has_value()) {
    return *ed == 0x6E ? kind::x25519 : *ed == 0x70 ? kind::ed25519 : *ed == 0x71 ? kind::ed448 : kind::unknown;
  }
  if (der::is_oid(a.oid, ec_key) && a.parameters.has_value() && a.parameters->kind == der::tag::object_identifier) {
    const span<const std::byte> curve = a.parameters->content;
    if (der::is_oid(curve, p256)) {
      return kind::ec_p256;
    }
    if (const auto c = last_of(curve, certicom); c.has_value()) {
      return *c == 0x22 ? kind::ec_p384 : *c == 0x23 ? kind::ec_p521 : kind::unknown;
    }
  }
  return kind::unknown;
}

/** @brief Both steps in one, so that the caller has only the kind. */
[[nodiscard]] RELOCO_NOINLINE inline result<x509_signature_kind>
read_signature_kind(span<const std::byte> in) noexcept {
  const auto a = read_algorithm(in);
  return a ? signature_kind(*a) : result<x509_signature_kind>(reloco::unexpected(a.error()));
}
[[nodiscard]] RELOCO_NOINLINE inline result<x509_key_kind> read_key_kind(span<const std::byte> in) noexcept {
  const auto a = read_algorithm(in);
  return a ? result<x509_key_kind>(key_kind(*a)) : result<x509_key_kind>(reloco::unexpected(a.error()));
}

[[nodiscard]] constexpr char lower(char c) noexcept { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
[[nodiscard]] inline bool same_name(string_view a, string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) {
      return false;
    }
  }
  return true;
}
/** @brief Whether @p pattern, of a certificate, is for @p host. */
[[nodiscard]] inline bool matches_name(string_view pattern, string_view host) noexcept {
  if (pattern.size() > 2 && pattern[0] == '*' && pattern[1] == '.') {
    const std::size_t dot = host.find('.');
    const string_view rest = pattern.substr(1);
    return dot != string_view::npos && dot != 0 && rest.substr(1).find('.') != string_view::npos && // not "*.com"
           same_name(rest, host.substr(dot));
  }
  return !pattern.empty() && same_name(pattern, host);
}
[[nodiscard]] inline string_view as_text(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
  return string_view::from_bytes(bytes);
}

} // namespace detail::x509

// ---- keys and names -----------------------------------------------------------------------------------------------

RELOCO_API result<x509_public_key> x509_public_key::parse(span<const std::byte> in) noexcept {
  der::reader all(in);
  auto parts = all.enter(der::tag::sequence);
  if (!parts || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  const auto a = parts->next(der::tag::sequence);
  const auto kind =
      a ? detail::x509::read_key_kind(a->whole) : result<x509_key_kind>(reloco::unexpected(error::bad_message));
  const auto key = parts->bits();
  if (!kind || !key || key->unused != 0 || !parts->at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  x509_public_key out;
  out.whole_ = in;
  out.bits_ = key->bytes;
  out.kind_ = *kind;
  return out;
}
RELOCO_API result<array<std::byte, 65>> x509_public_key::p256() const noexcept {
  array<std::byte, 65> out{};
  if (kind_ != x509_key_kind::ec_p256 || bits_.size() != out.size() || bits_[0] != std::byte{4}) {
    return reloco::unexpected(error::invalid_argument);
  }
  out.as_span().copy_from(bits_);
  return out;
}
RELOCO_API result<array<std::byte, 97>> x509_public_key::p384() const noexcept {
  array<std::byte, 97> out{};
  if (kind_ != x509_key_kind::ec_p384 || bits_.size() != out.size() || bits_[0] != std::byte{4}) {
    return reloco::unexpected(error::invalid_argument);
  }
  out.as_span().copy_from(bits_);
  return out;
}
RELOCO_API result<rsa_public_key> x509_public_key::rsa() const noexcept {
  if (kind_ != x509_key_kind::rsa) {
    return reloco::unexpected(error::invalid_argument);
  }
  return rsa_public_key::parse(bits_);
}
RELOCO_API result<array<std::byte, 32>> x509_public_key::ed25519() const noexcept {
  array<std::byte, 32> out{};
  if (kind_ != x509_key_kind::ed25519 || bits_.size() != out.size()) {
    return reloco::unexpected(error::invalid_argument);
  }
  out.as_span().copy_from(bits_);
  return out;
}

RELOCO_API optional<string_view> x509_name_part::text() const noexcept {
  const string_view t = detail::x509::as_text(value.content);
  switch (value.kind) {
  case der::tag::utf8_string:
    return t.is_valid_utf8() ? optional<string_view>(t) : optional<string_view>();
  case der::tag::printable_string:
  case der::tag::ia5_string:
  case der::tag::numeric_string:
  case der::tag::visible_string:
    for (const std::byte b : value.content) {
      if (std::to_integer<unsigned>(b) >= 0x80) {
        return nullopt;
      }
    }
    return t;
  default:
    return nullopt;
  }
}

RELOCO_API result<x509_name_part> x509_name::next_part(der::reader &set) noexcept {
  auto pair = set.enter(der::tag::sequence);
  if (!pair) {
    return reloco::unexpected(pair.error());
  }
  const auto oid = pair->oid();
  const auto value = pair->next();
  if (!oid || !value || !pair->at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  return x509_name_part{*oid, *value};
}
RELOCO_API result<x509_name> x509_name::parse(span<const std::byte> in) noexcept {
  der::reader all(in);
  const auto sets = all.enter(der::tag::sequence);
  if (!sets || !all.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  for (der::reader left = *sets; !left.at_end();) {
    auto parts = left.enter(der::tag::set);
    if (!parts || parts->at_end()) {
      return reloco::unexpected(error::bad_message);
    }
    while (!parts->at_end()) {
      if (const auto p = next_part(*parts); !p) {
        return reloco::unexpected(p.error());
      }
    }
  }
  x509_name out;
  out.whole_ = in;
  out.sets_ = *sets;
  return out;
}
RELOCO_API optional<string_view> x509_name::find(std::uint8_t attribute) const noexcept {
  der::reader sets = sets_;
  while (auto parts = sets.enter(der::tag::set)) {
    while (const auto part = next_part(*parts)) {
      if (const auto n = detail::x509::last_of(part->oid, detail::x509::attributes); n.has_value() && *n == attribute) {
        return part->text();
      }
    }
  }
  return nullopt;
}

// ---- certificates -------------------------------------------------------------------------------------------------

RELOCO_API result<x509_certificate> x509_certificate::parse(span<const std::byte> in) noexcept {
  x509_certificate c;
  if (const auto ok = c.read(in); !ok) {
    return reloco::unexpected(ok.error());
  }
  return c;
}

RELOCO_API result<void> x509_certificate::read(span<const std::byte> in) noexcept {
  if (!read_outer(der::reader(in)) || !read_version() || !read_serial() || !read_name(true) || !read_times() ||
      !read_name(false) || !read_key()) {
    return reloco::unexpected(error::bad_message);
  }
  whole_ = in;
  return read_rest();
}

RELOCO_API bool x509_certificate::read_outer(der::reader all) noexcept {
  auto parts = all.enter(der::tag::sequence);
  if (!parts || !all.at_end()) {
    return false;
  }
  if (const auto v = parts->next(der::tag::sequence); v) {
    signed_part_ = v->whole;
    extensions_ = der::reader(v->content);
  } else {
    return false;
  }
  const auto a = parts->next(der::tag::sequence);
  if (!a) {
    return false;
  }
  const auto kind = detail::x509::read_signature_kind(a->whole);
  const auto signature = parts->bits();
  if (!kind || !signature || signature->unused != 0 || !parts->at_end()) {
    return false;
  }
  signature_kind_ = *kind;
  signature_ = signature->bytes;
  serial_ = a->whole; // for read_serial, which has to find the same again
  return true;
}
RELOCO_API bool x509_certificate::read_version() noexcept {
  if (!extensions_.next_is(der::context(0, true))) {
    return true;
  }
  auto v = extensions_.enter(der::context(0, true));
  if (!v) {
    return false;
  }
  const auto n = v->integer();
  if (!n || (*n != 1 && *n != 2) || !v->at_end()) { // 0 is the default, which DER leaves out
    return false;
  }
  version_ = static_cast<unsigned>(*n) + 1U;
  return true;
}
RELOCO_API bool x509_certificate::read_serial() noexcept {
  const auto serial = extensions_.next(der::tag::integer); // some are negative, against the rules
  const auto inner = extensions_.next(der::tag::sequence);
  if (!serial || serial->content.empty() || !inner || !inner->whole.equals(serial_)) {
    return false;
  }
  serial_ = serial->content;
  return true;
}
RELOCO_API bool x509_certificate::read_name(bool issuer) noexcept {
  const auto v = extensions_.next(der::tag::sequence);
  const auto name = v ? x509_name::parse(v->whole) : result<x509_name>(reloco::unexpected(error::bad_message));
  if (!name) {
    return false;
  }
  (issuer ? issuer_ : subject_) = *name;
  return true;
}
RELOCO_API bool x509_certificate::read_times() noexcept {
  auto times = extensions_.enter(der::tag::sequence);
  if (!times) {
    return false;
  }
  const auto from = times->time();
  const auto until = times->time();
  if (!from || !until || !times->at_end()) {
    return false;
  }
  not_before_ = *from;
  not_after_ = *until;
  return true;
}
RELOCO_API bool x509_certificate::read_key() noexcept {
  const auto v = extensions_.next(der::tag::sequence);
  const auto key =
      v ? x509_public_key::parse(v->whole) : result<x509_public_key>(reloco::unexpected(error::bad_message));
  if (!key) {
    return false;
  }
  key_ = *key;
  return true;
}
RELOCO_API result<void> x509_certificate::read_rest() noexcept {
  const auto bad = []() noexcept { return reloco::unexpected(error::bad_message); };
  for (unsigned id = 1; id <= 2; ++id) { // unique identifiers, which nobody uses
    const auto unique = extensions_.maybe(der::context(id, false));
    if (!unique || (unique->has_value() && version_ < 2)) {
      return bad();
    }
  }
  if (extensions_.at_end()) {
    return {};
  }
  auto outer = extensions_.enter(der::context(3, true));
  const auto list = outer ? outer->enter(der::tag::sequence) : result<der::reader>(bad());
  if (!list || list->at_end() || !outer->at_end() || !extensions_.at_end() || version_ != 3) {
    return bad();
  }
  extensions_ = *list;
  return read_extensions();
}

RELOCO_API result<x509_extension> x509_extension::read(der::reader &list) noexcept {
  auto parts = list.enter(der::tag::sequence);
  if (!parts) {
    return reloco::unexpected(parts.error());
  }
  x509_extension out;
  const auto oid = parts->oid();
  if (parts->next_is(der::tag::boolean)) {
    const auto critical = parts->boolean();
    if (!critical || !*critical) { // false is the default, which DER leaves out
      return reloco::unexpected(error::bad_message);
    }
    out.critical = true;
  }
  const auto value = parts->octets();
  if (!oid || !value || !parts->at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  out.oid = *oid;
  out.value = *value;
  return out;
}

RELOCO_API result<void> x509_certificate::read_extensions() noexcept {
  std::uint64_t seen = 0;
  for (der::reader left = extensions_; !left.at_end();) {
    const auto e = x509_extension::read(left);
    if (!e) {
      return reloco::unexpected(e.error());
    }
    bool known = false;
    if (const auto n = detail::x509::last_of(e->oid, detail::x509::extensions); n.has_value() && *n < 64) {
      if ((seen >> *n & 1U) != 0) {
        return reloco::unexpected(error::bad_message); // two could be read in two ways
      }
      seen |= std::uint64_t{1} << *n;
      const auto k = read_known(*n, e->value);
      if (!k) {
        return reloco::unexpected(k.error());
      }
      known = *k;
    }
    unknown_critical_ = unknown_critical_ || (e->critical && !known);
  }
  return {};
}

/** @brief Whether 2.5.29.@p number is one of those that this class has functions for. */
RELOCO_API result<bool> x509_certificate::read_known(unsigned number, span<const std::byte> in) noexcept {
  const auto bad = []() noexcept { return reloco::unexpected(error::bad_message); };
  der::reader all(in);
  switch (number) {
  case 15: { // keyUsage
    const auto b = all.bits();
    if (!b || !all.at_end()) {
      return bad();
    }
    std::uint32_t usage = 0;
    for (unsigned i = 0; i < 9; ++i) {
      usage |= b->test(i) ? std::uint32_t{1} << i : 0U;
    }
    usage_ = usage;
    return true;
  }
  case 17: { // subjectAltName
    const auto names = all.enter(der::tag::sequence);
    if (!names || !all.at_end() || names->at_end()) {
      return bad();
    }
    for (der::reader left = *names; !left.at_end();) {
      if (!left.next()) {
        return bad();
      }
    }
    names_ = *names;
    return true;
  }
  case 19: { // basicConstraints
    auto parts = all.enter(der::tag::sequence);
    if (!parts || !all.at_end()) {
      return bad();
    }
    if (parts->next_is(der::tag::boolean)) {
      const auto b = parts->boolean();
      if (!b || !*b) {
        return bad();
      }
      authority_ = true;
    }
    if (!parts->at_end()) {
      const auto n = parts->integer();
      if (!n || *n < 0 || *n > 0xFFFF || !authority_ || !parts->at_end()) {
        return bad();
      }
      path_length_ = static_cast<std::uint32_t>(*n);
    }
    return true;
  }
  case 37: { // extKeyUsage
    const auto purposes = all.enter(der::tag::sequence);
    if (!purposes || !all.at_end() || purposes->at_end()) {
      return bad();
    }
    for (der::reader left = *purposes; !left.at_end();) {
      if (!left.oid()) {
        return bad();
      }
    }
    purposes_ = *purposes;
    return true;
  }
  default:
    return false;
  }
}

RELOCO_API bool x509_certificate::allows(x509_purpose p) const noexcept {
  if (purposes_.at_end()) {
    return true;
  }
  der::reader left = purposes_;
  while (const auto oid = left.oid()) {
    const auto n = detail::x509::last_of(*oid, detail::x509::purposes);
    if ((n.has_value() && *n == static_cast<unsigned>(p)) || der::is_oid(*oid, detail::x509::any_purpose)) {
      return true;
    }
  }
  return false;
}

RELOCO_API bool x509_certificate::matches_host(string_view host) const noexcept {
  if (!host.empty() && host[host.size() - 1U] == '.') {
    host = host.substr(0, host.size() - 1U);
  }
  const auto v4 = net::detail::parse_ipv4(host);
  const auto v6 = net::detail::parse_ipv6(host);
  der::reader left = names_;
  while (const auto name = left.next()) {
    if (name->kind == der::context(7, false)) {
      if ((v4 && der::is_oid(name->content, *v4)) || (v6 && der::is_oid(name->content, *v6))) {
        return true;
      }
    } else if (name->kind == der::context(2, false) && !v4 && !v6 &&
               detail::x509::matches_name(detail::x509::as_text(name->content), host)) {
      return true;
    }
  }
  return false;
}

RELOCO_API optional<x509_extension> x509_certificate::extension(span<const std::byte> oid) const noexcept {
  der::reader left = extensions_;
  while (const auto e = x509_extension::read(left)) {
    if (e->oid.equals(oid)) {
      return *e;
    }
  }
  return nullopt;
}
