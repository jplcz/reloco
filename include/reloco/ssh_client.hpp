// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ssh_client.hpp
 * @brief The client's side of SSH, for OpenSSH and other servers: runs a command there, or a subsystem such as SFTP
 * (`sftp.hpp`). It knows nothing of sockets: bytes go in and come out. `io/ssh.hpp` puts it on a connection, as it does
 * with the server of `ssh.hpp`, whose events and rules this has too.
 *
 * @code
 * reloco::ed25519_signer me(secret);                                   // or a password
 * reloco::ssh_client client(random, in_room, out_room);                // 4 KiB each; larger ones are faster
 * if (auto ok = client.start(); !ok) return ok.error();
 * for (;;) {
 *   while (!client.output().empty()) client.sent(send(client.output()));
 *   auto e = client.next();                                            // result<ssh_event>
 *   if (!e) { ... }                                                    // send output() and close
 *   switch (e->kind) {
 *   case ssh_event_kind::none: client.received(receive(client.receive_room())); break;
 *   case ssh_event_kind::host: if (is_known(e->key)) ok = client.allow(); break;
 *   case ssh_event_kind::login: if (tries++ == 0) ok = client.log_in("admin", me); break;
 *   case ssh_event_kind::ready: ok = client.run("uname -a"); break;
 *   case ssh_event_kind::data: print(e->data); break;
 *   case ssh_event_kind::exited: status = e->status; break;
 *   case ssh_event_kind::closed: client.disconnect(); break;
 *   case ssh_event_kind::disconnected: return status;
 *   default: break;
 *   }
 * }
 * @endcode
 *
 * - `host` comes first. Its `key` is what a line of `known_hosts` has in base64; compare it with the one that you know.
 *   Without `allow` before the next `next` that gives `permission_denied`. A server that is not compared with anything
 *   may be anybody, who then gets the password.
 * - `login` comes again after each login that failed, with the ways that the server would take in `text`, such as
 *   "publickey,password". Without a `log_in` before the next `next` that gives `permission_denied`.
 * - `started` or `refused` is the answer to `shell`, `run` and `subsystem`. There is one of them for a connection.
 * - `write` takes what fits. Keep the rest until the event `writable`. `end_input` tells the program that there is no
 *   more.
 * - Keys are agreed on as with the server, and the server's own key has to be Ed25519 or ECDSA with P-256; those of
 *   the client may be with P-384 too. There is no RSA.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro this does not compile: reloco has no AES of its own. The code of the
 * protocol was tested with OpenSSH, but nobody reviewed its security.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "key_exchange.hpp"
#include "lifetime.hpp"
#include "ml_kem.hpp"
#include "optional.hpp"
#include "secret.hpp"
#include "secure_wipe.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "ssh.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

struct RELOCO_POINTER ssh_client_settings {
  /** @brief The kind of key that you know of this server, such as "ecdsa-sha2-nistp256"; empty: any. */
  string_view host_key{};
  std::uint32_t window{2 * 1024 * 1024}; /**< How much the server may send ahead. */
};

/** @brief One connection; see `ssh_client.hpp`. It stays where it is made. */
template <bool PostQuantum = can_use_ml_kem> class RELOCO_POINTER basic_ssh_client {
  using kind = ssh_event_kind;
  // The kind of key does not matter here: see cipher_for.
  using cipher =
      typename detail::ssh::cipher_for<PostQuantum ? detail::pk_kind::ed25519 : detail::pk_kind::ecdsa_p256>::type;
  static_assert(!PostQuantum || can_use_ml_kem, "ssh_client: the crypto library has no ML-KEM");

public:
  static constexpr std::size_t min_room = 2048; /**< Of each room; servers may need more. */

  /** @brief All of these are borrowed. The rooms are for this connection alone. */
  basic_ssh_client(ssh_random random RELOCO_LIFETIMEBOUND, span<std::byte> in_room RELOCO_LIFETIMEBOUND,
                   span<std::byte> out_room RELOCO_LIFETIMEBOUND,
                   ssh_client_settings settings RELOCO_LIFETIMEBOUND = {}) noexcept
      : random_(random), input_(in_room), output_(out_room), settings_(settings) {
    RELOCO_ASSERT(in_room.size() >= min_room && out_room.size() >= min_room, "ssh_client: too little room");
  }
  basic_ssh_client(const basic_ssh_client &) = delete;
  basic_ssh_client &operator=(const basic_ssh_client &) = delete;
  ~basic_ssh_client() = default;

  /** @brief Begins, once: what a client says first is then in `output`. */
  [[nodiscard]] result<void> start() noexcept {
    RELOCO_ASSERT(stage_ == stage::fresh, "ssh_client: started twice");
    stage_ = stage::version;
    output_.line(detail::ssh::our_version);
    return send_kexinit();
  }

  /** @brief Where to put what the server sends; tell `received`. Empty only if a message has no room: see `next`. */
  [[nodiscard]] span<std::byte> receive_room() noexcept RELOCO_LIFETIMEBOUND { return input_.room(); }
  void received(std::size_t count) noexcept { input_.received(count); }
  /** @brief What to send to the server; tell `sent` how much was. */
  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND { return output_.output(); }
  void sent(std::size_t count) noexcept { output_.sent(count); }
  /** @brief `output`, for a transfer that goes on by itself: see `ssh_server::begin_send`. */
  [[nodiscard]] span<const std::byte> begin_send() noexcept RELOCO_LIFETIMEBOUND { return output_.begin_send(); }
  /** @brief Whether something that `write` could not do may be done now; true once, as for the event `writable`. */
  [[nodiscard]] bool take_writable() noexcept {
    if (!flow_.blocked || !program_ || exchange_ != exchange::none || flow_.window_out == 0 ||
        output_.free_room() < min_room / 2) {
      return false;
    }
    flow_.blocked = false;
    return true;
  }

  /** @brief Whether the last `next` found no whole message. If not, it waits for `output` to be sent. */
  [[nodiscard]] bool needs_input() const noexcept { return needs_input_; }

  /**
   * @brief What happens next, by what was received. Errors are those of `ssh_server::next`, `permission_denied` for a
   * question that was not answered and if the server opens no channel, and `security_violation` also if it cannot prove
   * who it is.
   */
  [[nodiscard]] RELOCO_NOINLINE result<ssh_event> next() & noexcept RELOCO_LIFETIMEBOUND {
    needs_input_ = false;
    if (stage_ == stage::over) {
      if (why_.has_value()) {
        return reloco::unexpected(*why_);
      }
      return event(kind::disconnected);
    }
    RELOCO_ASSERT(stage_ != stage::fresh, "ssh_client: not started");
    if (asks_) {
      return reloco::unexpected(fail(error::permission_denied));
    }
    if (output_.free_room() < min_room * 3 / 4) {
      return reloco::unexpected(error::busy);
    }
    if (const auto ok = flow_.give_back(output_, settings_.window); !ok) {
      return reloco::unexpected(fail(ok.error()));
    }
    for (;;) {
      if (output_.free_room() < min_room * 3 / 4) {
        return event(kind::none); // output is not empty then
      }
      const bool line = stage_ == stage::version;
      const auto more = line ? input_.take_line() : input_.take();
      if (!more) {
        return reloco::unexpected(fail(more.error()));
      }
      if (!*more) {
        needs_input_ = true;
        return event(take_writable() ? kind::writable : kind::none);
      }
      ssh_event e;
      if (const auto ok = line ? keep_version() : handle(e); !ok) {
        return reloco::unexpected(fail(ok.error()));
      }
      if (e.kind != kind::none) {
        return e;
      }
    }
  }

  /** @brief The server is the one that is meant. `invalid_state` if the last event was not `host`. */
  [[nodiscard]] result<void> allow() noexcept {
    if (!asks_ || stage_ != stage::service) {
      return reloco::unexpected(error::invalid_state);
    }
    asks_ = false;
    detail::ssh::writer w(output_.message(detail::ssh::msg_service_request));
    w.text("ssh-userauth");
    return output_.send(w.finish());
  }
  /** @brief Logs in with a password. `invalid_state` if the last event was not `login`. */
  [[nodiscard]] result<void> log_in(string_view user, string_view password) noexcept {
    if (!asks_ || stage_ != stage::login) {
      return reloco::unexpected(error::invalid_state);
    }
    detail::ssh::writer w(output_.message(detail::ssh::msg_login));
    w.text(user);
    w.text("ssh-connection");
    w.text("password");
    w.byte(0);
    w.text(password);
    RELOCO_RETURN_IF_ERROR(output_.send(w.finish()));
    asks_ = false;
    return {};
  }
  /** @brief Logs in with a key, such as an `ed25519_signer`. */
  template <detail::pk_kind Kind>
  [[nodiscard]] RELOCO_NOINLINE result<void> log_in(string_view user, detail::signer<Kind> &key) noexcept {
    if (!asks_ || stage_ != stage::login) {
      return reloco::unexpected(error::invalid_state);
    }
    // What is signed has the session's name and the number of the message before it. It is made in one piece here.
    const span<std::byte> room = output_.message(detail::ssh::msg_login);
    detail::ssh::writer w(room);
    w.bytes(session_.as_span());
    w.byte(detail::ssh::msg_login);
    const std::size_t before = w.size();
    w.text(user);
    w.text("ssh-connection");
    w.text("publickey");
    w.byte(1);
    w.text(detail::ssh::names_of(Kind).key);
    w.number(static_cast<std::uint32_t>(detail::ssh::key_blob_size<Kind>()));
    detail::ssh::write_key_blob(w, key);
    if (!w.ok()) {
      return reloco::unexpected(error::busy);
    }
    RELOCO_RETURN_IF_ERROR(detail::ssh::sign(w, key, room.first(w.size())));
    if (!w.ok()) {
      return reloco::unexpected(error::busy);
    }
    const std::size_t size = w.size() - before;
    for (std::size_t i = 0; i < size; ++i) {
      room[i] = room.subspan(before)[i];
    }
    RELOCO_RETURN_IF_ERROR(output_.send(size));
    asks_ = false;
    return {};
  }
  /** @brief Whether the server has let us in. */
  [[nodiscard]] bool logged_in() const noexcept { return stage_ == stage::opening || stage_ == stage::open; }

  /** @brief Asks for a terminal of the kind @p type, such as "xterm", for a shell or a command that is started next. */
  [[nodiscard]] result<void> terminal(string_view type, std::uint32_t columns, std::uint32_t rows) noexcept {
    return request("pty-req", false, [&](detail::ssh::writer &w) noexcept {
      w.text(type);
      w.number(columns);
      w.number(rows);
      w.number(0);
      w.number(0);
      w.number(1); // no modes, only their end
      w.byte(0);
    });
  }
  [[nodiscard]] result<void> resize(std::uint32_t columns, std::uint32_t rows) noexcept {
    return request("window-change", false, [&](detail::ssh::writer &w) noexcept {
      w.number(columns);
      w.number(rows);
      w.number(0);
      w.number(0);
    });
  }
  /** @brief Starts the user's shell. `invalid_state` before the event `ready`, and if something was started already;
   * `try_again` while new keys are being made: go on after the next event `writable`. The same for the other two. */
  [[nodiscard]] result<void> shell() noexcept { return start_program("shell", {}); }
  /** @brief Has the user's shell run @p command. */
  [[nodiscard]] result<void> run(string_view command) noexcept { return start_program("exec", command); }
  /** @brief Starts what the server knows as @p name, such as "sftp". */
  [[nodiscard]] result<void> subsystem(string_view name) noexcept { return start_program("subsystem", name); }

  /** @brief Sends input for the program; how much of it was taken: see `ssh_server::write`. */
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept {
    if (!program_ || output_ended_) {
      return reloco::unexpected(error::invalid_state);
    }
    return flow_.write(output_, data, false, exchange_ == exchange::none);
  }
  /** @brief There is no more input. `try_again`: go on after the event `writable`. */
  [[nodiscard]] result<void> end_input() noexcept {
    if (!program_ || output_ended_) {
      return reloco::unexpected(error::invalid_state);
    }
    RELOCO_RETURN_IF_ERROR(may_send());
    output_ended_ = true;
    return detail::ssh::send_channel(output_, flow_.theirs, detail::ssh::msg_eof);
  }
  /** @brief Ends everything; `output` tells the server. */
  void disconnect() noexcept {
    if (stage_ != stage::over) {
      detail::ssh::say_goodbye(output_, 11);
      stage_ = stage::over;
    }
  }

private:
  enum class stage : std::uint8_t { fresh, version, keys, service, login, opening, open, over };
  enum class exchange : std::uint8_t { none, hello, secret, confirm }; // what the server has to send next

  using kem = std::conditional_t<PostQuantum, ml_kem_768_key, detail::ssh::no_kem>;
  using shared = secret<array<std::byte, 37>>; // as it is hashed
  static constexpr std::size_t kem_key_size = detail::kem_public_size(detail::kem_kind::ml_kem_768);
  static constexpr std::size_t kem_ciphertext_size = detail::kem_ciphertext_size(detail::kem_kind::ml_kem_768);
  /** @brief What of a secret stays here until the server has sent its half. */
  static constexpr std::size_t seed_size = 32 + (PostQuantum ? detail::kem_seed_size : 0U);

  [[nodiscard]] static ssh_event event(kind k) noexcept {
    ssh_event e;
    e.kind = k;
    return e;
  }
  [[nodiscard]] static result<void> failed(error e) noexcept { return reloco::unexpected(e); }
  [[nodiscard]] error fail(error e) noexcept {
    // A message that ends too early is what these mean here.
    const error shown = e == error::out_of_bounds ? error::bad_message : e;
    if (stage_ != stage::over) {
      detail::ssh::say_goodbye(output_, shown == error::unsupported_operation ? 3U
                                        : shown == error::permission_denied   ? 11U
                                        : shown == error::security_violation  ? 9U
                                                                              : 2U);
      stage_ = stage::over;
      why_ = shown;
    }
    return shown;
  }

  // What is received.

  [[nodiscard]] result<void> keep_version() noexcept {
    const auto line = input_.payload();
    if (!detail::ssh::as_text(line).starts_with("SSH-")) { // servers may say something before
      ++lines_;
      return lines_ > 50 ? failed(error::bad_message) : result<void>();
    }
    if (!detail::ssh::as_text(line).starts_with("SSH-2.0-") && !detail::ssh::as_text(line).starts_with("SSH-1.99-")) {
      return failed(error::unsupported_operation);
    }
    version_size_ = line.size();
    version_.as_span().first(version_size_).copy_from(line);
    stage_ = stage::keys;
    exchange_ = exchange::hello;
    return {};
  }

  [[nodiscard]] result<void> handle(ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_ASSIGN_OR_RETURN(const std::uint8_t type, in.try_read_u8());
    if (type == detail::ssh::msg_disconnect) {
      stage_ = stage::over;
      e.kind = kind::disconnected;
      return {};
    }
    if (type == detail::ssh::msg_ignore || type == detail::ssh::msg_unimplemented || type == detail::ssh::msg_debug) {
      // With "strict" keys nothing may be slipped in before there are any (the Terrapin attack).
      return !keyed_ && strict_ ? failed(error::security_violation) : result<void>();
    }
    if (exchange_ != exchange::none || type == detail::ssh::msg_kexinit) {
      return handle_exchange(type, e);
    }
    if (type == detail::ssh::msg_service_accept && stage_ == stage::service) {
      return ask_for_login(e);
    }
    if (stage_ == stage::login) {
      switch (type) {
      case detail::ssh::msg_banner:
        return {};
      case detail::ssh::msg_login_failure: {
        RELOCO_RETURN_IF_ERROR(ask_for_login(e));
        byte_reader ways(input_.payload());
        RELOCO_RETURN_IF_ERROR(ways.try_skip(1));
        RELOCO_ASSIGN_OR_RETURN(e.text, detail::ssh::read_text(ways));
        return {};
      }
      case detail::ssh::msg_login_key_ok: // or that the password has to be changed, which cannot be done here
        return ask_for_login(e);
      case detail::ssh::msg_login_success:
        return open_channel();
      default:
        break;
      }
    }
    if (type < detail::ssh::msg_global_request) {
      detail::ssh::writer w(output_.message(detail::ssh::msg_unimplemented));
      w.number(input_.number());
      return output_.send(w.finish());
    }
    return logged_in() ? handle_channel(type, e) : failed(error::security_violation);
  }

  // Keys.

  [[nodiscard]] result<void> handle_exchange(std::uint8_t type, ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    if (type == detail::ssh::msg_kexinit && (exchange_ == exchange::hello || exchange_ == exchange::none)) {
      return handle_hello();
    }
    if (exchange_ == exchange::secret && type == detail::ssh::msg_kex_reply) {
      if (skip_guess_) {
        skip_guess_ = false;
        return {};
      }
      return handle_reply(e);
    }
    if (exchange_ == exchange::confirm && type == detail::ssh::msg_newkeys && input_.payload().size() == 1) {
      input_.set_key(next_opens_.expose().as_span());
      secure_wipe(next_opens_.expose_mut());
      exchange_ = exchange::none;
      keyed_ = true;
      if (strict_) {
        input_.restart();
      }
      return {};
    }
    return failed(error::bad_message);
  }

  static constexpr string_view exchanges_ =
      PostQuantum ? string_view("mlkem768x25519-sha256,curve25519-sha256,"
                                "curve25519-sha256@libssh.org,kex-strict-c-v00@openssh.com")
                  : string_view("curve25519-sha256,curve25519-sha256@libssh.org,"
                                "kex-strict-c-v00@openssh.com");
  /** @brief The kinds of keys that we take from a server, the best one first. */
  [[nodiscard]] string_view host_keys() const noexcept {
    constexpr bool ed = detail::ssh::can_verify<detail::pk_kind::ed25519>();
    constexpr bool p256 = detail::ssh::can_verify<detail::pk_kind::ecdsa_p256>();
    if (!settings_.host_key.empty()) {
      return settings_.host_key;
    }
    return ed && p256 ? "ssh-ed25519,ecdsa-sha2-nistp256" : ed ? "ssh-ed25519" : "ecdsa-sha2-nistp256";
  }
  /** @brief The first of @p ours that is in @p theirs. */
  [[nodiscard]] static string_view choose(string_view ours RELOCO_LIFETIMEBOUND, string_view theirs) noexcept {
    while (!ours.empty()) {
      const string_view name = detail::ssh::first_name(ours);
      if (detail::ssh::has_name(theirs, name)) {
        return name;
      }
      ours = ours.substr(std::min(name.size() + 1, ours.size()));
    }
    return {};
  }
  /** @brief Writes our half of the negotiation, without the number of the message. */
  void write_kexinit(detail::ssh::writer &w) const noexcept {
    w.raw(cookie_.as_span());
    w.text(exchanges_);
    w.text(host_keys());
    w.text(detail::ssh::cipher_name);
    w.text(detail::ssh::cipher_name);
    w.text("hmac-sha2-256"); // for servers that insist on one; this cipher needs none
    w.text("hmac-sha2-256");
    w.text("none");
    w.text("none");
    w.text({});
    w.text({});
    w.byte(0);
    w.number(0);
  }
  [[nodiscard]] result<void> send_kexinit() noexcept {
    RELOCO_RETURN_IF_ERROR(random_(cookie_.as_span()));
    detail::ssh::writer w(output_.message(detail::ssh::msg_kexinit));
    write_kexinit(w);
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> handle_hello() noexcept {
    RELOCO_ASSIGN_OR_RETURN(const auto theirs, detail::ssh::read_hello(input_.payload()));
    const string_view chosen = choose(exchanges_, theirs.exchanges);
    const string_view key = choose(host_keys(), theirs.keys);
    if (chosen.empty() || chosen.starts_with("kex-") || !detail::ssh::knows_key(key) || !theirs.can_talk) {
      return failed(error::unsupported_operation);
    }
    hybrid_ = chosen == detail::ssh::hybrid_name;
    host_is_ed25519_ = key == detail::ssh::names_of(detail::pk_kind::ed25519).key;
    skip_guess_ = theirs.guessed &&
                  (detail::ssh::first_name(theirs.exchanges) != chosen || detail::ssh::first_name(theirs.keys) != key);
    if (stage_ == stage::keys) {
      strict_ = detail::ssh::has_name(theirs.exchanges, "kex-strict-s-v00@openssh.com");
      if (strict_ && input_.number() != 0) {
        return failed(error::security_violation);
      }
    } else {
      RELOCO_RETURN_IF_ERROR(send_kexinit());
    }
    exchange_ = exchange::secret;
    RELOCO_RETURN_IF_ERROR(hash_hellos());
    RELOCO_RETURN_IF_ERROR(random_(seed_.expose_mut().as_span()));
    const span<std::byte> room = output_.message(detail::ssh::msg_kex_init);
    RELOCO_ASSIGN_OR_RETURN(const std::size_t size, write_half(seed_, hybrid_, room));
    return output_.send(size);
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> hash_hellos() noexcept {
    hash_.emplace();
    detail::ssh::hash_bytes(*hash_, detail::ssh::our_version.as_bytes());
    detail::ssh::hash_bytes(*hash_, version_.as_span().first(version_size_));
    // Ours again, in room that is free, but not sent.
    const span<std::byte> room = output_.message(detail::ssh::msg_kexinit);
    detail::ssh::writer w(room);
    write_kexinit(w);
    if (!w.ok()) {
      return failed(error::busy);
    }
    detail::ssh::hash_number(*hash_, static_cast<std::uint32_t>(w.size() + 1));
    const array<std::byte, 1> type{static_cast<std::byte>(detail::ssh::msg_kexinit)};
    hash_->update(type.as_span()).update(room.first(w.size()));
    detail::ssh::hash_bytes(*hash_, input_.payload());
    return {};
  }
  /** @brief Writes our half of the secret, as a message has it; its size. */
  [[nodiscard]] RELOCO_NOINLINE static result<std::size_t> write_half(const secret<array<std::byte, seed_size>> &seed,
                                                                      bool hybrid, span<std::byte> room) noexcept {
    const std::size_t before = hybrid ? kem_key_size : 0U;
    if (room.size() < before + 36) {
      return reloco::unexpected(error::busy);
    }
    detail::ssh::writer w(room);
    w.number(static_cast<std::uint32_t>(before + 32));
    if constexpr (PostQuantum) {
      if (hybrid) {
        kem post_quantum(seed.expose().as_span().subspan(32));
        RELOCO_RETURN_IF_ERROR(post_quantum.public_key(room.subspan(4, kem_key_size)));
      }
    }
    x25519 me(seed.expose().as_span().first(32));
    RELOCO_ASSIGN_OR_RETURN(const x25519_public_key mine, me.public_key());
    room.subspan(4).subspan(before, 32).copy_from(mine.as_span());
    return before + 36;
  }
  /** @brief Writes the secret, as it is hashed, to @p k; its size. */
  [[nodiscard]] RELOCO_NOINLINE static result<std::size_t> agree(const secret<array<std::byte, seed_size>> &seed,
                                                                 bool hybrid, span<const std::byte> theirs,
                                                                 shared &k) noexcept {
    detail::ssh::writer w(k.expose_mut().as_span());
    x25519 me(seed.expose().as_span().first(32));
    x25519_public_key them{};
    them.as_span().copy_from(theirs.last(32));
    RELOCO_ASSIGN_OR_RETURN(const auto curve, me.agree(them));
    if constexpr (PostQuantum) {
      if (hybrid) {
        kem post_quantum(seed.expose().as_span().subspan(32));
        RELOCO_ASSIGN_OR_RETURN(const auto first, post_quantum.decapsulate(theirs.first(kem_ciphertext_size)));
        sha256_hasher both;
        RELOCO_ASSIGN_OR_RETURN(auto mixed,
                                both.update(first.expose().as_span()).update(curve.expose().as_span()).finish());
        w.bytes(mixed.as_span());
        secure_wipe(mixed);
        return w.size();
      }
    }
    w.big_number(curve.expose().as_span());
    return w.size();
  }
  /** @brief The server's half came, with its key and a signature: makes the keys. */
  [[nodiscard]] result<void> handle_reply(ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    RELOCO_ASSIGN_OR_RETURN(const auto blob, detail::ssh::read_bytes(in));
    RELOCO_ASSIGN_OR_RETURN(const auto theirs, detail::ssh::read_bytes(in));
    RELOCO_ASSIGN_OR_RETURN(const auto signed_by, detail::ssh::read_bytes(in));
    if (theirs.size() != (hybrid_ ? kem_ciphertext_size : 0U) + 32U || !in.at_end()) {
      return failed(error::bad_message);
    }
    detail::ssh::hash_bytes(*hash_, blob);
    {
      const span<std::byte> room = output_.message(detail::ssh::msg_kex_init); // ours again, but not sent
      RELOCO_ASSIGN_OR_RETURN(const std::size_t size, write_half(seed_, hybrid_, room));
      hash_->update(room.first(size));
    }
    detail::ssh::hash_bytes(*hash_, theirs);
    shared k;
    RELOCO_ASSIGN_OR_RETURN(const std::size_t k_size, agree(seed_, hybrid_, theirs, k));
    secure_wipe(seed_.expose_mut());
    hash_->update(k.expose().as_span().first(k_size));
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest h, hash_->finish());
    hash_.reset();
    if (!verify_host(host_is_ed25519_, blob, h, signed_by)) {
      return failed(error::security_violation);
    }
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest host, sha256(blob));
    const bool is_first = stage_ == stage::keys;
    if (is_first) {
      session_ = h;
      host_ = host;
      stage_ = stage::service;
      asks_ = true;
    } else if (host != host_) {
      return failed(error::security_violation);
    }
    RELOCO_RETURN_IF_ERROR(output_.send_simple(detail::ssh::msg_newkeys));
    RELOCO_RETURN_IF_ERROR(make_keys(k.expose().as_span().first(k_size), h));
    if (is_first) {
      byte_reader again(input_.payload());
      RELOCO_RETURN_IF_ERROR(again.try_skip(1));
      RELOCO_ASSIGN_OR_RETURN(e.key, detail::ssh::read_bytes(again));
      e.kind = kind::host;
      e.text = detail::ssh::names_of(host_is_ed25519_ ? detail::pk_kind::ed25519 : detail::pk_kind::ecdsa_p256).key;
    }
    return {};
  }
  [[nodiscard]] static result<void> verify_host(bool ed25519, span<const std::byte> blob, const sha256_digest &h,
                                                span<const std::byte> signed_by) noexcept {
    if constexpr (detail::ssh::can_verify<detail::pk_kind::ed25519>()) {
      if (ed25519) {
        return detail::ssh::verify<detail::pk_kind::ed25519>(blob, h.as_span(), signed_by);
      }
    }
    if constexpr (detail::ssh::can_verify<detail::pk_kind::ecdsa_p256>()) {
      return detail::ssh::verify<detail::pk_kind::ecdsa_p256>(blob, h.as_span(), signed_by);
    }
    return failed(error::security_violation);
  }
  [[nodiscard]] result<void> make_keys(span<const std::byte> k, const sha256_digest &h) noexcept {
    secret<array<std::byte, cipher::material>> made;
    RELOCO_RETURN_IF_ERROR(detail::ssh::derive_pair(session_, k, h, false, next_opens_.expose_mut().as_span()));
    RELOCO_RETURN_IF_ERROR(detail::ssh::derive_pair(session_, k, h, true, made.expose_mut().as_span()));
    output_.set_key(made.expose().as_span());
    exchange_ = exchange::confirm;
    return {};
  }

  // The login and the channel.

  [[nodiscard]] result<void> ask_for_login(ssh_event &e) noexcept {
    stage_ = stage::login;
    asks_ = true;
    e.kind = kind::login;
    return {};
  }
  [[nodiscard]] result<void> open_channel() noexcept {
    stage_ = stage::opening;
    flow_ = {};
    flow_.window_in = settings_.window;
    detail::ssh::writer w(output_.message(detail::ssh::msg_channel_open));
    w.text("session");
    w.number(0);
    w.number(flow_.window_in);
    w.number(static_cast<std::uint32_t>(std::min<std::size_t>(input_.capacity() - 128, 32768)));
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> handle_channel(std::uint8_t type, ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    if (type == detail::ssh::msg_global_request) {
      RELOCO_RETURN_IF_ERROR(detail::ssh::read_bytes(in));
      RELOCO_ASSIGN_OR_RETURN(const bool wants, detail::ssh::read_bool(in));
      return wants ? output_.send_simple(detail::ssh::msg_request_failure) : result<void>();
    }
    if (type == detail::ssh::msg_channel_open) {
      return refuse_channel();
    }
    if (type < detail::ssh::msg_channel_confirm || type > detail::ssh::msg_channel_failure) {
      return failed(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t channel, in.try_read_be<std::uint32_t>());
    const bool answers = type == detail::ssh::msg_channel_confirm || type == detail::ssh::msg_channel_refuse;
    if (channel != 0 || closed_ || answers != (stage_ == stage::opening)) {
      return failed(error::bad_message);
    }
    switch (type) {
    case detail::ssh::msg_channel_confirm: {
      RELOCO_ASSIGN_OR_RETURN(flow_.theirs, in.try_read_be<std::uint32_t>());
      RELOCO_ASSIGN_OR_RETURN(flow_.window_out, in.try_read_be<std::uint32_t>());
      RELOCO_ASSIGN_OR_RETURN(flow_.max_out, in.try_read_be<std::uint32_t>());
      stage_ = stage::open;
      e.kind = kind::ready;
      return {};
    }
    case detail::ssh::msg_channel_refuse:
      return failed(error::permission_denied);
    case detail::ssh::msg_window:
      return flow_.take_window(in);
    case detail::ssh::msg_data:
    case detail::ssh::msg_more_data: {
      RELOCO_ASSIGN_OR_RETURN(e.data, flow_.take_data(in, type));
      if (!e.data.empty()) {
        e.kind = type == detail::ssh::msg_data ? kind::data : kind::error_output;
      }
      return {};
    }
    case detail::ssh::msg_eof:
      flow_.input_ended = true;
      e.kind = kind::end_of_input;
      return {};
    case detail::ssh::msg_close:
      closed_ = true;
      program_ = false;
      e.kind = kind::closed;
      return detail::ssh::send_channel(output_, flow_.theirs, detail::ssh::msg_close);
    case detail::ssh::msg_channel_request:
      return handle_request(e);
    default:
      if (!waits_) {
        return failed(error::bad_message);
      }
      waits_ = false;
      program_ = type == detail::ssh::msg_channel_success;
      e.kind = program_ ? kind::started : kind::refused;
      return {};
    }
  }
  /** @brief A server has no reason to open a channel here. */
  [[nodiscard]] result<void> refuse_channel() noexcept {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    RELOCO_RETURN_IF_ERROR(detail::ssh::read_bytes(in));
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t theirs, in.try_read_be<std::uint32_t>());
    detail::ssh::writer w(output_.message(detail::ssh::msg_channel_refuse));
    w.number(theirs);
    w.number(1);
    w.text({});
    w.text({});
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> handle_request(ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(5));
    RELOCO_ASSIGN_OR_RETURN(const string_view type, detail::ssh::read_text(in));
    RELOCO_ASSIGN_OR_RETURN(const bool wants, detail::ssh::read_bool(in));
    const bool status = type == "exit-status";
    if (status) {
      RELOCO_ASSIGN_OR_RETURN(e.status, in.try_read_be<std::uint32_t>());
      e.kind = kind::exited;
    } else if (type == "exit-signal") {
      RELOCO_ASSIGN_OR_RETURN(e.text, detail::ssh::read_text(in));
      e.status = 255;
      e.kind = kind::exited;
    }
    if (!wants) {
      return {};
    }
    return detail::ssh::send_channel(output_, flow_.theirs,
                                     e.kind == kind::exited ? detail::ssh::msg_channel_success
                                                            : detail::ssh::msg_channel_failure);
  }

  // What is sent.

  [[nodiscard]] result<void> may_send() noexcept {
    if (exchange_ != exchange::none || output_.free_room() < 256) {
      flow_.blocked = true;
      return reloco::unexpected(error::try_again);
    }
    return {};
  }
  template <typename Fill>
  [[nodiscard]] result<void> request(string_view type, bool wants_answer, const Fill &fill) noexcept {
    if (stage_ != stage::open || closed_) {
      return reloco::unexpected(error::invalid_state);
    }
    RELOCO_RETURN_IF_ERROR(may_send());
    detail::ssh::writer w(output_.message(detail::ssh::msg_channel_request));
    w.number(flow_.theirs);
    w.text(type);
    w.byte(wants_answer ? 1 : 0);
    fill(w);
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> start_program(string_view type, string_view what) noexcept {
    if (program_ || waits_) {
      return reloco::unexpected(error::invalid_state);
    }
    RELOCO_RETURN_IF_ERROR(request(type, true, [&](detail::ssh::writer &w) noexcept {
      if (type != "shell") {
        w.text(what);
      }
    }));
    waits_ = true;
    return {};
  }

  ssh_random random_;
  detail::ssh::receiver<cipher> input_;
  detail::ssh::sender<cipher> output_;
  ssh_client_settings settings_;

  stage stage_{stage::fresh};
  exchange exchange_{exchange::none};
  bool asks_{false}; // the last event did, and there was no answer
  bool hybrid_{false};
  bool host_is_ed25519_{false};
  bool strict_{false};
  bool needs_input_{false};
  bool keyed_{false};
  bool skip_guess_{false};
  bool waits_{false}; // for whether the program may run
  bool program_{false};
  bool output_ended_{false};
  bool closed_{false};
  std::uint8_t lines_{0};
  optional<error> why_{};
  detail::ssh::channel flow_{};

  array<std::byte, 16> cookie_{};
  array<std::byte, 255> version_{};
  std::size_t version_size_{0};
  sha256_digest session_{};
  sha256_digest host_{}; // of the server's key
  optional<sha256_hasher> hash_{};
  secret<array<std::byte, cipher::material>> next_opens_{};
  secret<array<std::byte, seed_size>> seed_{};
};

using ssh_client = basic_ssh_client<>;

} // namespace reloco
