// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ssh.hpp
 * @brief The server side of SSH (RFC 4251 to 4254): a remote shell for a device, for `ssh`, PuTTY and the like. It
 * knows nothing of sockets: bytes go in and come out. `io/ssh.hpp` puts it on a connection.
 *
 * @code
 * reloco::ed25519_signer key(secret);                                  // the host key: the same after each start
 * auto random = [](reloco::span<std::byte> out) noexcept { return reloco::posix::fill_random(out); };
 * reloco::ssh_server server(key, random, in_room, out_room);           // 4 KiB each
 * if (auto ok = server.start(); !ok) return ok.error();
 * for (;;) {
 *   while (!server.output().empty()) server.sent(send(server.output()));
 *   auto e = server.next();                                            // result<ssh_event>
 *   if (!e) { ... }                                                    // send output() and close
 *   switch (e->kind) {
 *   case ssh_event_kind::none: server.received(receive(server.receive_room())); break;
 *   case ssh_event_kind::login: if (is_admin(e->user, e->key)) ok = server.allow(); break;
 *   case ssh_event_kind::shell: ok = server.allow(); ok = write("> "); break;
 *   case ssh_event_kind::data: keys_typed(e->data); break;             // answers with server.write(bytes)
 *   case ssh_event_kind::disconnected: return;
 *   default: break;
 *   }
 * }
 * @endcode
 *
 * - An event is good until the next call. What asks something, `login`, `shell`, `command` and `subsystem`, is refused
 *   unless `allow` is called before the next `next`.
 * - Clients log in with a key (Ed25519, or ECDSA with P-256) or a password. A client asks first whether a key would do,
 *   and then proves that it has it, so there may be two events for one login; `logged_in` tells when it is done.
 *   Compare passwords with `ct_eq`, and better have none. After `max_attempts` the client has to connect again.
 * - `write` takes what fits. Keep the rest until the event `writable`.
 * - A client has one channel, for one shell or command; `finish` ends it with a status. There are no forwarded ports.
 * - Keys are agreed on with X25519, together with ML-KEM-768 if the crypto library has it (`ml_kem.hpp`); messages are
 *   protected by AES-256-GCM. OpenSSH has had these since version 6.5.
 * - Nothing is allocated here. `in_room` has to hold the largest message of a client, 4 KiB is enough for OpenSSH; the
 *   same for `out_room`, whose size also bounds what `write` takes at once.
 * - `next` needs some 3 KiB of stack, and what the crypto library takes.
 * - Time is the caller's: end a connection that has not logged in after a minute or so.
 *
 * The library is chosen as for `digest.hpp`, whose table has the macros. It has to have AES-GCM, X25519 and the kind of
 * the host key: `ed25519_signer`, `ecdsa_p256_signer` or `ecdsa_p384_signer`.
 *
 * @warning Without a `RELOCO_CRYPTO_*` macro this does not compile: reloco has no AES of its own. The code of the
 * protocol was tested with OpenSSH, but nobody reviewed its security. Do not open it to the internet.
 */

#include "aead.hpp"
#include "array.hpp"
#include "byte_cursor.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "int_ops.hpp"
#include "key_exchange.hpp"
#include "lifetime.hpp"
#include "ml_kem.hpp"
#include "optional.hpp"
#include "secret.hpp"
#include "secure_wipe.hpp"
#include "signature.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

enum class ssh_event_kind : std::uint8_t {
  none,         /**< Nothing: send what there is, and receive more. */
  login,        /**< `user` wants in, with `key` or `password`. Asks. */
  terminal,     /**< The client has a terminal: its kind is in `text`, its size in `columns` and `rows`. */
  resized,      /**< It has another size now. */
  shell,        /**< It wants a shell. Asks. */
  command,      /**< It wants the command `text` run instead. Asks. */
  subsystem,    /**< It wants `text`, such as "sftp". Asks. */
  data,         /**< Input for the shell or command. */
  end_of_input, /**< There is no more of it. */
  writable,     /**< `write` or `finish` could not do all before, and may now. */
  signal,       /**< It sends the signal `text`, such as "INT". */
  closed,       /**< The shell or command is over for the client. */
  disconnected, /**< Everything is. Close the connection. */
  // Only of a client, see ssh_client.hpp, which has `login`, `data`, `end_of_input`, `writable` and those two as well.
  host,         /**< The server has shown that it has `key`, of the kind `text`. Asks. */
  ready,        /**< The login is done: start a shell, a command or a subsystem. */
  started,      /**< It runs. */
  refused,      /**< The server does not run it. */
  error_output, /**< What it says about errors. */
  exited,       /**< It has ended with `status`, or by the signal `text`. */
};

struct RELOCO_POINTER ssh_event {
  ssh_event_kind kind{ssh_event_kind::none};
  string_view user;
  string_view text;
  span<const std::byte> key;      /**< As in `authorized_keys`, there in base64. Empty for a password. */
  span<const std::byte> password; /**< Empty for a key. */
  span<const std::byte> data;
  std::uint32_t columns{0};
  std::uint32_t rows{0};
  std::uint32_t status{0};
};

struct ssh_settings {
  bool passwords{true};
  bool keys{true};
  std::uint32_t max_attempts{8};    /**< Logins that fail, and questions about keys that are not good. */
  std::uint32_t window{256 * 1024}; /**< How much a client may send ahead. */
};

/** @brief Fills all of the bytes with random ones that are fit for keys. */
using ssh_random = function_ref<result<void>(span<std::byte>)>;

namespace detail::ssh {

enum message : std::uint8_t {
  msg_disconnect = 1,
  msg_ignore = 2,
  msg_unimplemented = 3,
  msg_debug = 4,
  msg_service_request = 5,
  msg_service_accept = 6,
  msg_kexinit = 20,
  msg_newkeys = 21,
  msg_kex_init = 30,
  msg_kex_reply = 31,
  msg_login = 50,
  msg_login_failure = 51,
  msg_login_success = 52,
  msg_banner = 53,
  msg_login_key_ok = 60,
  msg_global_request = 80,
  msg_request_failure = 82,
  msg_channel_open = 90,
  msg_channel_confirm = 91,
  msg_channel_refuse = 92,
  msg_window = 93,
  msg_data = 94,
  msg_more_data = 95,
  msg_eof = 96,
  msg_close = 97,
  msg_channel_request = 98,
  msg_channel_success = 99,
  msg_channel_failure = 100,
};

inline constexpr string_view our_version = "SSH-2.0-reloco";
inline constexpr string_view hybrid_name = "mlkem768x25519-sha256";
inline constexpr string_view cipher_name = "aes256-gcm@openssh.com";
inline constexpr std::size_t length_size = 4;
inline constexpr std::size_t tag_size = 16;
inline constexpr std::size_t digest_size = 32;
inline constexpr std::size_t iv_size = 12;
inline constexpr std::size_t before_packet = length_size + digest_size; // room for the session's name, see verify
inline constexpr std::uint32_t max_packets = 1U << 31U;                 // with one key

[[nodiscard]] inline result<span<const std::byte>> read_bytes(byte_reader &in) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::uint32_t size, in.try_read_be<std::uint32_t>());
  return in.try_read_bytes(size);
}
[[nodiscard]] inline string_view as_text(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("bytes may be read as char") {
    return string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  }
}
[[nodiscard]] inline result<string_view> read_text(byte_reader &in) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const auto bytes, read_bytes(in));
  return as_text(bytes);
}
[[nodiscard]] inline result<bool> read_bool(byte_reader &in) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const std::uint8_t b, in.try_read_u8());
  return b != 0;
}

/** @brief Writes the parts of a message; remembers whether one had no room. */
class RELOCO_POINTER writer {
public:
  explicit writer(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : out_(room) {}
  void byte(std::uint8_t v) noexcept { ok_ = ok_ && out_.try_write_u8(v).has_value(); }
  void number(std::uint32_t v) noexcept { ok_ = ok_ && out_.try_write_be(v).has_value(); }
  void raw(span<const std::byte> v) noexcept { ok_ = ok_ && out_.try_write_bytes(v).has_value(); }
  void bytes(span<const std::byte> v) noexcept {
    number(static_cast<std::uint32_t>(v.size()));
    raw(v);
  }
  void text(string_view v) noexcept { bytes(v.as_bytes()); }
  /** @brief A positive number, the highest byte of @p v first. */
  void big_number(span<const std::byte> v) noexcept {
    while (!v.empty() && v[0] == std::byte{0}) {
      v = v.subspan(1);
    }
    const bool zero = !v.empty() && (v[0] & std::byte{0x80}) != std::byte{0}; // or it would be negative
    number(static_cast<std::uint32_t>(v.size() + (zero ? 1U : 0U)));
    if (zero) {
      byte(0);
    }
    raw(v);
  }
  [[nodiscard]] std::size_t size() const noexcept { return out_.position(); }
  /** @brief How much was written, or `busy` if something had no room. */
  [[nodiscard]] result<std::size_t> finish() const noexcept {
    if (!ok_) {
      return reloco::unexpected(error::busy);
    }
    return out_.position();
  }
  [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
  byte_writer out_;
  bool ok_{true};
};

/** @brief Whether the names in @p list, with commas between them, have @p name. */
[[nodiscard]] inline bool has_name(string_view list, string_view name) noexcept {
  while (!list.empty()) {
    const std::size_t n = std::min(list.find(','), list.size());
    if (list.substr(0, n) == name) {
      return true;
    }
    list = list.substr(std::min(n + 1, list.size()));
  }
  return false;
}
[[nodiscard]] inline string_view first_name(string_view list RELOCO_LIFETIMEBOUND) noexcept {
  return list.substr(0, std::min(list.find(','), list.size()));
}

/** @brief What the messages call a kind of key. */
struct key_names {
  string_view key;
  string_view curve;
};
[[nodiscard]] constexpr key_names names_of(pk_kind kind) noexcept {
  switch (kind) {
  case pk_kind::ecdsa_p256:
    return {"ecdsa-sha2-nistp256", "nistp256"};
  case pk_kind::ecdsa_p384:
    return {"ecdsa-sha2-nistp384", "nistp384"};
  default:
    return {"ssh-ed25519", {}};
  }
}

/** @brief Reads a number of a signature into @p out, with zeros before it. */
[[nodiscard]] inline result<void> read_number(byte_reader &in, span<std::byte> out) noexcept {
  RELOCO_ASSIGN_OR_RETURN(auto v, read_bytes(in));
  while (!v.empty() && v[0] == std::byte{0}) {
    v = v.subspan(1);
  }
  if (v.size() > out.size()) {
    return reloco::unexpected(error::bad_message);
  }
  out.fill(std::byte{0});
  out.subspan(out.size() - v.size()).copy_from(v);
  return {};
}
/** @brief Whether the owner of @p key, as in a message, signed @p message. */
template <pk_kind Kind>
[[nodiscard]] RELOCO_NOINLINE result<void> verify(span<const std::byte> key, span<const std::byte> message,
                                                  span<const std::byte> signed_by) noexcept {
  constexpr key_names names = names_of(Kind);
  byte_reader in(key);
  RELOCO_ASSIGN_OR_RETURN(const string_view type, read_text(in));
  if (is_ecdsa(Kind)) {
    RELOCO_ASSIGN_OR_RETURN(const string_view curve, read_text(in));
    if (curve != names.curve) {
      return reloco::unexpected(error::bad_message);
    }
  }
  RELOCO_ASSIGN_OR_RETURN(const auto point, read_bytes(in));
  byte_reader sig(signed_by);
  RELOCO_ASSIGN_OR_RETURN(const string_view signature_type, read_text(sig));
  RELOCO_ASSIGN_OR_RETURN(const auto raw, read_bytes(sig));
  pk_public_key<Kind> public_key{};
  array<std::byte, pk_signature_size(Kind)> value{};
  if (type != names.key || signature_type != names.key || point.size() != public_key.size() || !in.at_end() ||
      !sig.at_end()) {
    return reloco::unexpected(error::bad_message);
  }
  public_key.as_span().copy_from(point);
  if (is_ecdsa(Kind)) {
    byte_reader numbers(raw);
    RELOCO_RETURN_IF_ERROR(read_number(numbers, value.as_span().first(value.size() / 2)));
    RELOCO_RETURN_IF_ERROR(read_number(numbers, value.as_span().subspan(value.size() / 2)));
  } else if (raw.size() == value.size()) {
    value.as_span().copy_from(raw);
  } else {
    return reloco::unexpected(error::bad_message);
  }
  verifier<Kind> them(public_key);
  return them.verify(message, value);
}
template <pk_kind Kind> [[nodiscard]] constexpr bool can_verify() noexcept { return pk_engine<Kind>::verifies; }
[[nodiscard]] inline bool knows_key(string_view type) noexcept {
  return (can_verify<pk_kind::ed25519>() && type == names_of(pk_kind::ed25519).key) ||
         (can_verify<pk_kind::ecdsa_p256>() && type == names_of(pk_kind::ecdsa_p256).key);
}

/** @brief The cipher of one direction. The number of the message is counted in the nonce. */
template <typename Aead> class cipher {
public:
  explicit cipher(span<const std::byte> iv_and_key) noexcept : aead_(iv_and_key.subspan(iv_size)) {
    nonce_.as_span().copy_from(iv_and_key.first(iv_size));
  }
  cipher(const cipher &) = delete;
  cipher &operator=(const cipher &) = delete;
  ~cipher() = default;
  static constexpr std::size_t material = iv_size + Aead::key_size;

  [[nodiscard]] result<aead_tag> seal(span<std::byte> message, span<const std::byte> header) noexcept {
    if (count_ == max_packets) {
      return reloco::unexpected(error::resource_exhausted);
    }
    auto tag = aead_.seal(nonce_, message, header);
    advance();
    return tag;
  }
  [[nodiscard]] result<void> open(span<std::byte> message, span<const std::byte> header,
                                  span<const std::byte> tag) noexcept {
    if (count_ == max_packets) {
      return reloco::unexpected(error::resource_exhausted);
    }
    aead_tag t{};
    t.as_span().copy_from(tag);
    const auto ok = aead_.open(nonce_, message, header, t);
    advance();
    return ok;
  }

private:
  void advance() noexcept {
    ++count_;
    for (std::size_t i = nonce_.size(); i-- > iv_size - 8;) {
      nonce_[i] = static_cast<std::byte>((std::to_integer<unsigned>(nonce_[i]) + 1U) & 0xFFU);
      if (nonce_[i] != std::byte{0}) {
        break;
      }
    }
  }
  Aead aead_;
  aead_nonce nonce_{};
  std::uint32_t count_{0};
};

/** @brief A part of what was received. */
struct place {
  std::size_t at{0};
  std::size_t size{0};
};

/** @brief What comes from the other side, and the key for that. */
template <typename Cipher> class RELOCO_POINTER receiver {
public:
  explicit receiver(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : in_(room) {}
  receiver(const receiver &) = delete;
  receiver &operator=(const receiver &) = delete;
  ~receiver() { wipe(); }

  [[nodiscard]] std::size_t capacity() const noexcept { return in_.size(); }
  [[nodiscard]] span<std::byte> room() noexcept RELOCO_LIFETIMEBOUND { return in_.subspan(end_); }
  void received(std::size_t count) noexcept {
    RELOCO_ASSERT(count <= in_.size() - end_, "ssh: received more than there was room for");
    end_ += count;
  }
  void set_key(span<const std::byte> iv_and_key) noexcept { opens_.emplace(iv_and_key); }
  /** @brief Counts packets from 0 again. */
  void restart() noexcept { next_number_ = 0; }
  /** @brief Of the last packet. */
  [[nodiscard]] std::uint32_t number() const noexcept { return number_; }
  /** @brief The last packet, or the line. */
  [[nodiscard]] span<const std::byte> payload() const noexcept RELOCO_LIFETIMEBOUND {
    return in_.subspan(packet_at_, packet_size_);
  }
  [[nodiscard]] span<const std::byte> part(place p) const noexcept RELOCO_LIFETIMEBOUND {
    return in_.subspan(p.at, p.size);
  }
  [[nodiscard]] place place_of(span<const std::byte> v, const byte_reader &after) const noexcept {
    return {packet_at_ + after.position() - v.size(), v.size()}; // v was read last
  }
  /** @brief Writes @p text, as a message has it, right before the packet, over what was used up. */
  void put_before(const sha256_digest &text) noexcept {
    writer w(in_.subspan(packet_at_ - before_packet, before_packet));
    w.bytes(text.as_span());
  }
  /** @brief That text and the first @p size bytes of the packet. */
  [[nodiscard]] span<const std::byte> with_text(std::size_t size) const noexcept RELOCO_LIFETIMEBOUND {
    return in_.subspan(packet_at_ - before_packet).first(saturating_sum(before_packet, size));
  }
  void wipe() noexcept {
    secure_wipe(in_.subspan(packet_at_, packet_size_));
    packet_size_ = 0;
  }
  /** @brief The first line, without its end, in `payload`; false if it is not there yet. */
  [[nodiscard]] result<bool> take_line() noexcept {
    const std::size_t there = end_ - at_;
    std::size_t n = 0;
    while (n < there && in_[at_ + n] != std::byte{'\n'}) {
      ++n;
    }
    if (n > 254) {
      return reloco::unexpected(error::bad_message);
    }
    if (n == there) {
      return false;
    }
    packet_at_ = at_;
    packet_size_ = n - (n != 0 && in_[at_ + n - 1] == std::byte{'\r'} ? 1U : 0U);
    at_ += n + 1;
    return true;
  }
  /** @brief The next packet, decrypted, in `payload`; false if there is none yet. */
  [[nodiscard]] result<bool> take() noexcept {
    packet_size_ = 0;
    const std::size_t there = end_ - at_;
    const std::size_t tag = opens_.has_value() ? tag_size : 0;
    std::size_t whole = length_size;
    std::size_t size = 0;
    if (there >= whole) {
      byte_reader in(in_.subspan(at_, length_size));
      RELOCO_ASSIGN_OR_RETURN(const std::uint32_t length, in.try_read_be<std::uint32_t>());
      size = length;
      if (size > in_.size() - before_packet - length_size - tag) {
        return reloco::unexpected(error::message_too_large);
      }
      if (size < 12 || (tag != 0 ? size % 16 : (size + 4) % 8) != 0) {
        return reloco::unexpected(error::bad_message);
      }
      whole += size + tag;
    }
    if (there < whole || size == 0) {
      move_down();
      return false;
    }
    const span<std::byte> all = in_.subspan(at_, whole);
    if (tag != 0) {
      RELOCO_RETURN_IF_ERROR(
          opens_->open(all.subspan(length_size, size), all.first(length_size), all.subspan(whole - tag)));
    }
    const auto padding = std::to_integer<std::size_t>(all[length_size]);
    if (padding < 4 || padding + 2 > size) {
      return reloco::unexpected(error::bad_message);
    }
    packet_at_ = at_ + length_size + 1;
    packet_size_ = size - padding - 1;
    at_ += whole;
    number_ = next_number_++;
    return true;
  }

private:
  /** @brief Makes room behind what is there. */
  void move_down() noexcept {
    if (at_ > before_packet) {
      const std::size_t there = end_ - at_;
      for (std::size_t i = 0; i < there; ++i) {
        in_[before_packet + i] = in_[at_ + i];
      }
      at_ = before_packet;
      end_ = at_ + there;
    }
  }

  span<std::byte> in_;
  std::size_t at_{before_packet};  // what is not read yet
  std::size_t end_{before_packet}; // and its end
  std::size_t packet_at_{before_packet};
  std::size_t packet_size_{0};
  std::uint32_t number_{0};
  std::uint32_t next_number_{0};
  optional<Cipher> opens_{};
};

/** @brief What goes to the other side, and the key for that. */
template <typename Cipher> class RELOCO_POINTER sender {
public:
  explicit sender(span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : out_(room) {}
  sender(const sender &) = delete;
  sender &operator=(const sender &) = delete;
  ~sender() = default;

  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND {
    return out_.subspan(begin_, end_ - begin_);
  }
  /** @brief `output`, which nothing moves until `sent`. */
  [[nodiscard]] span<const std::byte> begin_send() noexcept RELOCO_LIFETIMEBOUND {
    held_ = true;
    return out_.subspan(begin_, end_ - begin_);
  }
  void sent(std::size_t count) noexcept {
    RELOCO_ASSERT(count <= end_ - begin_, "ssh: sent more than there was");
    held_ = false;
    begin_ += count;
    if (begin_ == end_) {
      begin_ = 0;
      end_ = 0;
    }
  }
  [[nodiscard]] std::size_t free_room() const noexcept { return out_.size() - (held_ ? end_ : end_ - begin_); }
  void set_key(span<const std::byte> iv_and_key) noexcept { seals_.emplace(iv_and_key); }
  /** @brief The first line, which is no packet. */
  void line(string_view text) noexcept {
    writer w(out_);
    w.raw(text.as_bytes());
    w.byte('\r');
    w.byte('\n');
    end_ = w.size();
  }

  static constexpr std::size_t around = 64; // no less than a header, padding and tag have together

  /** @brief Room for a message behind its number, which is written. */
  [[nodiscard]] span<std::byte> message(std::uint8_t type) noexcept RELOCO_LIFETIMEBOUND {
    if (begin_ != 0 && !held_) {
      const std::size_t there = end_ - begin_;
      for (std::size_t i = 0; i < there; ++i) {
        out_[i] = out_[begin_ + i];
      }
      begin_ = 0;
      end_ = there;
    }
    if (out_.size() - end_ < around) {
      return {};
    }
    out_[end_ + length_size + 1] = static_cast<std::byte>(type);
    return out_.subspan(end_ + length_size + 2, out_.size() - end_ - around);
  }
  /** @brief Adds a message of nothing but its number. */
  [[nodiscard]] result<void> send_simple(std::uint8_t type) noexcept {
    const writer w(message(type));
    return send(w.finish());
  }
  /** @brief Encrypts what `message` gave room for, @p written bytes of it, and adds it to `output`. */
  [[nodiscard]] RELOCO_NOINLINE result<void> send(const result<std::size_t> &written) noexcept {
    if (!written) {
      return reloco::unexpected(written.error());
    }
    if (out_.size() - end_ < around) {
      return reloco::unexpected(error::busy);
    }
    const std::size_t size = std::min(*written, out_.size());
    const std::size_t tag = seals_.has_value() ? tag_size : 0;
    const std::size_t block = tag != 0 ? 16 : 8;
    const std::size_t used = 2 + size + (tag != 0 ? 0 : length_size); // that has to fill blocks
    std::size_t padding = block - used % block;
    padding += padding < 4 ? block : 0;
    const std::size_t length = 2 + size + std::min(padding, 2 * block);
    const span<std::byte> all = out_.subspan(end_).first(length_size + length + tag);
    writer w(all);
    w.number(static_cast<std::uint32_t>(length));
    w.byte(static_cast<std::uint8_t>(padding));
    all.subspan(length_size).subspan(2).subspan(size, padding).fill(std::byte{0});
    if (tag != 0) {
      const auto made = seals_->seal(all.subspan(length_size, length), all.first(length_size));
      if (!made) {
        return reloco::unexpected(made.error());
      }
      all.subspan(length_size).subspan(length).copy_from(made->as_span());
    }
    end_ += all.size();
    return {};
  }

private:
  span<std::byte> out_;
  std::size_t begin_{0};
  std::size_t end_{0};
  bool held_{false};
  optional<Cipher> seals_{};
};

inline void hash_number(sha256_hasher &hash, std::uint32_t v) noexcept {
  array<std::byte, 4> n{};
  writer w(n.as_span());
  w.number(v);
  hash.update(n.as_span());
}
inline void hash_bytes(sha256_hasher &hash, span<const std::byte> v) noexcept {
  hash_number(hash, static_cast<std::uint32_t>(v.size()));
  hash.update(v);
}

/** @brief The size of a key as messages have it. */
template <pk_kind Kind> [[nodiscard]] constexpr std::size_t key_blob_size() noexcept {
  const auto names = names_of(Kind);
  return 4 + names.key.size() + (names.curve.empty() ? 0 : 4 + names.curve.size()) + 4 + pk_public_size(Kind);
}
template <pk_kind Kind> void write_key_blob(writer &w, const signer<Kind> &of) noexcept {
  const auto names = names_of(Kind);
  w.text(names.key);
  if (!names.curve.empty()) {
    w.text(names.curve);
  }
  const auto key = of.public_key();
  w.bytes(key ? key->as_span() : span<const std::byte>()); // sign fails too if there is none
}
/** @brief Signs @p message, and writes the signature as messages have it. */
template <pk_kind Kind>
[[nodiscard]] RELOCO_NOINLINE result<void> sign(writer &w, signer<Kind> &key, span<const std::byte> message) noexcept {
  RELOCO_ASSIGN_OR_RETURN(const auto made, key.sign(message));
  const string_view name = names_of(Kind).key;
  if constexpr (is_ecdsa(Kind)) {
    array<std::byte, 2 * (5 + pk_secret_size(Kind))> numbers{};
    writer n(numbers.as_span());
    n.big_number(made.as_span().first(made.size() / 2));
    n.big_number(made.as_span().subspan(made.size() / 2));
    const std::size_t size = n.size();
    w.number(static_cast<std::uint32_t>(8 + name.size() + size));
    w.text(name);
    w.bytes(numbers.as_span().first(size));
  } else {
    w.number(static_cast<std::uint32_t>(8 + name.size() + made.size()));
    w.text(name);
    w.bytes(made.as_span());
  }
  return {};
}
/** @brief One of the keys that come from the secret @p k, which its letter names. */
[[nodiscard]] RELOCO_NOINLINE inline result<void> derive(const sha256_digest &session, span<const std::byte> k,
                                                         const sha256_digest &h, char letter,
                                                         span<std::byte> out) noexcept {
  const array<std::byte, 1> which{static_cast<std::byte>(letter)};
  sha256_hasher hash;
  hash.update(k).update(h.as_span()).update(which.as_span()).update(session.as_span());
  RELOCO_ASSIGN_OR_RETURN(auto digest, hash.finish());
  out.copy_from(digest.as_span().first(out.size()));
  secure_wipe(digest);
  return {};
}
/** @brief What `cipher` begins with: 'A' and 'C' for what a client sends, 'B' and 'D' for what a server does. */
[[nodiscard]] inline result<void> derive_pair(const sha256_digest &session, span<const std::byte> k,
                                              const sha256_digest &h, bool of_client, span<std::byte> out) noexcept {
  RELOCO_RETURN_IF_ERROR(derive(session, k, h, of_client ? 'A' : 'B', out.first(iv_size)));
  return derive(session, k, h, of_client ? 'C' : 'D', out.subspan(iv_size));
}

/** @brief The names in the first message of the other side. */
struct RELOCO_POINTER hello {
  string_view exchanges;
  string_view keys;
  bool can_talk{false}; // has our cipher, and needs no compression
  bool guessed{false};
};
[[nodiscard]] inline result<hello> read_hello(span<const std::byte> payload RELOCO_LIFETIMEBOUND) noexcept {
  byte_reader in(payload);
  hello h;
  RELOCO_RETURN_IF_ERROR(in.try_skip(17));
  RELOCO_ASSIGN_OR_RETURN(h.exchanges, read_text(in));
  RELOCO_ASSIGN_OR_RETURN(h.keys, read_text(in));
  RELOCO_ASSIGN_OR_RETURN(const string_view ciphers_in, read_text(in));
  RELOCO_ASSIGN_OR_RETURN(const string_view ciphers_out, read_text(in));
  RELOCO_RETURN_IF_ERROR(read_bytes(in));
  RELOCO_RETURN_IF_ERROR(read_bytes(in));
  RELOCO_ASSIGN_OR_RETURN(const string_view packers_in, read_text(in));
  RELOCO_ASSIGN_OR_RETURN(const string_view packers_out, read_text(in));
  RELOCO_RETURN_IF_ERROR(read_bytes(in));
  RELOCO_RETURN_IF_ERROR(read_bytes(in));
  RELOCO_ASSIGN_OR_RETURN(h.guessed, read_bool(in));
  h.can_talk = has_name(ciphers_in, cipher_name) && has_name(ciphers_out, cipher_name) &&
               has_name(packers_in, "none") && has_name(packers_out, "none");
  return h;
}

/** @brief How much the two may send on the channel, and what came of that. */
struct channel {
  std::uint32_t theirs{0}; // the other side's number of it
  std::uint32_t window_out{0};
  std::uint32_t max_out{0};
  std::uint32_t window_in{0};
  std::uint32_t used{0}; // and not given back yet
  bool blocked{false};   // something could not be sent
  bool input_ended{false};

  [[nodiscard]] result<void> take_window(byte_reader &in) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t more, in.try_read_be<std::uint32_t>());
    if (more > UINT32_MAX - window_out) {
      return reloco::unexpected(error::bad_message);
    }
    window_out += more;
    return {};
  }
  [[nodiscard]] result<span<const std::byte>> take_data(byte_reader &in, std::uint8_t type) noexcept {
    if (type == msg_more_data) {
      RELOCO_RETURN_IF_ERROR(in.try_skip(4));
    }
    RELOCO_ASSIGN_OR_RETURN(const auto data, read_bytes(in));
    if (data.size() > window_in || input_ended) {
      return reloco::unexpected(error::bad_message);
    }
    window_in -= static_cast<std::uint32_t>(data.size());
    used += static_cast<std::uint32_t>(data.size());
    return data;
  }
  /** @brief Lets the other side send again what it has sent, once that is half of @p window. */
  template <typename Cipher> [[nodiscard]] result<void> give_back(sender<Cipher> &to, std::uint32_t window) noexcept {
    if (used == 0 || used < window / 2) {
      return {};
    }
    writer w(to.message(msg_window));
    w.number(theirs);
    w.number(used);
    window_in += used;
    used = 0;
    return to.send(w.finish());
  }
  template <typename Cipher>
  [[nodiscard]] result<std::size_t> write(sender<Cipher> &to, span<const std::byte> data, bool errors,
                                          bool may_send) noexcept {
    const std::size_t head = errors ? 12 : 8;
    const std::size_t room = to.free_room();
    blocked = !data.empty();
    if (!may_send || room <= saturating_sum(to.around, head)) {
      return std::size_t{0};
    }
    const std::size_t n = std::min({data.size(), room - to.around - head, static_cast<std::size_t>(window_out),
                                    static_cast<std::size_t>(max_out)});
    if (n == 0) {
      return n;
    }
    writer w(to.message(errors ? msg_more_data : msg_data));
    w.number(theirs);
    if (errors) {
      w.number(1);
    }
    w.bytes(data.first(n));
    RELOCO_RETURN_IF_ERROR(to.send(w.finish()));
    window_out -= static_cast<std::uint32_t>(n);
    blocked = n != data.size();
    return n;
  }
};
/** @brief Sends a message of nothing but the channel's number. */
template <typename Cipher>
[[nodiscard]] result<void> send_channel(sender<Cipher> &to, std::uint32_t channel, std::uint8_t type) noexcept {
  writer w(to.message(type));
  w.number(channel);
  return to.send(w.finish());
}
template <typename Cipher> void say_goodbye(sender<Cipher> &to, std::uint32_t reason) noexcept {
  writer w(to.message(msg_disconnect));
  w.number(reason);
  w.text({});
  w.text({});
  (void)to.send(w.finish()); // without room the other side is not told
}

using random_source = function_ref<result<void>(span<std::byte>)>;
/** @brief Makes a half of the secret in @p ours, and the secret with @p theirs. */
[[nodiscard]] RELOCO_NOINLINE inline result<x25519_shared_secret>
agree_curve(const random_source &random_of, span<const std::byte> theirs, span<std::byte> ours) noexcept {
  secret<array<std::byte, 32>> random;
  RELOCO_RETURN_IF_ERROR(random_of(random.expose_mut().as_span()));
  x25519 me(random.expose().as_span());
  RELOCO_ASSIGN_OR_RETURN(const x25519_public_key mine, me.public_key());
  ours.copy_from(mine.as_span());
  x25519_public_key them{};
  them.as_span().copy_from(theirs);
  return me.agree(them);
}

struct no_kem {};

/** @brief That of AES-256-GCM, by way of a parameter, as a program that only includes this may have no library for it.
 */
template <pk_kind> struct cipher_for {
  using type = cipher<aes_256_gcm>;
};

} // namespace detail::ssh

template <typename HostKey, bool PostQuantum = can_use_ml_kem> class ssh_server;

/** @brief One connection; see `ssh.hpp`. It stays where it is made. */
template <detail::pk_kind Kind, bool PostQuantum> class RELOCO_POINTER ssh_server<detail::signer<Kind>, PostQuantum> {
  using kind = ssh_event_kind;
  using cipher = typename detail::ssh::cipher_for<Kind>::type;
  using place = detail::ssh::place;
  static_assert(Kind != detail::pk_kind::x25519, "ssh_server: this is no key to sign with");
  static_assert(!PostQuantum || can_use_ml_kem, "ssh_server: the crypto library has no ML-KEM");

public:
  using host_key = detail::signer<Kind>;
  static constexpr std::size_t min_room = PostQuantum ? 2048 : 1024; /**< Of each room; clients may need more. */

  /** @brief All of these are borrowed. The rooms are for this connection alone. */
  ssh_server(host_key &key RELOCO_LIFETIMEBOUND, ssh_random random RELOCO_LIFETIMEBOUND,
             span<std::byte> in_room RELOCO_LIFETIMEBOUND, span<std::byte> out_room RELOCO_LIFETIMEBOUND,
             const ssh_settings &settings = {}) noexcept
      : key_(key), random_(random), input_(in_room), output_(out_room), settings_(settings) {
    RELOCO_ASSERT(in_room.size() >= min_room && out_room.size() >= min_room, "ssh_server: too little room");
  }
  ssh_server(const ssh_server &) = delete;
  ssh_server &operator=(const ssh_server &) = delete;
  ~ssh_server() = default;

  /** @brief Begins, once: what a server says first is then in `output`. */
  [[nodiscard]] result<void> start() noexcept {
    RELOCO_ASSERT(stage_ == stage::fresh, "ssh_server: started twice");
    stage_ = stage::version;
    output_.line(detail::ssh::our_version);
    RELOCO_RETURN_IF_ERROR(random_(cookie_.as_span()));
    return send_kexinit();
  }

  /** @brief Where bytes of the client go; tell `received` how many there are. */
  [[nodiscard]] span<std::byte> receive_room() noexcept RELOCO_LIFETIMEBOUND { return input_.room(); }
  void received(std::size_t count) noexcept { input_.received(count); }
  /** @brief What to send to the client; tell `sent` how much was. */
  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND { return output_.output(); }
  void sent(std::size_t count) noexcept { output_.sent(count); }
  /** @brief `output`, for a transfer that goes on by itself: `write` and the others may be called meanwhile, and leave
   * these bytes where they are until `sent`. */
  [[nodiscard]] span<const std::byte> begin_send() noexcept RELOCO_LIFETIMEBOUND { return output_.begin_send(); }
  /** @brief Whether something that `write` or `finish` could not do may be done now; true once, as for the event
   * `writable`, for when bytes were sent while nothing is received. */
  [[nodiscard]] bool take_writable() noexcept {
    if (!flow_.blocked || !program_ || closing_ || stage_ != stage::open || exchange_ != exchange::none ||
        flow_.window_out == 0 || output_.free_room() < min_room / 2) {
      return false;
    }
    flow_.blocked = false;
    return true;
  }

  /** @brief Whether the last `next` found no whole message. If not, it waits for `output` to be sent. */
  [[nodiscard]] bool needs_input() const noexcept { return needs_input_; }

  /**
   * @brief What happens next, by what was received. `busy`: there is no room for answers, so send `output` first. Any
   * other error ends the connection: send `output`, which tells the client, and close it. `bad_message` for what is
   * no SSH, `unsupported_operation` if the two have no algorithm in common, `security_violation` for a wrong
   * message or too many logins, `message_too_large` if there is no room for a message.
   */
  [[nodiscard]] RELOCO_NOINLINE result<ssh_event> next() & noexcept RELOCO_LIFETIMEBOUND {
    needs_input_ = false;
    if (stage_ == stage::over) {
      if (why_.has_value()) {
        return reloco::unexpected(*why_);
      }
      return event(kind::disconnected);
    }
    RELOCO_ASSERT(stage_ != stage::fresh, "ssh_server: not started");
    if (output_.free_room() < min_room / 2 + min_room / 4) {
      return reloco::unexpected(error::busy);
    }
    if (const auto ok = finish_last(); !ok) {
      return reloco::unexpected(fail(ok.error()));
    }
    for (;;) {
      if (output_.free_room() < min_room / 2 + min_room / 4) {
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
      if (line) {
        if (const auto ok = keep_version(); !ok) {
          return reloco::unexpected(fail(ok.error()));
        }
        continue;
      }
      ssh_event e;
      if (const auto ok = handle(e); !ok) {
        return reloco::unexpected(fail(ok.error()));
      }
      if (e.kind != kind::none) {
        return e;
      }
    }
  }

  /** @brief Says yes to what the last event asks. `invalid_state` if that asked nothing. */
  [[nodiscard]] result<void> allow() noexcept {
    const question q = question_;
    question_ = question::nothing;
    switch (q) {
    case question::key: {
      detail::ssh::writer w(output_.message(detail::ssh::msg_login_key_ok));
      w.text(detail::ssh::as_text(input_.part(name_)));
      w.bytes(input_.part(blob_));
      return output_.send(w.finish());
    }
    case question::login:
      stage_ = stage::open;
      return output_.send_simple(detail::ssh::msg_login_success);
    case question::program:
      program_ = true;
      return answer(true);
    case question::nothing:
      break;
    }
    return reloco::unexpected(error::invalid_state);
  }
  /** @brief Whether the client has proved who it is, and you allowed it. */
  [[nodiscard]] bool logged_in() const noexcept { return stage_ == stage::open; }

  /**
   * @brief Sends output of the shell or command, or what it says about errors; how much of it was taken, which is
   * less while `output` is full, the client does not read or new keys are being made: go on after the event `writable`.
   * `invalid_state` if there is no shell or command.
   */
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) noexcept { return write_to(data, false); }
  [[nodiscard]] result<std::size_t> write_error(span<const std::byte> data) noexcept { return write_to(data, true); }

  /** @brief The shell or command has ended, with @p status, 0 for success. `try_again` while there is no room for that
   * or new keys are being made: go on after the event `writable`. `invalid_state` if there is none, or this was said
   * already. */
  [[nodiscard]] result<void> finish(std::uint32_t status) noexcept {
    if (!program_ || closing_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (exchange_ != exchange::none || output_.free_room() < 256) {
      flow_.blocked = true;
      return reloco::unexpected(error::try_again);
    }
    closing_ = true;
    {
      detail::ssh::writer w(output_.message(detail::ssh::msg_channel_request));
      w.number(flow_.theirs);
      w.text("exit-status");
      w.byte(0);
      w.number(status);
      RELOCO_RETURN_IF_ERROR(output_.send(w.finish()));
    }
    RELOCO_RETURN_IF_ERROR(send_channel(detail::ssh::msg_eof));
    return send_channel(detail::ssh::msg_close);
  }
  /** @brief Ends everything; `output` tells the client. */
  void disconnect() noexcept {
    if (stage_ != stage::over) {
      detail::ssh::say_goodbye(output_, 11);
      stage_ = stage::over;
    }
  }

private:
  enum class stage : std::uint8_t { fresh, version, keys, service, login, open, over };
  enum class exchange : std::uint8_t { none, hello, secret, confirm }; // what the client has to send next
  enum class question : std::uint8_t { nothing, key, login, program };
  [[nodiscard]] static ssh_event event(kind k) noexcept {
    ssh_event e;
    e.kind = k;
    return e;
  }
  /** @brief What remained to do for the last event. */
  [[nodiscard]] result<void> finish_last() noexcept {
    const question q = question_;
    question_ = question::nothing;
    if (has_password_) {
      input_.wipe();
      has_password_ = false;
    }
    if (q == question::program) {
      return answer(false);
    }
    if (q != question::nothing) {
      return refuse_login();
    }
    return closing_ ? result<void>() : flow_.give_back(output_, settings_.window);
  }
  [[nodiscard]] error fail(error e) noexcept {
    // A message that ends too early is what these mean here.
    const error shown = e == error::out_of_bounds ? error::bad_message : e;
    if (stage_ != stage::over) {
      detail::ssh::say_goodbye(output_, shown == error::unsupported_operation ? 3U
                                        : too_many_                           ? 14U
                                        : shown == error::security_violation  ? 5U
                                                                              : 2U);
      stage_ = stage::over;
      why_ = shown;
    }
    return shown;
  }

  // What is received.

  [[nodiscard]] result<void> keep_version() noexcept {
    const auto line = input_.payload();
    if (!detail::ssh::as_text(line).starts_with("SSH-2.0-")) {
      return failed(error::bad_message);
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
      return stage_ == stage::keys && strict_ ? failed(error::security_violation) : result<void>();
    }
    if (exchange_ != exchange::none || type == detail::ssh::msg_kexinit) {
      return handle_exchange(type);
    }
    if (type == detail::ssh::msg_service_request && stage_ == stage::service) {
      RELOCO_ASSIGN_OR_RETURN(const string_view name, detail::ssh::read_text(in));
      if (name != "ssh-userauth") {
        return failed(error::bad_message);
      }
      stage_ = stage::login;
      detail::ssh::writer w(output_.message(detail::ssh::msg_service_accept));
      w.text("ssh-userauth");
      return output_.send(w.finish());
    }
    if (type == detail::ssh::msg_login && stage_ == stage::login) {
      return handle_login(e);
    }
    if (type == detail::ssh::msg_login && stage_ == stage::open) {
      return {}; // as the RFC has it
    }
    if (type < detail::ssh::msg_global_request) {
      detail::ssh::writer w(output_.message(detail::ssh::msg_unimplemented));
      w.number(input_.number());
      return output_.send(w.finish());
    }
    if (stage_ != stage::open) {
      return failed(error::security_violation);
    }
    return handle_channel(type, e);
  }
  [[nodiscard]] static result<void> failed(error e) noexcept { return reloco::unexpected(e); }

  // Keys.

  [[nodiscard]] result<void> handle_exchange(std::uint8_t type) noexcept {
    if (type == detail::ssh::msg_kexinit && (exchange_ == exchange::hello || exchange_ == exchange::none)) {
      return handle_hello();
    }
    if (exchange_ == exchange::secret && type == detail::ssh::msg_kex_init) {
      if (skip_guess_) {
        skip_guess_ = false;
        return {};
      }
      return handle_secret();
    }
    if (exchange_ == exchange::confirm && type == detail::ssh::msg_newkeys && input_.payload().size() == 1) {
      input_.set_key(next_opens_.expose().as_span());
      secure_wipe(next_opens_.expose_mut());
      exchange_ = exchange::none;
      if (strict_) {
        input_.restart();
      }
      if (stage_ == stage::keys) {
        stage_ = stage::service;
      }
      return {};
    }
    return failed(error::bad_message);
  }
  /** @brief Writes our half of the negotiation, without the number of the message. */
  static void write_kexinit(detail::ssh::writer &w, const array<std::byte, 16> &cookie) noexcept {
    w.raw(cookie.as_span());
    // What this server can, and "strict": see handle.
    w.text(PostQuantum ? string_view("mlkem768x25519-sha256,curve25519-sha256,curve25519-sha256@libssh.org,"
                                     "kex-strict-s-v00@openssh.com")
                       : string_view("curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-s-v00@openssh.com"));
    w.text(detail::ssh::names_of(Kind).key);
    w.text(detail::ssh::cipher_name);
    w.text(detail::ssh::cipher_name);
    w.text("hmac-sha2-256"); // for clients that insist on one; this cipher needs none
    w.text("hmac-sha2-256");
    w.text("none");
    w.text("none");
    w.text({});
    w.text({});
    w.byte(0);
    w.number(0);
  }
  [[nodiscard]] result<void> send_kexinit() noexcept {
    detail::ssh::writer w(output_.message(detail::ssh::msg_kexinit));
    write_kexinit(w, cookie_);
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> handle_hello() noexcept {
    RELOCO_ASSIGN_OR_RETURN(const auto theirs, detail::ssh::read_hello(input_.payload()));
    const string_view exchanges = theirs.exchanges;
    const string_view key = detail::ssh::names_of(Kind).key;
    const string_view chosen = choose(exchanges);
    if (chosen.empty() || !detail::ssh::has_name(theirs.keys, key) || !theirs.can_talk) {
      return failed(error::unsupported_operation);
    }
    hybrid_ = chosen == detail::ssh::hybrid_name;
    skip_guess_ =
        theirs.guessed && (detail::ssh::first_name(exchanges) != chosen || detail::ssh::first_name(theirs.keys) != key);
    if (stage_ == stage::keys) {
      strict_ = detail::ssh::has_name(exchanges, "kex-strict-c-v00@openssh.com");
      if (strict_ && input_.number() != 0) {
        return failed(error::security_violation);
      }
    } else {
      RELOCO_RETURN_IF_ERROR(random_(cookie_.as_span()));
      RELOCO_RETURN_IF_ERROR(send_kexinit());
    }
    exchange_ = exchange::secret;
    return hash_hellos();
  }
  [[nodiscard]] static string_view choose(string_view theirs RELOCO_LIFETIMEBOUND) noexcept {
    while (!theirs.empty()) {
      const string_view name = detail::ssh::first_name(theirs);
      if ((PostQuantum && name == detail::ssh::hybrid_name) || name == "curve25519-sha256" ||
          name == "curve25519-sha256@libssh.org") {
        return name;
      }
      theirs = theirs.substr(std::min(name.size() + 1, theirs.size()));
    }
    return {};
  }
  [[nodiscard]] RELOCO_NOINLINE result<void> hash_hellos() noexcept {
    hash_.emplace();
    detail::ssh::hash_bytes(*hash_, version_.as_span().first(version_size_));
    detail::ssh::hash_bytes(*hash_, detail::ssh::our_version.as_bytes());
    detail::ssh::hash_bytes(*hash_, input_.payload());
    // Ours again, in room that is free, but not sent.
    const span<std::byte> room = output_.message(detail::ssh::msg_kexinit);
    detail::ssh::writer w(room);
    write_kexinit(w, cookie_);
    if (!w.ok()) {
      return failed(error::busy);
    }
    detail::ssh::hash_number(*hash_, static_cast<std::uint32_t>(w.size() + 1));
    const array<std::byte, 1> type{static_cast<std::byte>(detail::ssh::msg_kexinit)};
    hash_->update(type.as_span()).update(room.first(w.size()));
    return {};
  }

  using kem = std::conditional_t<PostQuantum, ml_kem_768_sender, detail::ssh::no_kem>;
  using shared = secret<array<std::byte, 37>>; // as it is hashed

  /** @brief The client's half of the secret came: makes ours, and the keys. */
  [[nodiscard]] result<void> handle_secret() noexcept {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    RELOCO_ASSIGN_OR_RETURN(const auto theirs, detail::ssh::read_bytes(in));
    if (theirs.size() != (hybrid_ ? kem_key_size : 0U) + 32U || !in.at_end()) {
      return failed(error::bad_message);
    }
    shared k;
    std::size_t k_size = 0;
    sha256_digest h{};
    {
      const span<std::byte> room = output_.message(detail::ssh::msg_kex_reply);
      detail::ssh::writer w(room);
      constexpr std::size_t blob = detail::ssh::key_blob_size<Kind>();
      w.number(static_cast<std::uint32_t>(blob));
      detail::ssh::write_key_blob(w, key_);
      hash_->update(room.first(w.size()));
      detail::ssh::hash_bytes(*hash_, theirs);
      const std::size_t at = w.size();
      const std::size_t half = (hybrid_ ? kem_ciphertext_size : 0U) + 32U;
      w.number(static_cast<std::uint32_t>(half));
      if (!w.ok() || room.size() < at + 4 + half) {
        return failed(error::busy);
      }
      RELOCO_ASSIGN_OR_RETURN(k_size, agree(random_, kem_, hybrid_, theirs, room.subspan(at + 4, half), k));
      hash_->update(room.subspan(at, 4 + half)).update(k.expose().as_span().first(k_size));
      RELOCO_ASSIGN_OR_RETURN(h, hash_->finish());
      hash_.reset();
      detail::ssh::writer rest(room.subspan(at + 4 + half));
      RELOCO_RETURN_IF_ERROR(detail::ssh::sign(rest, key_, h.as_span()));
      if (!rest.ok()) {
        return failed(error::busy);
      }
      RELOCO_RETURN_IF_ERROR(output_.send(at + 4 + half + rest.size()));
    }
    if (stage_ == stage::keys) {
      session_ = h;
    }
    RELOCO_RETURN_IF_ERROR(output_.send_simple(detail::ssh::msg_newkeys));
    return make_keys(k.expose().as_span().first(k_size), h);
  }
  static constexpr std::size_t kem_key_size = detail::kem_public_size(detail::kem_kind::ml_kem_768);
  static constexpr std::size_t kem_ciphertext_size = detail::kem_ciphertext_size(detail::kem_kind::ml_kem_768);

  /** @brief Writes our half to @p ours, and the secret, as it is hashed, to @p k; its size. */
  [[nodiscard]] RELOCO_NOINLINE static result<std::size_t> agree(const ssh_random &random_of, kem &post_quantum,
                                                                 bool hybrid, span<const std::byte> theirs,
                                                                 span<std::byte> ours, shared &k) noexcept {
    detail::ssh::writer w(k.expose_mut().as_span());
    if constexpr (PostQuantum) {
      if (hybrid) {
        secret<array<std::byte, 32>> random;
        RELOCO_RETURN_IF_ERROR(random_of(random.expose_mut().as_span()));
        RELOCO_ASSIGN_OR_RETURN(const auto first,
                                post_quantum.encapsulate(theirs.first(kem_key_size), random.expose().as_span(),
                                                         ours.first(kem_ciphertext_size)));
        RELOCO_ASSIGN_OR_RETURN(const auto second, detail::ssh::agree_curve(random_of, theirs.subspan(kem_key_size),
                                                                            ours.subspan(kem_ciphertext_size)));
        sha256_hasher both;
        RELOCO_ASSIGN_OR_RETURN(auto mixed,
                                both.update(first.expose().as_span()).update(second.expose().as_span()).finish());
        w.bytes(mixed.as_span());
        secure_wipe(mixed);
        return w.size();
      }
    }
    RELOCO_ASSIGN_OR_RETURN(const auto only, detail::ssh::agree_curve(random_of, theirs, ours));
    w.big_number(only.expose().as_span());
    return w.size();
  }
  [[nodiscard]] result<void> make_keys(span<const std::byte> k, const sha256_digest &h) noexcept {
    secret<array<std::byte, cipher::material>> made;
    RELOCO_RETURN_IF_ERROR(detail::ssh::derive_pair(session_, k, h, true, next_opens_.expose_mut().as_span()));
    RELOCO_RETURN_IF_ERROR(detail::ssh::derive_pair(session_, k, h, false, made.expose_mut().as_span()));
    output_.set_key(made.expose().as_span());
    exchange_ = exchange::confirm;
    return {};
  }
  // Logins.

  [[nodiscard]] result<void> refuse_login() noexcept {
    if (++attempts_ >= settings_.max_attempts) {
      too_many_ = true;
      return failed(error::security_violation);
    }
    detail::ssh::writer w(output_.message(detail::ssh::msg_login_failure));
    w.text(settings_.keys && settings_.passwords ? string_view("publickey,password")
           : settings_.keys                      ? string_view("publickey")
                                                 : string_view("password"));
    w.byte(0);
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> handle_login(ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    RELOCO_ASSIGN_OR_RETURN(const string_view user, detail::ssh::read_text(in));
    RELOCO_ASSIGN_OR_RETURN(const string_view service, detail::ssh::read_text(in));
    RELOCO_ASSIGN_OR_RETURN(const string_view method, detail::ssh::read_text(in));
    if (service != "ssh-connection") {
      return refuse_login();
    }
    if (method == "password" && settings_.passwords) {
      RELOCO_ASSIGN_OR_RETURN(const bool changes, detail::ssh::read_bool(in));
      RELOCO_ASSIGN_OR_RETURN(const auto password, detail::ssh::read_bytes(in));
      has_password_ = true;
      if (changes) {
        return refuse_login();
      }
      question_ = question::login;
      e.kind = kind::login;
      e.user = user;
      e.password = password;
      return {};
    }
    if (method != "publickey" || !settings_.keys) {
      return refuse_login();
    }
    RELOCO_ASSIGN_OR_RETURN(const bool is_signed, detail::ssh::read_bool(in));
    RELOCO_ASSIGN_OR_RETURN(const auto name, detail::ssh::read_bytes(in));
    name_ = input_.place_of(name, in);
    RELOCO_ASSIGN_OR_RETURN(const auto blob, detail::ssh::read_bytes(in));
    blob_ = input_.place_of(blob, in);
    const std::size_t signed_size = in.position();
    const string_view type = detail::ssh::as_text(name);
    if (!detail::ssh::knows_key(type)) {
      return refuse_login();
    }
    if (is_signed) {
      RELOCO_ASSIGN_OR_RETURN(const auto raw, detail::ssh::read_bytes(in));
      const place sig = input_.place_of(raw, in);
      if (!verify_login(sig, signed_size)) {
        return refuse_login();
      }
    }
    question_ = is_signed ? question::login : question::key;
    byte_reader again(input_.payload()); // as the check wrote to the room
    RELOCO_RETURN_IF_ERROR(again.try_skip(1));
    e.kind = kind::login;
    RELOCO_ASSIGN_OR_RETURN(e.user, detail::ssh::read_text(again));
    e.key = input_.part(blob_);
    return {};
  }
  /** @brief Checks the signature over the session and the message up to it. */
  [[nodiscard]] result<void> verify_login(place sig, std::size_t signed_size) noexcept {
    // The library wants it in one piece: the session's name goes before the message, over what was used up.
    input_.put_before(session_);
    const auto message = input_.with_text(signed_size);
    if constexpr (detail::ssh::can_verify<detail::pk_kind::ed25519>()) {
      if (detail::ssh::as_text(input_.part(name_)) == "ssh-ed25519") {
        return detail::ssh::verify<detail::pk_kind::ed25519>(input_.part(blob_), message, input_.part(sig));
      }
    }
    if constexpr (detail::ssh::can_verify<detail::pk_kind::ecdsa_p256>()) {
      return detail::ssh::verify<detail::pk_kind::ecdsa_p256>(input_.part(blob_), message, input_.part(sig));
    }
    return failed(error::security_violation);
  }

  // The channel.

  [[nodiscard]] result<void> handle_channel(std::uint8_t type, ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    if (type == detail::ssh::msg_global_request) {
      RELOCO_RETURN_IF_ERROR(detail::ssh::read_bytes(in));
      RELOCO_ASSIGN_OR_RETURN(const bool wants, detail::ssh::read_bool(in));
      return wants ? output_.send_simple(detail::ssh::msg_request_failure) : result<void>();
    }
    if (type == detail::ssh::msg_channel_open) {
      return handle_open();
    }
    if (type < detail::ssh::msg_window || type > detail::ssh::msg_channel_failure) {
      return failed(error::bad_message);
    }
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t channel, in.try_read_be<std::uint32_t>());
    if (channel != 0 || !channel_) {
      return failed(error::bad_message);
    }
    switch (type) {
    case detail::ssh::msg_window:
      return flow_.take_window(in);
    case detail::ssh::msg_data:
    case detail::ssh::msg_more_data: {
      RELOCO_ASSIGN_OR_RETURN(const auto data, flow_.take_data(in, type));
      if (type == detail::ssh::msg_data && program_ && !closing_ && !data.empty()) {
        e.kind = kind::data;
        e.data = data;
      }
      return {};
    }
    case detail::ssh::msg_eof:
      flow_.input_ended = true;
      e.kind = program_ ? kind::end_of_input : kind::none;
      return {};
    case detail::ssh::msg_close:
      channel_ = false;
      program_ = false;
      e.kind = kind::closed;
      return closing_ ? result<void>() : send_channel(detail::ssh::msg_close);
    case detail::ssh::msg_channel_request:
      return handle_request(e);
    default: // answers to what was never asked
      return {};
    }
  }
  [[nodiscard]] result<void> handle_open() noexcept {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(1));
    RELOCO_ASSIGN_OR_RETURN(const string_view type, detail::ssh::read_text(in));
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t theirs, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t window, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t max_packet, in.try_read_be<std::uint32_t>());
    const bool session = type == "session";
    if (!session || channel_) {
      detail::ssh::writer w(output_.message(detail::ssh::msg_channel_refuse));
      w.number(theirs);
      w.number(session ? 4 : 1); // no resources; not allowed
      w.text({});
      w.text({});
      return output_.send(w.finish());
    }
    channel_ = true;
    closing_ = false;
    flow_ = {};
    flow_.theirs = theirs;
    flow_.window_out = window;
    flow_.max_out = max_packet;
    flow_.window_in = settings_.window;
    detail::ssh::writer w(output_.message(detail::ssh::msg_channel_confirm));
    w.number(theirs);
    w.number(0);
    w.number(flow_.window_in);
    w.number(static_cast<std::uint32_t>(std::min<std::size_t>(input_.capacity() - 128, 32768)));
    return output_.send(w.finish());
  }
  [[nodiscard]] result<void> handle_request(ssh_event &e) noexcept RELOCO_LIFETIME_CAPTURE_BY(e) {
    byte_reader in(input_.payload());
    RELOCO_RETURN_IF_ERROR(in.try_skip(5));
    RELOCO_ASSIGN_OR_RETURN(const string_view type, detail::ssh::read_text(in));
    RELOCO_ASSIGN_OR_RETURN(wants_answer_, detail::ssh::read_bool(in));
    if (closing_) {
      return {};
    }
    const bool command = type == "exec";
    const bool subsystem = type == "subsystem";
    if (command || subsystem || type == "shell") {
      if (program_) {
        return answer(false);
      }
      if (command || subsystem) {
        RELOCO_ASSIGN_OR_RETURN(e.text, detail::ssh::read_text(in));
      }
      question_ = question::program;
      e.kind = command ? kind::command : subsystem ? kind::subsystem : kind::shell;
      return {};
    }
    const bool terminal = type == "pty-req";
    if (terminal || type == "window-change") {
      if (terminal) {
        RELOCO_ASSIGN_OR_RETURN(e.text, detail::ssh::read_text(in));
      }
      RELOCO_ASSIGN_OR_RETURN(e.columns, in.try_read_be<std::uint32_t>());
      RELOCO_ASSIGN_OR_RETURN(e.rows, in.try_read_be<std::uint32_t>());
      e.kind = terminal ? kind::terminal : kind::resized;
      return answer_to(output_, flow_.theirs, wants_answer_, true); // `e` has a part of what was received
    }
    if (type == "signal") {
      RELOCO_ASSIGN_OR_RETURN(e.text, detail::ssh::read_text(in));
      e.kind = kind::signal;
      return answer_to(output_, flow_.theirs, wants_answer_, true);
    }
    return answer(false);
  }
  [[nodiscard]] result<void> answer(bool yes) noexcept { return answer_to(output_, flow_.theirs, wants_answer_, yes); }
  [[nodiscard]] static result<void> answer_to(detail::ssh::sender<cipher> &to, std::uint32_t channel, bool wanted,
                                              bool yes) noexcept {
    if (!wanted) {
      return {};
    }
    return detail::ssh::send_channel(to, channel,
                                     yes ? detail::ssh::msg_channel_success : detail::ssh::msg_channel_failure);
  }

  // What is sent.

  [[nodiscard]] result<void> send_channel(std::uint8_t type) noexcept {
    return detail::ssh::send_channel(output_, flow_.theirs, type);
  }
  [[nodiscard]] result<std::size_t> write_to(span<const std::byte> data, bool errors) noexcept {
    if (!program_ || closing_) {
      return reloco::unexpected(error::invalid_state);
    }
    return flow_.write(output_, data, errors, exchange_ == exchange::none);
  }

  host_key &key_;
  ssh_random random_;
  detail::ssh::receiver<cipher> input_;
  detail::ssh::sender<cipher> output_;
  ssh_settings settings_;

  stage stage_{stage::fresh};
  exchange exchange_{exchange::none};
  question question_{question::nothing};
  bool hybrid_{false};
  bool strict_{false};
  bool needs_input_{false};
  bool skip_guess_{false};
  bool has_password_{false};
  bool too_many_{false};
  optional<error> why_{};
  std::uint32_t attempts_{0};
  place name_{}; // of the key that was asked about
  place blob_{};

  bool channel_{false};
  bool program_{false};
  bool closing_{false};
  bool wants_answer_{false};
  detail::ssh::channel flow_{};

  array<std::byte, 16> cookie_{};
  array<std::byte, 255> version_{};
  std::size_t version_size_{0};
  sha256_digest session_{};
  optional<sha256_hasher> hash_{};
  secret<array<std::byte, cipher::material>> next_opens_{};
  kem kem_{};
};

template <detail::pk_kind Kind, typename... Rest>
ssh_server(detail::signer<Kind> &, Rest &&...) -> ssh_server<detail::signer<Kind>>;

} // namespace reloco
