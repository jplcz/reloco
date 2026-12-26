// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls_schannel.hpp
 * @brief TLS for `tls_stream` (`tls.hpp`) by Windows itself (SChannel). Link `secur32` and `crypt32`.
 *
 * @code
 * auto client = io::schannel_tls::client();                       // the certificates Windows trusts
 * auto internal = io::schannel_tls::client(ca_pem);               // only these
 * auto server = io::schannel_tls::server(certificate);            // a PCCERT_CONTEXT with its private key
 * @endcode
 *
 * A server's certificate comes from a Windows certificate store, or from a PFX file by `PFXImportCertStore`: SChannel
 * needs a key that Windows keeps, so there is no way to give it one as PEM.
 *
 * It allows TLS 1.2, and 1.3 where Windows has it (Windows 11, Server 2022), and always checks the server's certificate
 * and name. It does not ask whether a certificate was revoked.
 *
 * Include this file, or `iocp_platform.hpp`, before `<windows.h>` or any other that brings in `winsock.h`.
 */

#if defined(_WIN32) && !defined(RELOCO_KERNEL)

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "tls.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif
#ifndef SCHANNEL_USE_BLACKLISTS
#define SCHANNEL_USE_BLACKLISTS // for SCH_CREDENTIALS, which TLS 1.3 needs
#endif
#include <winsock2.h>

#include <windows.h>

#include <subauth.h>
#include <wincrypt.h>

#include <schannel.h>
#include <security.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

class schannel_tls;

namespace detail {

[[nodiscard]] inline bool is_set(const SecHandle &h) noexcept { // SecIsValidHandle without its casts
  return h.dwLower != static_cast<ULONG_PTR>(-1) && h.dwUpper != static_cast<ULONG_PTR>(-1);
}

/** @brief What the sessions of a `schannel_tls` share, at an address of its own. */
struct schannel_state {
  explicit schannel_state(allocator_ref a RELOCO_LIFETIMEBOUND) noexcept : alloc(a), protocols(a) {}
  schannel_state(const schannel_state &) = delete;
  schannel_state &operator=(const schannel_state &) = delete;
  ~schannel_state() {
    RELOCO_UNSAFE("each is unset, or this object's own") {
      if (detail::is_set(credentials)) {
        (void)::FreeCredentialsHandle(&credentials);
      }
      if (engine != nullptr) {
        ::CertFreeCertificateChainEngine(engine);
      }
      if (trusted != nullptr) {
        (void)::CertCloseStore(trusted, 0);
      }
      if (own != nullptr) {
        (void)::CertFreeCertificateContext(own);
      }
    }
  }

  allocator_ref alloc;
  vector<unsigned char> protocols; // SEC_APPLICATION_PROTOCOLS, or empty
  CredHandle credentials{static_cast<ULONG_PTR>(-1), static_cast<ULONG_PTR>(-1)};
  PCCERT_CONTEXT own{nullptr};
  HCERTSTORE trusted{nullptr};      // the certificates given as PEM
  HCERTCHAINENGINE engine{nullptr}; // which trusts those only
  bool system{false};               // also trust what Windows does
  bool server{false};
  bool ask{false}; // a server that wants a certificate
};

} // namespace detail

/** @brief One side of a connection, for a `tls_stream`. Made by a `schannel_tls`. */
class RELOCO_OWNER schannel_session {
public:
  static constexpr bool thread_safe = true;

  schannel_session(schannel_session &&other) noexcept
      : state_(other.state_), wire_(other.wire_), context_(std::exchange(other.context_, nothing())),
        host_(std::move(other.host_)), address_(other.address_), address_size_(other.address_size_),
        in_(std::move(other.in_)), out_(std::move(other.out_)), token_(std::exchange(other.token_, SecBuffer{})),
        sizes_(other.sizes_), begin_(other.begin_), end_(other.end_), plain_at_(other.plain_at_),
        plain_size_(other.plain_size_), sent_(other.sent_), protocol_(other.protocol_),
        protocol_size_(other.protocol_size_), version_(other.version_), starved_(other.starved_),
        agreed_(other.agreed_), bare_(other.bare_), closing_(other.closing_), failure_(other.failure_) {}
  schannel_session &operator=(schannel_session &&) = delete;
  schannel_session(const schannel_session &) = delete;
  schannel_session &operator=(const schannel_session &) = delete;
  ~schannel_session() {
    drop_token();
    RELOCO_UNSAFE("context_ is unset or this object's own") {
      if (detail::is_set(context_)) {
        (void)::DeleteSecurityContext(&context_);
      }
    }
  }

  // The rest is for tls_stream.

  void attach(tls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_UNSAFE("the wire outlives the session, as attach() requires") { wire_ = std::addressof(wire); }
  }

  [[nodiscard]] result<void> handshake() noexcept {
    while (true) {
      if (!drain()) {
        return reloco::unexpected(error::try_again);
      }
      if (agreed_) {
        return {};
      }
      if (state().server || started()) {
        RELOCO_RETURN_IF_ERROR(more());
      }
      RELOCO_RETURN_IF_ERROR(negotiate());
      if (agreed_) {
        RELOCO_RETURN_IF_ERROR(settle_terms());
      }
    }
  }

  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept {
    while (true) {
      (void)drain(); // an answer to a change of keys
      if (plain_size_ != 0) {
        const std::size_t n = std::min(plain_size_, out.size());
        copy(out, bytes(in_).subspan(plain_at_, n));
        plain_at_ += n;
        plain_size_ -= n;
        return n;
      }
      if (begin_ == end_ || starved_) {
        RELOCO_RETURN_IF_ERROR(more());
      }
      const auto open = decrypt();
      if (!open) {
        return reloco::unexpected(open.error());
      }
      if (!*open) {
        return std::size_t{0};
      }
    }
  }

  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept {
    if (!drain()) {
      return reloco::unexpected(error::try_again);
    }
    const std::size_t n = std::min<std::size_t>(data.size(), sizes_.cbMaximumMessage);
    const span<std::byte> all = bytes(out_);
    copy(all.subspan(sizes_.cbHeader), data.first(n));
    RELOCO_UNSAFE("the three parts are inside out_, which settle_terms() made large enough for them") {
      std::byte *const at = all.data();
      SecBuffer parts[4] = {{sizes_.cbHeader, SECBUFFER_STREAM_HEADER, at},
                            {static_cast<ULONG>(n), SECBUFFER_DATA, at + sizes_.cbHeader},
                            {sizes_.cbTrailer, SECBUFFER_STREAM_TRAILER, at + sizes_.cbHeader + n},
                            {0, SECBUFFER_EMPTY, nullptr}};
      SecBufferDesc message{SECBUFFER_VERSION, 4, parts};
      const SECURITY_STATUS s = ::EncryptMessage(&context_, 0, &message, 0);
      if (s != SEC_E_OK) {
        return reloco::unexpected(error_of(s));
      }
      const std::size_t size = std::size_t{parts[0].cbBuffer} + parts[1].cbBuffer + parts[2].cbBuffer;
      if (wire_->put(all.first(size)) != size) { // tls_stream gives no more than fits
        return reloco::unexpected(error::protocol_error);
      }
    }
    return n;
  }

  [[nodiscard]] result<void> close() noexcept {
    if (!closing_) {
      if (!drain()) {
        return reloco::unexpected(error::try_again);
      }
      closing_ = true;
      DWORD what = SCHANNEL_SHUTDOWN;
      RELOCO_UNSAFE("a goodbye is a control token") { RELOCO_RETURN_IF_ERROR(tell(&what, sizeof what)); }
    }
    return drain() ? result<void>() : result<void>(reloco::unexpected(error::try_again));
  }

  [[nodiscard]] string_view version() const noexcept {
    return (version_ & SP_PROT_TLS1_3) != 0   ? string_view("TLSv1.3")
           : (version_ & SP_PROT_TLS1_2) != 0 ? string_view("TLSv1.2")
                                              : string_view();
  }
  [[nodiscard]] string_view application_protocol() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("settle_terms() stored protocol_size_ characters") {
      return string_view(protocol_.data(), protocol_size_);
    }
  }
  [[nodiscard]] string_view failure() const noexcept RELOCO_LIFETIMEBOUND { return failure_.view(); }

private:
  friend class schannel_tls;
  static constexpr std::size_t record = 17 * 1024; // the largest that TLS allows, with its header
  static constexpr ULONG client_flags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                                        ISC_REQ_STREAM | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_EXTENDED_ERROR |
                                        ISC_REQ_USE_SUPPLIED_CREDS | ISC_REQ_MANUAL_CRED_VALIDATION;
  static constexpr ULONG server_flags = ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | ASC_REQ_CONFIDENTIALITY |
                                        ASC_REQ_STREAM | ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_EXTENDED_ERROR;

  schannel_session(const detail::schannel_state &state RELOCO_LIFETIMEBOUND, vector<wchar_t> host) noexcept
      : state_(std::addressof(state)), host_(std::move(host)), in_(state.alloc), out_(state.alloc) {}

  [[nodiscard]] static CtxtHandle nothing() noexcept {
    return CtxtHandle{static_cast<ULONG_PTR>(-1), static_cast<ULONG_PTR>(-1)};
  }
  [[nodiscard]] const detail::schannel_state &state() const noexcept {
    RELOCO_UNSAFE("the settings outlive their sessions") { return *state_; }
  }
  [[nodiscard]] bool started() const noexcept { return detail::is_set(context_); }
  [[nodiscard]] static span<std::byte> bytes(vector<std::byte> &v RELOCO_LIFETIMEBOUND) noexcept {
    return span<std::byte>(v.data(), v.size());
  }
  static void copy(span<std::byte> to, span<const std::byte> from) noexcept {
    std::copy(from.begin(), from.end(), to.begin());
  }

  void drop_token() noexcept {
    RELOCO_UNSAFE("Windows allocated the token for this object") {
      if (token_.pvBuffer != nullptr) {
        (void)::FreeContextBuffer(token_.pvBuffer);
      }
    }
    token_ = SecBuffer{};
    sent_ = 0;
  }
  /** @brief Passes on what Windows wants sent. @return Whether nothing is left. */
  [[nodiscard]] bool drain() noexcept {
    if (token_.pvBuffer == nullptr) {
      return true;
    }
    RELOCO_UNSAFE("the token has cbBuffer bytes; the wire is attach()'s") {
      const span<const std::byte> all(static_cast<const std::byte *>(token_.pvBuffer), token_.cbBuffer);
      sent_ += wire_->put(all.subspan(sent_));
      if (sent_ != all.size()) {
        return false;
      }
    }
    drop_token();
    return true;
  }
  /** @brief Gets more of what the peer sent, unless what there is has not been looked at. */
  [[nodiscard]] result<void> more() noexcept {
    if (begin_ != end_ && !starved_) {
      return {};
    }
    if (in_.empty()) {
      RELOCO_RETURN_IF_ERROR(in_.try_resize(record));
    }
    if (begin_ != 0) {
      const span<std::byte> all = bytes(in_);
      std::copy(all.begin() + static_cast<std::ptrdiff_t>(begin_), all.begin() + static_cast<std::ptrdiff_t>(end_),
                all.begin());
      end_ -= begin_;
      begin_ = 0;
    }
    if (end_ == in_.size()) {
      return reloco::unexpected(error::protocol_error); // no record is that large
    }
    RELOCO_UNSAFE("the wire is attach()'s, which outlives this") {
      const std::size_t n = wire_->take(bytes(in_).subspan(end_));
      if (n == 0) {
        return reloco::unexpected(wire_->ended() ? error::connection_reset : error::try_again);
      }
      end_ += n;
    }
    starved_ = false;
    return {};
  }

  /** @brief What is in in_ is not a whole message, if it is one at all: something else than TLS may seem to announce a
   * very long one, which would never come. */
  [[nodiscard]] result<void> wait_for_rest() noexcept {
    static constexpr std::size_t header = 5;
    const span<const std::byte> held = bytes(in_).subspan(begin_, end_ - begin_);
    if (held.size() >= header) {
      const auto at = [&held](std::size_t i) noexcept { return std::to_integer<unsigned>(held[i]); };
      if (at(0) < 20 || at(0) > 24 || at(1) != 3 || ((at(3) << 8U) | at(4)) > record - header) {
        failure_ = tls_text(string_view("what the peer sent is not TLS"));
        return reloco::unexpected(error::protocol_error);
      }
    }
    starved_ = true;
    return {};
  }

  /** @brief One step of a handshake, or of what TLS 1.3 does after it, with what is in in_. */
  [[nodiscard]] result<void> negotiate() noexcept {
    RELOCO_UNSAFE("the buffers are in_'s and the settings', and stay as they are during the call; the token is given "
                  "back by drop_token()") {
      const bool first = !started();
      const bool server = state().server;
      const vector<unsigned char> &names = state().protocols;
      const bool offer = first && !names.empty();
      SecBuffer list{};
      if (offer) {
        list = {static_cast<ULONG>(names.size()), SECBUFFER_APPLICATION_PROTOCOLS,
                const_cast<unsigned char *>(names.data())};
      }
      std::byte *const held = in_.empty() ? nullptr : in_.data() + begin_;
      SecBuffer in[3] = {{static_cast<ULONG>(end_ - begin_), SECBUFFER_TOKEN, held},
                         {0, SECBUFFER_EMPTY, nullptr},
                         {0, SECBUFFER_EMPTY, nullptr}};
      if (offer) {
        in[server ? 2 : 0] = list; // a client has nothing else to give yet
      }
      const bool give = !first || server || offer;
      SecBufferDesc input{SECBUFFER_VERSION, !offer ? 2UL : server ? 3UL : 1UL, in};
      const SECURITY_STATUS s = call(give ? &input : nullptr);
      if (s == SEC_E_INCOMPLETE_MESSAGE) {
        drop_token();
        return wait_for_rest();
      }
      if (s == SEC_I_INCOMPLETE_CREDENTIALS && !bare_) { // the server would like a certificate: go on without one
        bare_ = true;
        return {};
      }
      if (s != SEC_E_OK && s != SEC_I_CONTINUE_NEEDED) {
        const error e = error_of(s);
        if (first && server && token_.pvBuffer == nullptr) {
          refuse(s);
        }
        (void)drain(); // tells the peer
        return reloco::unexpected(e);
      }
      std::size_t left = 0;
      for (const SecBuffer &b : in) {
        if (give && b.BufferType == SECBUFFER_EXTRA) {
          left = b.cbBuffer;
        }
      }
      begin_ = first && !server ? end_ : end_ - left;
      agreed_ = agreed_ || s == SEC_E_OK;
      return {};
    }
  }
  /** @brief Tells a client whose greeting Windows refused with @p s, for which it makes no alert. There are no keys
   * yet, so it is sent as it is. */
  void refuse(SECURITY_STATUS s) noexcept {
    constexpr std::byte handshake_failure{40};
    constexpr std::byte no_application_protocol{120};
    const array<std::byte, 7> alert{
        {std::byte{21}, std::byte{3}, std::byte{3}, std::byte{0}, std::byte{2}, // the record
         std::byte{2},                                                          // fatal
         s == SEC_E_APPLICATION_PROTOCOL_MISMATCH ? no_application_protocol : handshake_failure}};
    RELOCO_UNSAFE("the wire is attach()'s") { (void)wire_->put(alert.as_span()); }
  }
  RELOCO_UNSAFE("input is null or describes valid buffers")
  [[nodiscard]] SECURITY_STATUS call(SecBufferDesc *input) noexcept {
    drop_token();
    RELOCO_UNSAFE("the handles are this object's and the settings'; Windows allocates the token, which token_ owns") {
      SecBuffer out[1] = {{0, SECBUFFER_TOKEN, nullptr}};
      SecBufferDesc output{SECBUFFER_VERSION, 1, out};
      ULONG got = 0;
      const bool first = !started();
      CtxtHandle *const old = first ? nullptr : &context_;
      CtxtHandle made = nothing();
      auto *const credentials = const_cast<CredHandle *>(&state().credentials); // not changed
      const SECURITY_STATUS s =
          state().server
              ? ::AcceptSecurityContext(credentials, old, input,
                                        server_flags | (state().ask ? ULONG{ASC_REQ_MUTUAL_AUTH} : ULONG{0}), 0,
                                        first ? &made : &context_, &output, &got, nullptr)
              : ::InitializeSecurityContextW(credentials, old, first ? host_.data() : nullptr, client_flags, 0, 0,
                                             input, 0, first ? &made : &context_, &output, &got, nullptr);
      if (first && (s == SEC_E_OK || s == SEC_I_CONTINUE_NEEDED)) {
        context_ = made;
      }
      if (out[0].pvBuffer != nullptr && out[0].cbBuffer != 0) {
        token_ = out[0];
      } else if (out[0].pvBuffer != nullptr) {
        (void)::FreeContextBuffer(out[0].pvBuffer);
      }
      return s;
    }
  }
  /** @brief Has Windows make a message of @p what, a goodbye or an alert, for drain(). */
  RELOCO_UNSAFE("what points to size bytes that SCHANNEL_CONTROL_TOKEN allows")
  [[nodiscard]] result<void> tell(void *what, ULONG size) noexcept {
    RELOCO_UNSAFE("as this function's contract says; context_ is this object's own") {
      SecBuffer in[1] = {{size, SECBUFFER_TOKEN, what}};
      SecBufferDesc input{SECBUFFER_VERSION, 1, in};
      SECURITY_STATUS s = ::ApplyControlToken(&context_, &input);
      if (s == SEC_E_OK) {
        s = call(nullptr);
      }
      if (s != SEC_E_OK && s != SEC_I_CONTEXT_EXPIRED && s != SEC_I_CONTINUE_NEEDED) {
        return reloco::unexpected(error_of(s));
      }
      return {};
    }
  }

  /** @brief The handshake is done: is it the right peer, and what was agreed? */
  [[nodiscard]] result<void> settle_terms() noexcept {
    if (auto r = check_peer(); !r) {
      agreed_ = false;
      if (drain()) {
        SCHANNEL_ALERT_TOKEN alert{SCHANNEL_ALERT, TLS1_ALERT_FATAL, TLS1_ALERT_BAD_CERTIFICATE};
        RELOCO_UNSAFE("an alert is a control token") { (void)tell(&alert, sizeof alert); }
        (void)drain();
      }
      return r;
    }
    RELOCO_UNSAFE("each query fills the type that belongs to it") {
      SECURITY_STATUS s = ::QueryContextAttributesW(&context_, SECPKG_ATTR_STREAM_SIZES, &sizes_);
      SecPkgContext_ConnectionInfo info{};
      if (s == SEC_E_OK) {
        s = ::QueryContextAttributesW(&context_, SECPKG_ATTR_CONNECTION_INFO, &info);
      }
      if (s != SEC_E_OK) {
        return reloco::unexpected(error_of(s));
      }
      version_ = info.dwProtocol;
      SecPkgContext_ApplicationProtocol name{};
      if (!state().protocols.empty() &&
          ::QueryContextAttributesW(&context_, SECPKG_ATTR_APPLICATION_PROTOCOL, &name) == SEC_E_OK &&
          name.ProtoNegoStatus == SecApplicationProtocolNegotiationStatus_Success) {
        protocol_size_ = std::min<std::size_t>(name.ProtocolIdSize, protocol_.size());
        std::memcpy(protocol_.data(), name.ProtocolId, protocol_size_);
      }
    }
    sizes_.cbMaximumMessage = std::min<unsigned long>(sizes_.cbMaximumMessage, 16 * 1024);
    return out_.try_resize(std::size_t{sizes_.cbHeader} + sizes_.cbMaximumMessage + sizes_.cbTrailer);
  }

  /** @brief @return Whether there may be more: false after the peer's goodbye. */
  [[nodiscard]] result<bool> decrypt() noexcept {
    RELOCO_UNSAFE("the message is inside in_, where Windows leaves its parts") {
      std::byte *const base = in_.data();
      SecBuffer parts[4] = {{static_cast<ULONG>(end_ - begin_), SECBUFFER_DATA, base + begin_},
                            {0, SECBUFFER_EMPTY, nullptr},
                            {0, SECBUFFER_EMPTY, nullptr},
                            {0, SECBUFFER_EMPTY, nullptr}};
      SecBufferDesc message{SECBUFFER_VERSION, 4, parts};
      const SECURITY_STATUS s = ::DecryptMessage(&context_, &message, 0, nullptr);
      if (s == SEC_E_INCOMPLETE_MESSAGE) {
        RELOCO_RETURN_IF_ERROR(wait_for_rest());
        return true;
      }
      if (s != SEC_E_OK && s != SEC_I_CONTEXT_EXPIRED && s != SEC_I_RENEGOTIATE) {
        return reloco::unexpected(error_of(s));
      }
      std::size_t left = 0;
      for (const SecBuffer &b : parts) {
        if (b.BufferType == SECBUFFER_DATA && b.cbBuffer != 0) {
          plain_at_ = static_cast<std::size_t>(static_cast<const std::byte *>(b.pvBuffer) - base);
          plain_size_ = b.cbBuffer;
        } else if (b.BufferType == SECBUFFER_EXTRA) {
          left = b.cbBuffer;
        }
      }
      begin_ = end_ - left;
      if (s == SEC_I_CONTEXT_EXPIRED) {
        return false;
      }
      if (s == SEC_I_RENEGOTIATE) {
        // In TLS 1.3 a ticket or new keys, which Windows wants back as a step of the handshake. In 1.2 the peer wants
        // another handshake: no.
        if ((version_ & SP_PROT_TLS1_3) == 0) {
          return reloco::unexpected(error::protocol_error);
        }
        if (!drain()) {
          return reloco::unexpected(error::protocol_error); // a peer that keeps asking and never reads
        }
        RELOCO_RETURN_IF_ERROR(negotiate());
      }
      return true;
    }
  }

  // ---- the peer's certificate ----

  [[nodiscard]] result<void> check_peer() noexcept {
    if (state().server && !state().ask) {
      return {};
    }
    RELOCO_UNSAFE("the certificate is given to this function, and freed by it") {
      PCCERT_CONTEXT cert = nullptr;
      if (::QueryContextAttributesW(&context_, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &cert) != SEC_E_OK || cert == nullptr) {
        failure_ = tls_text(string_view("the peer showed no certificate"));
        return reloco::unexpected(error::security_violation);
      }
      DWORD why = static_cast<DWORD>(CERT_E_UNTRUSTEDROOT);
      if (state().system) {
        why = check(cert, nullptr);
      }
      if (why != 0 && state().engine != nullptr) {
        why = check(cert, state().engine);
      }
      (void)::CertFreeCertificateContext(cert);
      if (why != 0) {
        describe(why);
        return reloco::unexpected(error::security_violation);
      }
    }
    return {};
  }
  /** @brief @return 0, or what is wrong with @p cert for one who trusts what @p engine does. */
  RELOCO_UNSAFE("cert is valid, and engine is valid or null")
  [[nodiscard]] DWORD check(PCCERT_CONTEXT cert, HCERTCHAINENGINE engine) const noexcept {
    RELOCO_UNSAFE("as this function's contract says; Windows only reads the parameters, and the chain is freed here") {
      const bool server = state().server;
      char usage[] = szOID_PKIX_KP_SERVER_AUTH;
      char client_usage[] = szOID_PKIX_KP_CLIENT_AUTH;
      LPSTR usages[] = {server ? client_usage : usage};
      CERT_CHAIN_PARA want{};
      want.cbSize = sizeof want;
      want.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
      want.RequestedUsage.Usage.cUsageIdentifier = 1;
      want.RequestedUsage.Usage.rgpszUsageIdentifier = usages;
      PCCERT_CHAIN_CONTEXT chain = nullptr;
      if (::CertGetCertificateChain(engine, cert, nullptr, cert->hCertStore, &want, 0, nullptr, &chain) == FALSE) {
        return static_cast<DWORD>(CERT_E_CHAINING);
      }
      HTTPSPolicyCallbackData https{};
      https.cbStruct = sizeof https;
      https.dwAuthType = server ? AUTHTYPE_CLIENT : AUTHTYPE_SERVER;
      const bool address = !server && address_size_ != 0;
      https.fdwChecks = address ? 0x00001000U : 0U; // SECURITY_FLAG_IGNORE_CERT_CN_INVALID: see below
      https.pwszServerName = server ? nullptr : const_cast<wchar_t *>(host_.data());
      CERT_CHAIN_POLICY_PARA policy{};
      policy.cbSize = sizeof policy;
      policy.pvExtraPolicyPara = &https;
      CERT_CHAIN_POLICY_STATUS status{};
      status.cbSize = sizeof status;
      DWORD why = static_cast<DWORD>(CERT_E_CHAINING);
      if (::CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status) != FALSE) {
        why = status.dwError;
      }
      if (why == 0 && chain->TrustStatus.dwErrorStatus != 0) { // the policy lets some things pass
        why = static_cast<DWORD>(CERT_E_CHAINING);
      }
      ::CertFreeCertificateChain(chain);
      if (why == 0 && address && !names_address(cert)) {
        why = static_cast<DWORD>(CERT_E_CN_NO_MATCH);
      }
      return why;
    }
  }
  /** @brief Whether @p cert is for the address host_ is, which Windows does not compare itself. */
  RELOCO_UNSAFE("cert is valid")
  [[nodiscard]] bool names_address(PCCERT_CONTEXT cert) const noexcept {
    RELOCO_UNSAFE("cert is valid, and Windows allocates what it decodes, which is freed here") {
      const CERT_INFO &info = *cert->pCertInfo;
      const CERT_EXTENSION *const e = ::CertFindExtension(szOID_SUBJECT_ALT_NAME2, info.cExtension, info.rgExtension);
      CERT_ALT_NAME_INFO *all = nullptr;
      DWORD size = 0;
      if (e == nullptr ||
          ::CryptDecodeObjectEx(X509_ASN_ENCODING, X509_ALTERNATE_NAME, e->Value.pbData, e->Value.cbData,
                                CRYPT_DECODE_ALLOC_FLAG, nullptr, static_cast<void *>(&all), &size) == FALSE) {
        return false;
      }
      bool found = false;
      for (DWORD i = 0; i < all->cAltEntry; ++i) {
        const CERT_ALT_NAME_ENTRY &name = all->rgAltEntry[i];
        found = found || (name.dwAltNameChoice == CERT_ALT_NAME_IP_ADDRESS && name.IPAddress.cbData == address_size_ &&
                          std::memcmp(name.IPAddress.pbData, address_.data(), address_size_) == 0);
      }
      (void)::LocalFree(all);
      return found;
    }
  }

  /** @brief Keeps Windows's text for @p code, in English if it has it. */
  void describe(DWORD code) noexcept {
    array<char, 160> text{};
    RELOCO_UNSAFE("writes at most text.size() characters") {
      DWORD n = 0;
      for (const DWORD language : {DWORD{0x409}, DWORD{0}}) {
        if (n == 0) {
          n = ::FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS |
                                   FORMAT_MESSAGE_MAX_WIDTH_MASK,
                               nullptr, code, language, text.data(), static_cast<DWORD>(text.size()), nullptr);
        }
      }
      while (n != 0 && text[n - 1] == ' ') {
        --n;
      }
      failure_ = tls_text(n != 0 ? string_view(text.data(), n) : string_view("SChannel gave no text for this"));
    }
  }
  [[nodiscard]] error error_of(SECURITY_STATUS s) noexcept {
    RELOCO_UNSAFE("a status is a code of 32 bits; the wire is attach()'s") {
      describe(static_cast<DWORD>(s));
      return s == SEC_E_INSUFFICIENT_MEMORY              ? error::allocation_failed
             : begin_ == end_ && wire_ && wire_->ended() ? error::connection_reset
                                                         : error::protocol_error;
    }
  }

  value_ptr<const detail::schannel_state> state_;
  value_ptr<tls_wire> wire_{};
  CtxtHandle context_{nothing()};
  vector<wchar_t> host_;               // ends with 0; empty for a server
  array<unsigned char, 16> address_{}; // what host_ is, if it is an address
  std::size_t address_size_{0};
  vector<std::byte> in_;  // from the peer: plain text, then what begin_ and end_ are around
  vector<std::byte> out_; // one message
  SecBuffer token_{};     // for the peer, made by Windows
  SecPkgContext_StreamSizes sizes_{};
  std::size_t begin_{0};
  std::size_t end_{0};
  std::size_t plain_at_{0};
  std::size_t plain_size_{0};
  std::size_t sent_{0}; // of token_
  array<char, 255> protocol_{};
  std::size_t protocol_size_{0};
  DWORD version_{0};
  bool starved_{false}; // what is in in_ is not a whole message
  bool agreed_{false};
  bool bare_{false}; // told Windows to go on without a certificate
  bool closing_{false};
  tls_text failure_{};
};

/** @brief What all connections of a program's client or server have in common: certificates and settings. Set it up
 * first; then any thread may make sessions from it. It must outlive them. */
class RELOCO_OWNER schannel_tls {
  using state_type = detail::schannel_state;

public:
  using session_type = schannel_session;

  /** @brief For a client that trusts the certificates Windows does. */
  [[nodiscard]] static result<schannel_tls>
  client(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      made->state_->system = true;
      RELOCO_RETURN_IF_ERROR(made->acquire());
    }
    return made;
  }
  /** @brief For a client that trusts only the certificates in @p trusted_pem. */
  [[nodiscard]] static result<schannel_tls>
  client(string_view trusted_pem, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(false, alloc);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->trust(trusted_pem));
      RELOCO_RETURN_IF_ERROR(made->acquire());
    }
    return made;
  }
  /** @brief For a server with @p certificate, which has its private key, as one from a certificate store does. Windows
   * finds those that vouch for it in its stores. The caller keeps its own reference. */
  RELOCO_UNSAFE("certificate is null or valid")
  [[nodiscard]] static result<schannel_tls>
  server(PCCERT_CONTEXT certificate, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = make(true, alloc);
    if (made) {
      RELOCO_UNSAFE("as this function's contract says") { RELOCO_RETURN_IF_ERROR(made->set_certificate(certificate)); }
    }
    return made;
  }

  /** @brief Also trusts the certificates in @p pem. */
  [[nodiscard]] result<void> trust(string_view pem) noexcept {
    static constexpr string_view begin("-----BEGIN CERTIFICATE-----");
    static constexpr string_view end("-----END CERTIFICATE-----");
    state_type &s = *state_;
    std::size_t count = 0;
    RELOCO_UNSAFE("the store and the engine are the state's own; what is added to the store is copied") {
      if (s.trusted == nullptr) {
        s.trusted = ::CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
        if (s.trusted == nullptr) {
          return reloco::unexpected(error::allocation_failed);
        }
      }
      while (true) {
        const std::size_t from = pem.find(begin);
        if (from == string_view::npos) {
          break;
        }
        pem = pem.substr(from);
        const std::size_t size = pem.find(end);
        if (size == string_view::npos) {
          return reloco::unexpected(error::invalid_argument);
        }
        const string_view one = pem.substr(0, size + end.size());
        pem = pem.substr(one.size());
        const auto chars = static_cast<DWORD>(one.size());
        DWORD room = 0;
        vector<BYTE> der(s.alloc);
        if (::CryptStringToBinaryA(one.data(), chars, CRYPT_STRING_BASE64HEADER, nullptr, &room, nullptr, nullptr) ==
            FALSE) {
          return reloco::unexpected(error::invalid_argument);
        }
        RELOCO_RETURN_IF_ERROR(der.try_resize(room));
        if (::CryptStringToBinaryA(one.data(), chars, CRYPT_STRING_BASE64HEADER, der.data(), &room, nullptr, nullptr) ==
                FALSE ||
            ::CertAddEncodedCertificateToStore(s.trusted, X509_ASN_ENCODING, der.data(), room, CERT_STORE_ADD_ALWAYS,
                                               nullptr) == FALSE) {
          return reloco::unexpected(error::invalid_argument);
        }
        ++count;
      }
      if (count == 0) {
        return reloco::unexpected(error::invalid_argument);
      }
      CERT_CHAIN_ENGINE_CONFIG config{};
      // As Windows 7 has it: the field after these is not needed, and Wine does not know it.
      config.cbSize = offsetof(CERT_CHAIN_ENGINE_CONFIG, hExclusiveTrustedPeople) + sizeof(HCERTSTORE);
      config.hExclusiveRoot = s.trusted;
      HCERTCHAINENGINE engine = nullptr;
      if (::CertCreateCertificateChainEngine(&config, &engine) == FALSE) {
        return reloco::unexpected(error::invalid_argument);
      }
      if (s.engine != nullptr) {
        ::CertFreeCertificateChainEngine(s.engine);
      }
      s.engine = engine;
    }
    return {};
  }
  /** @brief The certificate this side shows, with its private key. The caller keeps its own reference. */
  RELOCO_UNSAFE("certificate is null or valid")
  [[nodiscard]] result<void> set_certificate(PCCERT_CONTEXT certificate) noexcept {
    if (certificate == nullptr) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_UNSAFE("as this function's contract says; the state gets a reference of its own") {
      if (state_->own != nullptr) {
        (void)::CertFreeCertificateContext(state_->own);
      }
      state_->own = ::CertDuplicateCertificateContext(certificate);
    }
    return acquire();
  }
  /** @brief A server only: every client has to show a certificate that one of @p trusted_pem vouches for. */
  [[nodiscard]] result<void> require_client_certificate(string_view trusted_pem) noexcept {
    RELOCO_RETURN_IF_ERROR(trust(trusted_pem));
    state_->ask = true;
    return {};
  }
  /** @brief What to speak over TLS, best first, such as "h2" and "http/1.1" (ALPN). A server refuses a client that
   * names only others. */
  [[nodiscard]] result<void> set_protocols(span<const string_view> names) noexcept {
    // SEC_APPLICATION_PROTOCOLS: the size of the rest, the kind, the size of the list, and the list.
    static constexpr std::size_t before = 4 + 4 + 2;
    vector<unsigned char> list(state_->alloc);
    RELOCO_RETURN_IF_ERROR(list.try_resize(before));
    for (const string_view name : names) {
      if (name.empty() || name.size() > 255) {
        return reloco::unexpected(error::invalid_argument);
      }
      RELOCO_RETURN_IF_ERROR(list.try_push_back(static_cast<unsigned char>(name.size())));
      for (const char c : name) {
        RELOCO_RETURN_IF_ERROR(list.try_push_back(static_cast<unsigned char>(c)));
      }
    }
    if (names.empty() || list.size() - before > 0xFFFF) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto rest = static_cast<std::uint32_t>(list.size() - 4);
    const std::uint32_t kind = SecApplicationProtocolNegotiationExt_ALPN;
    const auto size = static_cast<std::uint16_t>(list.size() - before);
    RELOCO_UNSAFE("the list has the ten bytes these fill") {
      std::memcpy(list.data(), &rest, sizeof rest);
      std::memcpy(list.data() + 4, &kind, sizeof kind);
      std::memcpy(list.data() + 8, &size, sizeof size);
    }
    state_->protocols = std::move(list);
    return {};
  }

  /** @brief Of a client: a connection to @p host, a name or an address, which the certificate has to be for. A name
   * with other letters than ASCII is given in its `xn--` form. */
  [[nodiscard]] result<schannel_session> client_session(string_view host) const noexcept RELOCO_LIFETIMEBOUND {
    if (!host.empty() && host.back() == '.') {
      host = host.substr(0, host.size() - 1); // a certificate has the name without it
    }
    if (state_->server || host.empty()) {
      return reloco::unexpected(error::invalid_argument);
    }
    vector<wchar_t> wide(state_->alloc);
    RELOCO_RETURN_IF_ERROR(wide.try_reserve(host.size() + 1));
    for (const char c : host) {
      const auto u = static_cast<unsigned char>(c);
      if (u <= ' ' || u >= 0x7F) {
        return reloco::unexpected(error::invalid_argument);
      }
      RELOCO_RETURN_IF_ERROR(wide.try_push_back(static_cast<wchar_t>(u)));
    }
    RELOCO_RETURN_IF_ERROR(wide.try_push_back(L'\0'));
    schannel_session s(*state_, std::move(wide));
    if (const auto v4 = net::ipv4_address::parse(host); v4) {
      std::copy(v4->octets().begin(), v4->octets().end(), s.address_.begin());
      s.address_size_ = v4->octets().size();
    } else if (const auto v6 = net::ipv6_address::parse(host); v6) {
      std::copy(v6->octets().begin(), v6->octets().end(), s.address_.begin());
      s.address_size_ = v6->octets().size();
    }
    return s;
  }
  /** @brief Of a server: a connection it has accepted. */
  [[nodiscard]] result<schannel_session> server_session() const noexcept RELOCO_LIFETIMEBOUND {
    if (!state_->server) {
      return reloco::unexpected(error::invalid_argument);
    }
    return schannel_session(*state_, vector<wchar_t>(state_->alloc));
  }

private:
  explicit schannel_tls(unique_ptr<state_type> s) noexcept : state_(std::move(s)) {}

  [[nodiscard]] static result<schannel_tls> make(bool server, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
    auto s = unique_ptr<state_type>::try_allocate(alloc, alloc);
    if (!s) {
      return reloco::unexpected(s.error());
    }
    (*s)->server = server;
    return schannel_tls(std::move(*s));
  }
  /** @brief Gets SChannel's credentials, with the certificate there is now. */
  [[nodiscard]] result<void> acquire() noexcept {
    state_type &s = *state_;
    const DWORD flags = s.server ? DWORD{SCH_CRED_NO_SYSTEM_MAPPER}
                                 : DWORD{SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION};
    RELOCO_UNSAFE("Windows copies what it is given, and the handle becomes the state's own") {
      CredHandle made{static_cast<ULONG_PTR>(-1), static_cast<ULONG_PTR>(-1)};
      const auto ask = [&](void *with) noexcept {
        wchar_t package[] = UNISP_NAME_W;
        return ::AcquireCredentialsHandleW(nullptr, package,
                                           s.server ? ULONG{SECPKG_CRED_INBOUND} : ULONG{SECPKG_CRED_OUTBOUND}, nullptr,
                                           with, nullptr, nullptr, &made, nullptr);
      };
      TLS_PARAMETERS limits{};
      limits.grbitDisabledProtocols = static_cast<DWORD>(~(SP_PROT_TLS1_2 | SP_PROT_TLS1_3));
      SCH_CREDENTIALS now{};
      now.dwVersion = SCH_CREDENTIALS_VERSION;
      now.cCreds = s.own != nullptr ? 1 : 0;
      now.paCred = s.own != nullptr ? &s.own : nullptr;
      now.dwFlags = flags | SCH_USE_STRONG_CRYPTO;
      now.cTlsParameters = 1;
      now.pTlsParameters = &limits;
      SECURITY_STATUS r = ask(&now);
      if (r != SEC_E_OK) { // Windows before 10, version 1809
        SCHANNEL_CRED old{};
        old.dwVersion = SCHANNEL_CRED_VERSION;
        old.cCreds = now.cCreds;
        old.paCred = now.paCred;
        old.grbitEnabledProtocols = s.server ? SP_PROT_TLS1_2_SERVER : SP_PROT_TLS1_2_CLIENT;
        old.dwFlags = now.dwFlags;
        r = ask(&old);
      }
      if (r != SEC_E_OK) {
        return reloco::unexpected(s.own != nullptr ? error::invalid_argument : error::unsupported_operation);
      }
      if (detail::is_set(s.credentials)) {
        (void)::FreeCredentialsHandle(&s.credentials);
      }
      s.credentials = made;
    }
    return {};
  }

  unique_ptr<state_type> state_;
};

} // namespace reloco::io

namespace reloco {
template <>
struct RELOCO_UNSAFE("a security context may be used by one thread after another")
    is_send<io::schannel_session> : std::true_type {};
template <> struct RELOCO_UNSAFE("the handles belong to no thread") is_send<io::schannel_tls> : std::true_type {};
template <>
struct RELOCO_UNSAFE("its const functions only make sessions, and Windows lets several threads use credentials, stores "
                     "and chain engines at once") is_sync<io::schannel_tls> : std::true_type {};
} // namespace reloco

#endif // defined(_WIN32) && !defined(RELOCO_KERNEL)
