// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file smtp.hpp
 * @brief The client's side of SMTP (RFC 5321, 6409): sends mail through a mail server, with STARTTLS and login. It
 * takes bytes and gives bytes; it knows nothing of sockets and allocates nothing. `io/smtp.hpp` runs it on a
 * connection, and `mail.hpp` writes the messages.
 *
 * Tell it what to do, and then do what `next` says until it is `done`:
 *
 * @code
 * reloco::smtp::client c(memory, "device.example.org");        // 1 KiB or more
 * auto told = c.greet();                                       // then encrypted(), login(), begin(), write()..., end()
 * while (told) {
 *   auto step = c.next();
 *   if (!step) return step.error();                            // see last_reply()
 *   if (*step == smtp::step::done) break;
 *   if (*step == smtp::step::send) { c.sent(send(c.output())); }
 *   if (*step == smtp::step::receive) { c.received(receive(c.receive_room())); }    // 0 at the end of the stream
 * }
 * @endcode
 *
 * - A refusal is `try_again` if the server says that it is for now only (4xx), and `permission_denied` if it is for
 * good (5xx). After it the connection is as good as before: begin the next message.
 * - **Whether the server got a message whose `end` failed with the connection is unknown.** Sending it again may
 * deliver it twice; the same `Message-ID` lets mail programs notice.
 * - The server must not speak before it is asked. If it does, for example because somebody put bytes in front of an
 *   encrypted connection, everything ends with `protocol_error`.
 */

#include "array.hpp"
#include "base64.hpp"
#include "detail/assert.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::smtp {

/** @brief What to do next for a client. */
enum class step : std::uint8_t {
  done,    ///< What it was told is done.
  send,    ///< Send `output()`, and say `sent`.
  receive, ///< Receive into `receive_room()`, and say `received`.
};

/** @brief Whether others can read along, which decides whether a password may be sent. */
enum class privacy : std::uint8_t { open, encrypted };

struct RELOCO_POINTER reply {
  unsigned code{0};   ///< 250, for one; 0: the server has not said anything.
  string_view text{}; ///< Its lines, with '\n' between them, without the codes. What had no room is left out.
};

/** @brief Who sends a message, and who gets it. */
struct RELOCO_POINTER envelope {
  string_view from{};                  ///< Gets the news when it cannot be delivered; empty: nobody.
  span<const string_view> receivers{}; ///< All of them, also those that the message does not mention.
  std::uint64_t size{0};               ///< Of the message, if known: a server can refuse it before it is sent.
  /** @brief One for each receiver, for what the server said of each: 250, 550 and so on. With it, the message goes to
   * those who were accepted, if any; without it, to all or to nobody. */
  span<std::uint16_t> codes{};
};

/** @brief How to log in. */
struct RELOCO_POINTER credentials {
  string_view user{};
  string_view password{};
  string_view token{}; ///< Instead of a password: an OAuth 2 access token (`XOAUTH2`).
};

/** @brief Talks to a server; see the file comment. */
class RELOCO_POINTER client {
public:
  static constexpr std::size_t min_memory = 1024;

  /**
   * @brief @p memory holds one command or reply at a time: `min_memory` or more (more for long tokens, and to send in
   * larger pieces). @p own_name is our host's name, or `[192.0.2.7]`.
   */
  client(span<std::byte> memory RELOCO_LIFETIMEBOUND, string_view own_name RELOCO_LIFETIMEBOUND,
         privacy p = privacy::open) noexcept
      : memory_(memory), own_name_(own_name), privacy_(p) {}
  client(const client &) = delete;
  client &operator=(const client &) = delete;
  /** @brief Wipes the memory, where a password may have been. */
  ~client() { secure_wipe(memory_); }

  // ---- what to do. Each goes on with next(), until that says `done` or fails.

  /** @brief First: waits for the server's greeting, and asks what it can. */
  [[nodiscard]] result<void> greet() noexcept {
    if (stage_ != stage::fresh || memory_.size() < min_memory || !is_word(own_name_)) {
      return reloco::unexpected(stage_ != stage::fresh ? error::invalid_state : error::invalid_argument);
    }
    wait_for(expecting::greeting);
    return {};
  }
  /** @brief Asks for encryption. When this is done, do the TLS handshake, and go on with `encrypted`.
   * `unsupported_operation` if the server cannot. */
  [[nodiscard]] result<void> start_tls() noexcept {
    if (stage_ != stage::idle || privacy_ == privacy::encrypted) {
      return reloco::unexpected(error::invalid_state);
    }
    if (!can_.starttls) {
      return reloco::unexpected(error::unsupported_operation);
    }
    say("STARTTLS\r\n", expecting::tls);
    return {};
  }
  /** @brief After the handshake: asks again what the server can, as what it said before may have been forged. */
  [[nodiscard]] result<void> encrypted() noexcept {
    if (stage_ != stage::handshake) {
      return reloco::unexpected(error::invalid_state);
    }
    privacy_ = privacy::encrypted;
    hello();
    return {};
  }
  /**
   * @brief Logs in. `security_violation` if the connection is not encrypted, `unsupported_operation` if the server has
   * none of the ways we know (`PLAIN`, `LOGIN`, `XOAUTH2`), `capacity_exceeded` if the memory is too small for it.
   * Keep @p c until this is done.
   */
  [[nodiscard]] RELOCO_NOINLINE result<void> login(credentials c RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (stage_ != stage::idle) {
      return reloco::unexpected(error::invalid_state);
    }
    if (privacy_ != privacy::encrypted) {
      return reloco::unexpected(error::security_violation);
    }
    if (has_control(c.user) || has_control(c.token) || c.user.empty() || c.password.find('\0') != string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    who_ = c;
    if (!c.token.empty()) {
      return can_.xoauth2 ? say_token() : reloco::unexpected(error::unsupported_operation);
    }
    if (can_.plain) {
      return say_plain();
    }
    if (can_.login) {
      say("AUTH LOGIN\r\n", expecting::ask_user);
      return {};
    }
    return reloco::unexpected(error::unsupported_operation);
  }
  /**
   * @brief Begins a message. `message_too_large` if the server said it takes none of that size,
   * `unsupported_operation` if an address is not ASCII and the server cannot do that. After a refusal, `refused` tells
   * which receiver it was. Keep what @p e refers to until this is done.
   */
  [[nodiscard]] RELOCO_NOINLINE result<void> begin(envelope e RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (stage_ != stage::idle) {
      return reloco::unexpected(error::invalid_state);
    }
    bool international = !is_ascii(e.from);
    bool good = !e.receivers.empty() && (e.from.empty() || is_path(e.from)) &&
                (e.codes.empty() || e.codes.size() == e.receivers.size());
    for (const string_view to : e.receivers) {
      good = good && is_path(to);
      international = international || !is_ascii(to);
    }
    if (!good) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (international && !can_.international) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (can_.size != 0 && e.size > can_.size) {
      return reloco::unexpected(error::message_too_large);
    }
    envelope_ = e;
    international_ = international;
    receiver_ = 0;
    accepted_ = 0;
    if (dirty_) {
      say("RSET\r\n", expecting::reset);
    } else {
      say_from();
    }
    return {};
  }
  /** @brief The next piece of the message, of any size. Keep @p data until this is done. Any kind of line end becomes
   * the one that SMTP wants. */
  [[nodiscard]] result<void> write(span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (stage_ != stage::data) {
      return reloco::unexpected(error::invalid_state);
    }
    data_ = data;
    encode();
    return {};
  }
  /** @brief Ends the message. When this is done, the server has it and is responsible for it. */
  [[nodiscard]] result<void> end() noexcept {
    if (stage_ != stage::data) {
      return reloco::unexpected(error::invalid_state);
    }
    begin_line();
    if (after_cr_ || !line_start_) {
      put(after_cr_ ? string_view("\n") : string_view("\r\n"));
    }
    put(".\r\n");
    finish_line(expecting::delivered);
    return {};
  }
  /** @brief Says goodbye. Then close the connection. A message that was not ended is not sent. */
  [[nodiscard]] result<void> quit() noexcept {
    if (stage_ != stage::idle) {
      return reloco::unexpected(error::invalid_state);
    }
    say("QUIT\r\n", expecting::goodbye);
    return {};
  }

  // ---- the bytes

  /** @brief What to do now. An error that is no refusal is the last thing: close the connection. */
  [[nodiscard]] RELOCO_NOINLINE result<step> next() noexcept {
    for (;;) {
      if (stage_ == stage::broken) {
        return reloco::unexpected(failure_);
      }
      if (sent_ < out_) {
        return step::send;
      }
      if (stage_ == stage::data && !data_.empty()) {
        encode();
        continue;
      }
      if (expecting_ == expecting::nothing) {
        return step::done;
      }
      if (!asked_) { // the command is sent, and its memory is free for the reply
        secure_wipe(memory_.first(out_));
        out_ = sent_ = 0;
        kept_ = begin_ = end_ = 0;
        code_ = 0;
        asked_ = true;
      }
      const auto whole = read_line();
      if (!whole) {
        return broken(whole.error());
      }
      if (!*whole) {
        return step::receive;
      }
      const result<void> r = act();
      if (!r) {
        return reloco::unexpected(r.error());
      }
    }
  }
  /** @brief What is to be sent, after `step::send`. */
  [[nodiscard]] span<const std::byte> output() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(memory_).subspan(sent_, out_ - sent_);
  }
  /** @brief The first @p n bytes of it are on their way. */
  void sent(std::size_t n) noexcept {
    RELOCO_ASSERT(n <= out_ - sent_, "smtp: more was sent than there was");
    sent_ += n;
  }
  /** @brief Where to receive, after `step::receive`: never empty. */
  [[nodiscard]] span<std::byte> receive_room() noexcept RELOCO_LIFETIMEBOUND { return memory_.subspan(end_); }
  /** @brief @p n bytes came; 0: the server has closed the connection. */
  void received(std::size_t n) noexcept {
    RELOCO_ASSERT(n <= memory_.size() - end_, "smtp: more was received than there was room for");
    end_ += n;
    if (n == 0 && stage_ != stage::broken) {
      // Many servers do not wait to say goodbye.
      if (expecting_ == expecting::goodbye) {
        expecting_ = expecting::nothing;
        stage_ = stage::over;
      } else {
        (void)broken(error::connection_reset);
      }
    }
  }

  // ---- what we know

  /** @brief What the server said last, until the next thing that this is told. */
  [[nodiscard]] reply last_reply() const noexcept RELOCO_LIFETIMEBOUND {
    return {code_, string_view::from_bytes(span<const std::byte>(memory_).first(asked_ ? kept_ : 0))};
  }
  /** @brief After `begin` was refused: the number of the receiver whom the server did not want; nothing if it was
   * something else. */
  [[nodiscard]] optional<std::size_t> refused() const noexcept { return refused_; }
  [[nodiscard]] bool can_encrypt() const noexcept { return can_.starttls; }
  [[nodiscard]] bool can_log_in() const noexcept { return can_.plain || can_.login || can_.xoauth2; }
  /** @brief The largest message that the server takes, or 0 if it did not say. */
  [[nodiscard]] std::uint64_t max_size() const noexcept { return can_.size; }

private:
  enum class stage : std::uint8_t { fresh, idle, handshake, data, over, broken };
  enum class expecting : std::uint8_t {
    nothing,
    greeting,
    hello,
    old_hello,
    tls,
    ask_user,
    ask_password,
    login,
    reset,
    from,
    receiver,
    data,
    delivered,
    goodbye
  };
  struct abilities {
    bool starttls{false};
    bool plain{false};
    bool login{false};
    bool xoauth2{false};
    bool eight_bit{false};
    bool international{false};
    bool sizes{false};
    std::uint64_t size{0};
  };

  [[nodiscard]] static constexpr bool has_control(string_view s) noexcept {
    for (const char c : s) {
      if (static_cast<unsigned char>(c) < ' ' || c == '\x7f') {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] static constexpr bool is_ascii(string_view s) noexcept {
    for (const char c : s) {
      if (static_cast<unsigned char>(c) >= 0x80) {
        return false;
      }
    }
    return true;
  }
  [[nodiscard]] static constexpr bool is_word(string_view s) noexcept {
    return !s.empty() && s.size() <= 255 && !has_control(s) && is_ascii(s) && s.find(' ') == string_view::npos;
  }
  /** @brief Whether nothing in it could end the address early, and begin something else. */
  [[nodiscard]] static constexpr bool is_path(string_view s) noexcept {
    return !s.empty() && s.size() <= 254 && !has_control(s) && s.find(' ') == string_view::npos &&
           s.find('<') == string_view::npos && s.find('>') == string_view::npos && s.is_valid_utf8();
  }

  result<step> broken(error why) noexcept {
    stage_ = stage::broken;
    failure_ = why;
    return reloco::unexpected(why);
  }

  // Commands, which are put together in the memory. All of them fit: names have at most 255 characters.

  void begin_line() noexcept {
    out_ = sent_ = 0;
    asked_ = false;
    refused_ = nullopt;
  }
  void put(char c) noexcept { memory_[out_++] = static_cast<std::byte>(c); }
  void put(string_view s) noexcept {
    for (const char c : s) {
      put(c);
    }
  }
  void put_number(std::uint64_t n) noexcept {
    array<char, 20> digits{};
    std::size_t at = digits.size();
    do {
      digits[--at] = static_cast<char>('0' + n % 10U);
      n /= 10U;
    } while (n != 0);
    put(string_view(span<const char>(digits).subspan(at)));
  }
  void finish_line(expecting e) noexcept { expecting_ = e; }
  void wait_for(expecting e) noexcept {
    begin_line();
    finish_line(e);
  }
  void say(string_view command, expecting e) noexcept {
    begin_line();
    put(command);
    finish_line(e);
  }
  void hello() noexcept {
    begin_line();
    can_ = {};
    put("EHLO ");
    put(own_name_);
    put("\r\n");
    finish_line(expecting::hello);
  }
  void say_from() noexcept {
    begin_line();
    put("MAIL FROM:<");
    put(envelope_.from);
    put('>');
    if (can_.eight_bit) {
      put(" BODY=8BITMIME");
    }
    if (international_) {
      put(" SMTPUTF8");
    }
    if (can_.sizes && envelope_.size != 0) {
      put(" SIZE=");
      put_number(envelope_.size);
    }
    put("\r\n");
    dirty_ = true;
    finish_line(expecting::from);
  }
  void say_receiver() noexcept {
    begin_line();
    put("RCPT TO:<");
    put(envelope_.receivers[receiver_]);
    put(">\r\n");
    finish_line(expecting::receiver);
  }

  /** @brief Encodes what is in the memory from @p from on, in place. */
  [[nodiscard]] bool encode_rest(std::size_t from) noexcept {
    const std::size_t n = out_ - from;
    const std::size_t encoded = base64_encoded_size(n);
    if (saturating_sum(from, encoded, 2U) > memory_.size()) {
      return false;
    }
    // From the back: 3 bytes are read before the 4 characters that take their place, and more, are written.
    for (std::size_t group = (n + 2) / 3; group-- > 0;) {
      array<std::byte, 3> in{};
      const std::size_t size = std::min<std::size_t>(3, n - group * 3);
      in.as_span().first(size).copy_from(
          span<const std::byte>(memory_).subspan(from).skip_chunks(group, 3).first(size));
      array<char, 4> text{};
      if (!base64_encode(span<const std::byte>(in).first(size), text.as_span())) {
        return false;
      }
      memory_.subspan(from).nth_chunk(group, 4).copy_from(string_view(span<const char>(text)).as_bytes());
      secure_wipe(in);
      secure_wipe(text);
    }
    out_ = from + encoded;
    return true;
  }
  // A command and what follows it in base64: begin_encoded, put(), end_encoded.

  [[nodiscard]] bool begin_encoded(string_view command, std::size_t size) noexcept {
    if (saturating_sum(command.size(), base64_encoded_size(size), 2U) > memory_.size()) {
      return false;
    }
    begin_line();
    put(command);
    return true;
  }
  [[nodiscard]] result<void> end_encoded(std::size_t command, expecting e) noexcept {
    if (!encode_rest(command)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    put("\r\n");
    finish_line(e);
    return {};
  }
  [[nodiscard]] result<void> say_plain() noexcept {
    constexpr string_view command("AUTH PLAIN ");
    if (!begin_encoded(command, who_.user.size() + who_.password.size() + 2)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    put('\0');
    put(who_.user);
    put('\0');
    put(who_.password);
    return end_encoded(command.size(), expecting::login);
  }
  [[nodiscard]] result<void> say_token() noexcept {
    constexpr string_view command("AUTH XOAUTH2 ");
    constexpr string_view before("\1auth=Bearer ");
    if (!begin_encoded(command, 5 + who_.user.size() + before.size() + who_.token.size() + 2)) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    put("user=");
    put(who_.user);
    put(before);
    put(who_.token);
    put("\1\1");
    return end_encoded(command.size(), expecting::login);
  }
  [[nodiscard]] result<void> say_secret(string_view s, expecting e) noexcept {
    if (!begin_encoded({}, s.size())) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    put(s);
    return end_encoded(0, e);
  }

  /** @brief The next bytes of the message: line ends as they have to be, and a second dot where a line begins with
   * one, as a dot alone would be the end. */
  RELOCO_NOINLINE void encode() noexcept {
    out_ = sent_ = 0;
    asked_ = false;
    std::size_t used = 0;
    while (used < data_.size() && out_ + 3 <= memory_.size()) {
      const char c = std::to_integer<char>(data_[used++]);
      if (after_cr_) {
        after_cr_ = false;
        put('\n');
        line_start_ = true;
        if (c == '\n') {
          continue;
        }
      }
      if (c == '\r') {
        put('\r');
        after_cr_ = true;
      } else if (c == '\n') {
        put("\r\n");
        line_start_ = true;
      } else {
        if (c == '.' && line_start_) {
          put('.');
        }
        put(c);
        line_start_ = false;
      }
    }
    data_ = data_.subspan(used);
  }

  // Replies: "250-text" for each line but the last, which is "250 text". Their texts are kept in front, and the bytes
  // that came after them.

  /** @brief Takes the lines that are there. Whether the last one of the reply was among them. */
  [[nodiscard]] RELOCO_NOINLINE result<bool> read_line() noexcept {
    for (;;) {
      const string_view all = string_view::from_bytes(span<const std::byte>(memory_).subspan(begin_, end_ - begin_));
      const std::size_t n = all.find('\n');
      if (n == string_view::npos) {
        return make_room();
      }
      const std::size_t length = n > 0 && all[n - 1] == '\r' ? n - 1 : n;
      unsigned code = 0;
      bool good = length >= 3;
      for (std::size_t i = 0; good && i < 3; ++i) {
        good = all[i] >= '0' && all[i] <= '9';
        code = code * 10U + static_cast<unsigned>(static_cast<unsigned char>(all[i]) - '0');
      }
      const char mark = length > 3 ? all[3] : ' ';
      good = good && code >= 200 && code < 600 && (mark == ' ' || mark == '-') && (code_ == 0 || code_ == code);
      if (!good) {
        return reloco::unexpected(error::protocol_error);
      }
      if (expecting_ == expecting::hello && code == 250 && code_ != 0) {
        learn(all.substr(std::min<std::size_t>(4, length), length - std::min<std::size_t>(4, length)));
      }
      code_ = code;
      keep(begin_ + std::min<std::size_t>(4, length), begin_ + length);
      begin_ += n + 1;
      if (mark == ' ') {
        if (begin_ != end_) { // nobody asked for more
          return reloco::unexpected(error::protocol_error);
        }
        return true;
      }
    }
  }
  /** @brief Adds a line to the text of the reply, unless that would leave no room for the longest line. */
  void keep(std::size_t from, std::size_t to) noexcept {
    const std::size_t size = to - from + (kept_ == 0 ? 0 : 1);
    if (saturating_sum(kept_, size) > memory_.size() / 2) {
      return;
    }
    if (kept_ != 0) {
      memory_[kept_++] = std::byte{'\n'}; // the line begins at least 4 bytes further on
    }
    move_down(from, to, kept_);
    kept_ += to - from;
  }
  [[nodiscard]] result<bool> make_room() noexcept {
    move_down(begin_, end_, kept_);
    end_ = kept_ + (end_ - begin_);
    begin_ = kept_;
    if (end_ == memory_.size()) {
      return reloco::unexpected(error::message_too_large); // a line that does not end
    }
    return false;
  }
  void move_down(std::size_t from, std::size_t to, std::size_t where) noexcept {
    if (from != where) {
      for (; from < to; ++from) {
        memory_[where++] = memory_[from];
      }
    }
  }

  /** @brief A line of the answer to EHLO: "SIZE 35882577", "AUTH PLAIN LOGIN". */
  void learn(string_view line) noexcept {
    const std::size_t space = std::min(line.find(' '), line.size());
    const string_view word = line.substr(0, space);
    string_view rest = line.substr(space, line.size() - space).trim_ascii();
    const auto is = [&word](string_view name) noexcept { return word.eq_ignore_ascii_case(name); };
    can_.starttls = can_.starttls || is("STARTTLS");
    can_.eight_bit = can_.eight_bit || is("8BITMIME");
    can_.international = can_.international || is("SMTPUTF8");
    if (is("SIZE")) {
      can_.sizes = true;
      std::uint64_t n = 0;
      for (const char c : rest) {
        if (c < '0' || c > '9' || n > UINT64_MAX / 10U - 1U) {
          n = 0;
          break;
        }
        n = n * 10U + static_cast<std::uint64_t>(static_cast<unsigned char>(c) - '0');
      }
      can_.size = n;
    }
    while (is("AUTH") && !rest.empty()) {
      const std::size_t n = std::min(rest.find(' '), rest.size());
      const string_view way = rest.substr(0, n);
      can_.plain = can_.plain || way.eq_ignore_ascii_case("PLAIN");
      can_.login = can_.login || way.eq_ignore_ascii_case("LOGIN");
      can_.xoauth2 = can_.xoauth2 || way.eq_ignore_ascii_case("XOAUTH2");
      rest = rest.substr(n, rest.size() - n).trim_ascii();
    }
  }

  /** @brief The connection goes on after this. */
  [[nodiscard]] result<void> refuse() noexcept {
    expecting_ = expecting::nothing;
    const bool leaving = code_ == 421;
    const error why = code_ < 400 ? error::protocol_error : code_ < 500 ? error::try_again : error::permission_denied;
    if (leaving || code_ < 400 || stage_ == stage::fresh || stage_ == stage::handshake) {
      (void)broken(why);
    } else {
      stage_ = stage::idle;
    }
    return reloco::unexpected(why);
  }

  /** @brief Goes on after a reply. */
  [[nodiscard]] RELOCO_NOINLINE result<void> act() noexcept {
    const expecting e = expecting_;
    const unsigned kind = code_ / 100;
    switch (e) {
    case expecting::nothing:
      return {};
    case expecting::greeting:
      if (kind != 2) {
        return refuse();
      }
      hello();
      return {};
    case expecting::hello:
      if (kind == 5 && privacy_ == privacy::open) { // a server of the time before EHLO
        begin_line();
        put("HELO ");
        put(own_name_);
        put("\r\n");
        finish_line(expecting::old_hello);
        return {};
      }
      return finish(kind == 2, stage::idle);
    case expecting::old_hello:
    case expecting::login:
      return act_login(kind);
    case expecting::tls:
      return finish(code_ == 220, stage::handshake);
    case expecting::ask_user:
      return code_ == 334 ? secret_or_leave(who_.user, expecting::ask_password) : refuse();
    case expecting::ask_password:
      return code_ == 334 ? secret_or_leave(who_.password, expecting::login) : refuse();
    case expecting::reset:
      if (kind != 2) {
        return refuse();
      }
      dirty_ = false;
      say_from();
      return {};
    case expecting::from:
      if (kind != 2) {
        return refuse();
      }
      say_receiver();
      return {};
    case expecting::receiver:
      return act_receiver(kind);
    case expecting::data:
      if (code_ != 354) {
        return refuse();
      }
      line_start_ = true;
      after_cr_ = false;
      data_ = {};
      return finish(true, stage::data);
    case expecting::delivered:
      dirty_ = false;
      return finish(kind == 2, stage::idle);
    case expecting::goodbye:
      return finish(true, stage::over);
    }
    return {};
  }
  [[nodiscard]] result<void> finish(bool good, stage next) noexcept {
    if (!good) {
      return refuse();
    }
    expecting_ = expecting::nothing;
    stage_ = next;
    return {};
  }
  [[nodiscard]] result<void> act_login(unsigned kind) noexcept {
    if (code_ == 334) { // XOAUTH2 failed: the reason is in this reply, and the refusal comes after an empty line
      if (who_.token.empty()) {
        return refuse();
      }
      say("\r\n", expecting::login);
      return {};
    }
    return finish(kind == 2, stage::idle);
  }
  [[nodiscard]] result<void> secret_or_leave(string_view s, expecting e) noexcept {
    const auto said = say_secret(s, e);
    if (!said) { // the server still waits for it, so the connection is of no use
      (void)broken(said.error());
    }
    return said;
  }
  [[nodiscard]] result<void> act_receiver(unsigned kind) noexcept {
    if (!envelope_.codes.empty()) {
      envelope_.codes[receiver_] = static_cast<std::uint16_t>(code_);
    }
    if (kind == 2) {
      ++accepted_;
    } else if (envelope_.codes.empty() || code_ == 421 ||
               (accepted_ == 0 && receiver_ + 1 == envelope_.receivers.size())) {
      refused_ = receiver_;
      return refuse();
    }
    if (++receiver_ < envelope_.receivers.size()) {
      say_receiver();
    } else {
      say("DATA\r\n", expecting::data);
    }
    return {};
  }

  span<std::byte> memory_; // a command, or a reply
  string_view own_name_;
  privacy privacy_;
  stage stage_{stage::fresh};
  expecting expecting_{expecting::nothing};
  error failure_{error::invalid_state};
  abilities can_{};
  credentials who_{};
  envelope envelope_{};
  span<const std::byte> data_{}; // of the message, not encoded yet
  std::size_t out_{0};           // a command: its size, and how much of it is sent
  std::size_t sent_{0};
  std::size_t kept_{0}; // a reply: the size of its text, and where the bytes are that were not looked at
  std::size_t begin_{0};
  std::size_t end_{0};
  unsigned code_{0};
  std::size_t receiver_{0};
  std::size_t accepted_{0};
  optional<std::size_t> refused_{};
  bool asked_{false}; // the memory holds a reply
  bool international_{false};
  bool dirty_{false};     // a message was begun and not delivered
  bool line_start_{true}; // of the message
  bool after_cr_{false};
};

} // namespace reloco::smtp
