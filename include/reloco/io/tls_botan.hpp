// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once
// std-interop-file: Botan's interface is made of standard types and exceptions

/** @file tls_botan.hpp
 * @brief TLS for `tls_stream` (`tls.hpp`) by Botan 3. Including this file is the choice of the library; link `botan-3`
 * yourself. It needs C++20 and exceptions, as Botan does.
 *
 * @code
 * auto client = io::botan_tls::client();                          // the system's trusted certificates
 * auto internal = io::botan_tls::client(ca_pem);                  // only these
 * auto server = io::botan_tls::server(chain_pem, key_pem);
 * @endcode
 *
 * Botan takes its memory from the global heap, not from a reloco allocator. Its exceptions end here, as errors. It
 * allows TLS 1.2 and later, always checks the server's certificate and name, and does not ask whether a certificate was
 * revoked.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../mem.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../value_ptr.hpp"
#include "tls.hpp"

#include <botan/certstor.h>
#include <botan/credentials_manager.h>
#include <botan/pem.h>
#include <botan/pkcs8.h>
#include <botan/tls_alert.h>
#include <botan/tls_callbacks.h>
#include <botan/tls_client.h>
#include <botan/tls_exceptn.h>
#include <botan/tls_policy.h>
#include <botan/tls_server.h>
#include <botan/tls_session.h>
#include <botan/tls_session_manager_noop.h>
#include <botan/x509cert.h>
#if defined(BOTAN_HAS_CERTSTOR_SYSTEM)
#include <botan/certstor_system.h>
#endif
#if defined(BOTAN_HAS_SYSTEM_RNG)
#include <botan/system_rng.h>
#else
#include <botan/auto_rng.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace reloco::io {

class botan_tls;

namespace detail::botan {

/** @brief What the sessions of a `botan_tls` share. Each keeps it alive. */
struct state {
  Botan::Certificate_Store_In_Memory trusted;
  std::shared_ptr<Botan::Certificate_Store> system; // or null
  std::vector<Botan::X509_Certificate> chain;
  std::shared_ptr<Botan::Private_Key> key;
  std::vector<std::string> protocols;
  bool server{false};
  bool ask{false}; // a server that wants a certificate
};

class policy final : public Botan::TLS::Policy {
public:
  explicit policy(bool ask) : ask_(ask) {}
  [[nodiscard]] bool require_cert_revocation_info() const override { return false; }
  [[nodiscard]] bool require_client_certificate_authentication() const override { return ask_; }

private:
  bool ask_;
};

class RELOCO_OWNER credentials final : public Botan::Credentials_Manager {
public:
  explicit credentials(std::shared_ptr<state> from RELOCO_LIFETIMEBOUND) : of_(std::move(from)) {}

  std::vector<Botan::Certificate_Store *> trusted_certificate_authorities(const std::string &,
                                                                          const std::string &) override {
    std::vector<Botan::Certificate_Store *> all;
    if (!of().server || of().ask) { // a server that names any asks for a certificate
      RELOCO_UNSAFE("the stores live as long as this object, and are only read") {
        all.push_back(std::addressof(of().trusted));
        if (of().system != nullptr) {
          all.push_back(of().system.get());
        }
      }
    }
    return all;
  }
  std::vector<Botan::X509_Certificate> find_cert_chain(const std::vector<std::string> &types,
                                                       const std::vector<Botan::AlgorithmIdentifier> &,
                                                       const std::vector<Botan::X509_DN> &, const std::string &,
                                                       const std::string &) override {
    RELOCO_UNSAFE("the range is all of types") {
      const bool fits =
          of().key != nullptr && std::find(types.begin(), types.end(), of().key->algo_name()) != types.end();
      return fits ? of().chain : std::vector<Botan::X509_Certificate>();
    }
  }
  std::shared_ptr<Botan::Private_Key> private_key_for(const Botan::X509_Certificate &, const std::string &,
                                                      const std::string &) override {
    return of().key;
  }

private:
  [[nodiscard]] state &of() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("never null") { return *of_; }
  }
  std::shared_ptr<state> of_;
};

/** @brief Collects what Botan has to say. */
class RELOCO_OWNER callbacks final : public Botan::TLS::Callbacks {
public:
  explicit callbacks(std::shared_ptr<const state> from RELOCO_LIFETIMEBOUND) : of_(std::move(from)) {}

  void tls_emit_data(std::span<const std::uint8_t> data) override {
    RELOCO_UNSAFE("the range is all of data") { out.insert(out.end(), data.begin(), data.end()); }
  }
  void tls_record_received(std::uint64_t, std::span<const std::uint8_t> data) override {
    RELOCO_UNSAFE("the range is all of data") { plain.insert(plain.end(), data.begin(), data.end()); }
  }
  void tls_alert(Botan::TLS::Alert alert) override {
    if (alert.type() == Botan::TLS::AlertType::CloseNotify) {
      goodbye = true;
    } else if (alert.is_fatal()) {
      failed = true;
      why = "the peer says: " + alert.type_string();
    }
  }
  bool tls_peer_closed_connection() override { return false; } // this side may go on writing
  void tls_session_established(const Botan::TLS::Session_Summary &session) override {
    tls13 = session.version() == Botan::TLS::Protocol_Version::TLS_V13;
  }
  void
  tls_verify_cert_chain(const std::vector<Botan::X509_Certificate> &chain RELOCO_LIFETIME_CAPTURE_BY_THIS,
                        const std::vector<std::optional<Botan::OCSP::Response>> &ocsp RELOCO_LIFETIME_CAPTURE_BY_THIS,
                        const std::vector<Botan::Certificate_Store *> &trusted RELOCO_LIFETIME_CAPTURE_BY_THIS,
                        Botan::Usage_Type usage, std::string_view host RELOCO_LIFETIME_CAPTURE_BY_THIS,
                        const Botan::TLS::Policy &rules RELOCO_LIFETIME_CAPTURE_BY_THIS) override {
    distrusted = true; // unless the next line returns
    Botan::TLS::Callbacks::tls_verify_cert_chain(chain, ocsp, trusted, usage, host, rules);
    distrusted = false;
  }
  std::string tls_server_choose_app_protocol(const std::vector<std::string> &offered) override {
    for (const std::string &ours : of().protocols) {
      RELOCO_UNSAFE("the range is all of offered") {
        if (std::find(offered.begin(), offered.end(), ours) != offered.end()) {
          return ours;
        }
      }
    }
    if (of().protocols.empty()) {
      return {};
    }
    throw Botan::TLS::TLS_Exception(Botan::TLS::AlertType::NoApplicationProtocol, "no protocol in common");
  }

  std::vector<std::uint8_t> out;   // for the peer
  std::vector<std::uint8_t> plain; // from the peer
  std::string why;
  bool goodbye{false};
  bool failed{false};
  bool distrusted{false};
  bool tls13{false};

private:
  [[nodiscard]] const state &of() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("never null") { return *of_; }
  }
  std::shared_ptr<const state> of_;
};

/** @brief @return What @p call does, or @p other if it throws; memory that ran out is `allocation_failed`. */
template <typename Call> [[nodiscard]] result<void> guarded(error other, Call &&call) noexcept {
  try {
    std::forward<Call>(call)();
    return {};
  } catch (const std::bad_alloc &) {
    return reloco::unexpected(error::allocation_failed);
  } catch (...) {
    return reloco::unexpected(other);
  }
}

} // namespace detail::botan

/** @brief One side of a connection, for a `tls_stream`. Made by a `botan_tls`. */
class RELOCO_OWNER botan_session {
public:
  static constexpr bool thread_safe = true;

  // For tls_stream.

  void attach(tls_wire &wire RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_UNSAFE("the wire outlives the session, as attach() requires") { wire_ = std::addressof(wire); }
  }
  [[nodiscard]] result<void> handshake() noexcept {
    while (true) {
      if (!drain()) {
        return reloco::unexpected(error::try_again);
      }
      if (channel().is_handshake_complete()) {
        return {};
      }
      RELOCO_RETURN_IF_ERROR(more());
    }
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) noexcept {
    while (true) {
      (void)drain(); // an answer to a change of keys
      auto &plain = events().plain;
      if (read_ != plain.size()) {
        const std::size_t n = std::min(plain.size() - read_, out.size());
        RELOCO_UNSAFE("n bytes are left in plain, and out has room for them") {
          std::memcpy(out.data(), plain.data() + read_, n);
        }
        read_ += n;
        return n;
      }
      plain.clear();
      read_ = 0;
      if (events().goodbye) {
        return std::size_t{0};
      }
      RELOCO_RETURN_IF_ERROR(more());
    }
  }
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept {
    if (!drain()) {
      return reloco::unexpected(error::try_again);
    }
    const std::size_t n = std::min<std::size_t>(data.size(), 16 * 1024); // one record
    RELOCO_UNSAFE("bytes are read as bytes") {
      const std::span<const std::uint8_t> bytes(reinterpret_cast<const std::uint8_t *>(data.data()), n);
      RELOCO_RETURN_IF_ERROR(call([bytes](Botan::TLS::Channel &c) { c.send(bytes); }));
    }
    if (!drain()) { // tls_stream gives no more than fits
      return reloco::unexpected(error::protocol_error);
    }
    return n;
  }
  [[nodiscard]] result<void> close() noexcept {
    if (!closing_) {
      closing_ = true;
      RELOCO_RETURN_IF_ERROR(call([](Botan::TLS::Channel &c) { c.close(); }));
    }
    return drain() ? result<void>() : result<void>(reloco::unexpected(error::try_again));
  }
  [[nodiscard]] string_view version() const noexcept {
    return events().tls13 ? string_view("TLSv1.3") : string_view("TLSv1.2");
  }
  [[nodiscard]] string_view application_protocol() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(protocol_.data(), protocol_.size());
  }
  [[nodiscard]] string_view failure() const noexcept RELOCO_LIFETIMEBOUND { return failure_.view(); }

private:
  friend class botan_tls;
  static constexpr std::size_t piece = 4096;

  botan_session(std::shared_ptr<detail::botan::callbacks> to RELOCO_LIFETIMEBOUND,
                std::unique_ptr<Botan::TLS::Channel> by)
      : events_(std::move(to)), channel_(std::move(by)), in_(piece) {}

  [[nodiscard]] detail::botan::callbacks &events() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("never null, unless this was moved from") { return *events_; }
  }
  [[nodiscard]] Botan::TLS::Channel &channel() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("never null, unless this was moved from") { return *channel_; }
  }
  [[nodiscard]] tls_wire &wire() const noexcept {
    RELOCO_UNSAFE("attach()'s, which outlives this") { return *wire_; }
  }

  /** @brief Passes on what Botan wants sent. @return Whether nothing is left. */
  [[nodiscard]] bool drain() noexcept {
    auto &out = events().out;
    std::size_t sent = sent_;
    if (sent != out.size()) {
      RELOCO_UNSAFE("bytes are read as bytes; the wire is attach()'s") {
        const span<const std::byte> all(reinterpret_cast<const std::byte *>(out.data()), out.size());
        sent += wire().put(all.subspan(sent));
      }
    }
    const bool done = sent == out.size();
    if (done) {
      out.clear();
    }
    sent_ = done ? 0 : sent;
    return done;
  }
  /** @brief Gives Botan more of what the peer sent. */
  [[nodiscard]] result<void> more() noexcept {
    std::string name;
    auto in = std::exchange(in_, std::vector<std::uint8_t>()); // Botan calls back while it reads this
    const auto r = feed(in, name);
    in_ = std::move(in);
    RELOCO_RETURN_IF_ERROR(r);
    if (!name.empty()) {
      protocol_ = std::move(name);
    }
    return {};
  }
  [[nodiscard]] result<void> feed(std::vector<std::uint8_t> &in, std::string &name) noexcept {
    std::size_t n = 0;
    RELOCO_UNSAFE("the wire is attach()'s; bytes are written as bytes") {
      n = wire().take(span<std::byte>(reinterpret_cast<std::byte *>(in.data()), in.size()));
    }
    if (n == 0) {
      return reloco::unexpected(wire().ended() ? error::connection_reset : error::try_again);
    }
    return call([&in, &name, n](Botan::TLS::Channel &c) {
      (void)c.received_data(std::span<const std::uint8_t>(in).first(n));
      if (c.is_handshake_complete()) {
        name = c.application_protocol();
      }
    });
  }
  /** @brief Does something with the channel, and says what went wrong with it. */
  template <typename Do> [[nodiscard]] result<void> call(Do &&what) noexcept {
    try {
      std::forward<Do>(what)(channel());
      if (!events().failed) {
        return {};
      }
      failure_ = tls_text(string_view(events().why.data(), events().why.size()));
    } catch (const std::bad_alloc &) {
      return reloco::unexpected(error::allocation_failed);
    } catch (const std::exception &e) {
      RELOCO_UNSAFE("the text of an exception ends with NUL") { failure_ = tls_text(string_view(e.what())); }
    } catch (...) {
      failure_ = tls_text(string_view("Botan failed"));
    }
    (void)drain(); // tells the peer
    return reloco::unexpected(events().distrusted ? error::security_violation : error::protocol_error);
  }

  std::shared_ptr<detail::botan::callbacks> events_;
  std::unique_ptr<Botan::TLS::Channel> channel_;
  std::vector<std::uint8_t> in_;
  std::string protocol_;
  value_ptr<tls_wire> wire_{};
  std::size_t sent_{0}; // of events().out
  std::size_t read_{0}; // of events().plain
  bool closing_{false};
  tls_text failure_{};
};

/** @brief What all connections of a program's client or server have in common: certificates and settings. Set it up
 * first; then any thread may make sessions from it. */
class botan_tls {
  using state_type = detail::botan::state;

public:
  using session_type = botan_session;

#if defined(BOTAN_HAS_CERTSTOR_SYSTEM)
  /** @brief For a client that trusts the system's certificates. */
  [[nodiscard]] static result<botan_tls> client() noexcept {
    auto made = make(false);
    if (made) {
      RELOCO_RETURN_IF_ERROR(detail::botan::guarded(
          error::not_found, [&] { made->state().system = std::make_shared<Botan::System_Certificate_Store>(); }));
    }
    return made;
  }
#endif
  /** @brief For a client that trusts only the certificates in @p trusted_pem. */
  [[nodiscard]] static result<botan_tls> client(string_view trusted_pem) noexcept {
    auto made = make(false);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->trust(trusted_pem));
    }
    return made;
  }
  /** @brief For a server with the certificate that is first in @p chain_pem, followed by those that vouch for it. */
  [[nodiscard]] static result<botan_tls> server(string_view chain_pem, string_view key_pem) noexcept {
    auto made = make(true);
    if (made) {
      RELOCO_RETURN_IF_ERROR(made->set_certificate(chain_pem, key_pem));
    }
    return made;
  }

  /** @brief Also trusts the certificates in @p pem. */
  [[nodiscard]] result<void> trust(string_view pem) noexcept {
    return detail::botan::guarded(error::invalid_argument, [&] {
      const auto all = certificates(pem);
      for (const auto &cert : all) {
        state().trusted.add_certificate(cert);
      }
    });
  }
  /** @brief The certificate this side shows, and its private key, which is not encrypted. */
  [[nodiscard]] result<void> set_certificate(string_view chain_pem, string_view key_pem) noexcept {
    return detail::botan::guarded(error::invalid_argument, [&] {
      auto chain = certificates(chain_pem);
      const std::vector<std::uint8_t> pem = [&] {
        const std::string all = text(key_pem);
        RELOCO_UNSAFE("the range is all of it") { return std::vector<std::uint8_t>(all.begin(), all.end()); }
      }();
      std::shared_ptr<Botan::Private_Key> key;
      RELOCO_UNSAFE("Botan copies the bytes; there is a certificate and a key, or it has thrown") {
        key = Botan::PKCS8::load_key(copied(pem));
        if (chain.front().subject_public_key()->public_key_bits() != key->public_key_bits()) {
          throw Botan::Invalid_Argument("the key is not the certificate's");
        }
      }
      state().chain = std::move(chain);
      state().key = std::move(key);
    });
  }
  /** @brief A server only: every client has to show a certificate that one of @p trusted_pem vouches for. */
  [[nodiscard]] result<void> require_client_certificate(string_view trusted_pem) noexcept {
    RELOCO_RETURN_IF_ERROR(trust(trusted_pem));
    state().ask = true;
    return {};
  }
  /** @brief What to speak over TLS, best first, such as "h2" and "http/1.1" (ALPN). A server refuses a client that
   * names only others. */
  [[nodiscard]] result<void> set_protocols(span<const string_view> names) noexcept {
    return detail::botan::guarded(error::invalid_argument, [&] {
      std::vector<std::string> list;
      for (const string_view name : names) {
        if (name.empty() || name.size() > 255) {
          throw Botan::Invalid_Argument("not a protocol's name");
        }
        list.push_back(text(name));
      }
      state().protocols = std::move(list);
    });
  }

  /** @brief Of a client: a connection to @p host, a name or an address, which the certificate has to be for. */
  [[nodiscard]] result<botan_session> client_session(string_view host) const noexcept {
    if (!host.empty() && host.back() == '.') {
      host = host.substr(0, host.size() - 1); // a certificate has the name without it
    }
    if (state().server || host.empty() || host.contains('\0')) {
      return reloco::unexpected(error::invalid_argument);
    }
    return session([&](const parts &p) -> std::unique_ptr<Botan::TLS::Channel> {
      return std::make_unique<Botan::TLS::Client>(
          p.events, p.sessions, p.credentials, p.policy, p.random, Botan::TLS::Server_Information(text(host), 0),
          Botan::TLS::Protocol_Version::latest_tls_version(), state().protocols);
    });
  }
  /** @brief Of a server: a connection it has accepted. */
  [[nodiscard]] result<botan_session> server_session() const noexcept {
    if (!state().server) {
      return reloco::unexpected(error::invalid_argument);
    }
    return session([](const parts &p) -> std::unique_ptr<Botan::TLS::Channel> {
      return std::make_unique<Botan::TLS::Server>(p.events, p.sessions, p.credentials, p.policy, p.random);
    });
  }

private:
  struct parts {
    std::shared_ptr<detail::botan::callbacks> events;
    std::shared_ptr<Botan::TLS::Session_Manager> sessions;
    std::shared_ptr<Botan::Credentials_Manager> credentials;
    std::shared_ptr<const Botan::TLS::Policy> policy;
    std::shared_ptr<Botan::RandomNumberGenerator> random;
  };
  [[nodiscard]] state_type &state() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("never null, unless this was moved from") { return *state_; }
  }
  explicit botan_tls(std::shared_ptr<state_type> s RELOCO_LIFETIMEBOUND) noexcept : state_(std::move(s)) {}

  [[nodiscard]] static result<botan_tls> make(bool server) noexcept {
    std::shared_ptr<state_type> s;
    RELOCO_RETURN_IF_ERROR(
        detail::botan::guarded(error::allocation_failed, [&] { s = std::make_shared<state_type>(); }));
    botan_tls made(std::move(s));
    made.state().server = server;
    return made;
  }
  template <typename Make> [[nodiscard]] result<botan_session> session(Make &&channel) const noexcept {
    try {
      parts p;
      p.events = std::make_shared<detail::botan::callbacks>(state_);
      p.sessions = std::make_shared<Botan::TLS::Session_Manager_Noop>();
      p.credentials = std::make_shared<detail::botan::credentials>(state_);
      p.policy = std::make_shared<detail::botan::policy>(state().ask);
#if defined(BOTAN_HAS_SYSTEM_RNG)
      p.random = std::make_shared<Botan::System_RNG>();
#else
      p.random = std::make_shared<Botan::AutoSeeded_RNG>();
#endif
      auto made = channel(p); // a client greets the server at once, into events
      return botan_session(std::move(p.events), std::move(made));
    } catch (const std::bad_alloc &) {
      return reloco::unexpected(error::allocation_failed);
    } catch (...) {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  [[nodiscard]] static std::string text(string_view v) {
    RELOCO_UNSAFE("copies the whole view") { return std::string(v.data(), v.size()); }
  }
  /** @brief The bytes of @p v, for a function of Botan that copies them. */
  RELOCO_UNSAFE("the result is not used after the call it is given to")
  RELOCO_UNBOUND_RESULT [[nodiscard]] static std::span<const std::uint8_t>
  copied(std::span<const std::uint8_t> v) noexcept {
    RELOCO_UNSAFE("as this function's contract says") { return reloco::unsafe_unbound(v); }
  }
  /** @brief All of @p pem, at least one. Throws. */
  [[nodiscard]] static std::vector<Botan::X509_Certificate> certificates(string_view pem) {
    static constexpr string_view begin("-----BEGIN CERTIFICATE-----");
    std::vector<Botan::X509_Certificate> all;
    for (std::size_t at = pem.find(begin); at != string_view::npos; at = pem.find(begin)) {
      pem = pem.substr(at);
      const std::size_t next = pem.substr(begin.size()).find(begin);
      const string_view one = next == string_view::npos ? pem : pem.substr(0, begin.size() + next);
      const auto der = Botan::PEM_Code::decode_check_label(text(one), "CERTIFICATE");
      RELOCO_UNSAFE("Botan copies the bytes") { all.push_back(Botan::X509_Certificate(copied(der))); }
      pem = pem.substr(one.size());
    }
    if (all.empty()) {
      throw Botan::Invalid_Argument("no certificate");
    }
    return all;
  }

  std::shared_ptr<state_type> state_;
};

} // namespace reloco::io

namespace reloco {
template <>
struct RELOCO_UNSAFE("a connection may be used by one thread after another; what it shares is only read")
    is_send<io::botan_session> : std::true_type {};
template <> struct RELOCO_UNSAFE("its state belongs to no thread") is_send<io::botan_tls> : std::true_type {};
template <> struct RELOCO_UNSAFE("its const functions only read the state") is_sync<io::botan_tls> : std::true_type {};
} // namespace reloco
