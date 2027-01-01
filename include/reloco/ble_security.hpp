// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ble_security.hpp
 * @brief Bluetooth Low Energy devices that trust each other: pairing, encrypted connections, and devices that are
 * remembered. For `ble_host.hpp`, which has the connections.
 *
 * @code
 * #include <reloco/ble_crypto.hpp>                            // the crypto library's AES and P-256
 * ble::host<1, 247, 3, 8, ble::security<ble::library_crypto>> host(mine, services);
 *
 * struct my_app : ble::secure_application {
 *   bool random(reloco::span<std::byte> out) noexcept { return reloco::posix::fill_random(out).has_value(); }
 *   bool may_pair(ble::link_id) noexcept { return button_is_held; }
 *   reloco::span<const ble::bond> bonds() noexcept { return remembered; }
 *   void paired(ble::link_id, const ble::bond &b) noexcept { to_store = b; }   // instead of one with the same `peer`
 *   void show_number(ble::link_id, std::uint32_t n) noexcept { display(n); }   // 6 digits, to be typed there
 * };
 *
 * {control, 0x2A39, ble::write, {}, ble::protection::authenticated}            // a characteristic that needs it
 * @endcode
 *
 * A phone pairs when it meets a value that needs protection, and asks its user. `host.secure(link)` begins it from this
 * side. Whoever has paired is encrypted at once the next time, with the key from `bonds`.
 *
 * What a connection is then worth depends on what the two devices have (`security_options::io`):
 *
 * - `protection::encrypted`: nobody can listen later. But whoever was between the two while they paired can. That is
 *   all there is if one of them has neither a display nor keys.
 * - `protection::authenticated`: a person compared six digits, or typed those of the other device. Somebody between
 *   the two is found out, but for one chance in a million.
 *
 * Only LE Secure Connections (Bluetooth 4.2) with keys of 16 bytes: the older way of pairing can be listened to, and
 * shorter keys can be guessed. Devices that have nothing else are refused. Each pairing has new keys for the exchange,
 * a public key that is not on the curve or is our own is refused, and after 30 seconds without an answer it is over.
 *
 * - `may_pair` is false unless you say otherwise: let others pair only for a moment after somebody pressed a button.
 * - A device that is remembered can pair again, and so can one that says it is. If `paired` comes with the `peer` of a
 *   bond that was `authenticated`, and the new one is not, do not take it without asking.
 * - Store bonds as you store keys. To forget a device, leave its bond out of `bonds`.
 * - What a device wants to be told (`subscribed`) is not remembered: it has to ask again after it has connected.
 * - Phones change their address every few minutes. A bond knows them by another key, and `is_from` tells.
 * - Not here: pairing by NFC or a code that is scanned, signed writes, and a changing address for this device.
 */

#include "array.hpp"
#include "ble.hpp"
#include "ble_gatt.hpp"
#include "constant_time.hpp"
#include "detail/crypto/cmac_of.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "optional.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::ble {

/** @brief What the device has for its user. */
enum class io_capability : std::uint8_t {
  display = 0,          ///< Can show six digits.
  display_yes_no = 1,   ///< And the user can say yes or no to them.
  keyboard = 2,         ///< The user can type digits.
  none = 3,             ///< Nothing of that.
  keyboard_display = 4, ///< Shows and types.
};
struct security_options {
  io_capability io{io_capability::none};
  bool authenticated{false}; ///< Do not pair at all if the two devices can only have `protection::encrypted`.
  bool remember{true};       ///< Else each connection pairs again.
};

/** @brief Why a connection is not encrypted. Up to 0x0E it is what the protocol says, by either side. */
enum class security_error : std::uint8_t {
  entry_failed = 0x01, ///< The user gave up.
  no_outside_data = 0x02,
  not_good_enough = 0x03,    ///< One side wants more than the two devices can, or than the old way of pairing.
  wrong_confirmation = 0x04, ///< Somebody is between the two, or the digits were typed wrong.
  not_allowed = 0x05,        ///< It does not pair, or not now.
  short_key = 0x06,
  unknown_command = 0x07,
  unspecified = 0x08,
  too_many_attempts = 0x09,
  bad_parameters = 0x0A,
  wrong_check = 0x0B,       ///< The two do not have the same key.
  different_numbers = 0x0C, ///< The user says so.
  timed_out = 0xF0,
  key_missing = 0xF1, ///< One side has forgotten the other. Forget it here, too, and pair again.
  no_random = 0xF2,   ///< `random` failed.
};

/** @brief A device that has paired. Everything in it is secret but `peer`. */
struct bond {
  address peer{};                     ///< The address that it keeps, and not one of those that change.
  array<std::byte, 16> key{};         ///< For the connections.
  array<std::byte, 16> address_key{}; ///< Tells which changing addresses are its; zeros if it has none.
  bool authenticated{false};
};

/** @brief An application of a host with `security`: as `application`, and what is to be known for pairing. */
struct secure_application : application {
  /** @brief Fills @p out with numbers that nobody can guess: those of `posix/entropy.hpp`, or of the chip's generator.
   * Without, there is no pairing. */
  [[nodiscard]] bool random(span<std::byte> /*out*/) noexcept { return false; }
  /** @brief Whether somebody may pair now. */
  [[nodiscard]] bool may_pair(link_id /*link*/) noexcept { return false; }
  /** @brief The devices that are remembered. */
  [[nodiscard]] span<const bond> bonds() noexcept { return {}; }
  /** @brief To be remembered, instead of one with the same `peer`. */
  void paired(link_id /*link*/, const bond & /*b*/) noexcept {}

  void secured(link_id /*link*/, protection /*now*/) noexcept {} ///< It is encrypted now.
  void not_secured(link_id /*link*/, security_error /*why*/) noexcept {}
  void asked_to_secure(link_id /*link*/) noexcept {} ///< A peripheral that is not remembered wants it: `host::secure`.

  void show_number(link_id /*link*/, std::uint32_t /*number*/) noexcept {} ///< Six digits, to be typed on the other.
  void enter_number(link_id /*link*/) noexcept {} ///< The other one shows them: then `host::enter_number`.
  void compare_number(link_id /*link*/, std::uint32_t /*number*/) noexcept {} ///< Both show one: `host::same_number`.
};

namespace detail {

using key128 = array<std::byte, 16>;
/** @brief A kind of address, and the address, as the functions of the specification take it. */
[[nodiscard]] inline array<std::byte, 7> whole(const address &a) noexcept {
  array<std::byte, 7> out{};
  out[0] = a.random ? std::byte{1} : std::byte{0};
  for (std::size_t i = 0; i < 6; ++i) {
    out[i + 1U] = static_cast<std::byte>(a.bytes[i]);
  }
  return out;
}
/** @brief Numbers are written here with the highest byte first, and sent with the lowest first. */
inline void put_reversed(span<std::byte> out, span<const std::byte> in) noexcept {
  for (std::size_t i = 0; i < in.size(); ++i) {
    out[i] = in[in.size() - 1U - i];
  }
}
[[nodiscard]] inline key128 reversed(span<const std::byte> in) noexcept {
  key128 out{};
  put_reversed(out, in.first(16));
  return out;
}
[[nodiscard]] inline bool same(span<const std::byte> a, span<const std::byte> b) noexcept {
  return ct_eq(a, b).declassify();
}

/** @brief The functions of the specification (volume 3, part H, 2.2). They give nothing if the crypto library refuses.
 * @p Crypto is as `library_crypto`. */
template <typename Crypto> struct toolbox {
  using mac = reloco::detail::cmac<typename Crypto::blocks>;
  using tag = optional<key128>;

  [[nodiscard]] static tag given(result<key128> r) noexcept { return r ? tag(*r) : tag(nullopt); }
  /** @brief f4: promises the nonce @p x, and nobody can find another one that fits. */
  [[nodiscard]] static tag confirm(span<const std::byte> u, span<const std::byte> v, const key128 &x,
                                   std::byte z) noexcept {
    mac m(x.as_span());
    const array<std::byte, 1> last{{z}};
    return given(m.update(u).update(v).update(last).finish());
  }
  /** @brief What `keys` gives. */
  struct key_pair {
    key128 check{};
    key128 connection{};
  };
  /** @brief f5: two keys from what the exchange gave, for this pairing only. */
  [[nodiscard]] static optional<key_pair> keys(span<const std::byte> shared, const key128 &n1, const key128 &n2,
                                               const address &a1, const address &a2) noexcept {
    constexpr array<std::uint8_t, 16> salt{0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38,
                                           0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE};
    key128 salted{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
      salted[i] = static_cast<std::byte>(salt[i]);
    }
    mac first(salted.as_span());
    tag t = given(first.update(shared).finish());
    key_pair out;
    bool good = t.has_value();
    for (unsigned i = 0; i < 2U && good; ++i) {
      mac m(t->as_span());
      const array<std::byte, 5> head{
          {static_cast<std::byte>(i), std::byte{'b'}, std::byte{'t'}, std::byte{'l'}, std::byte{'e'}}};
      const array<std::byte, 2> bits{{std::byte{1}, std::byte{0}}}; // 256
      const auto one = whole(a1);
      const auto two = whole(a2);
      const tag k = given(m.update(head).update(n1).update(n2).update(one).update(two).update(bits).finish());
      good = k.has_value();
      (i == 0 ? out.check : out.connection) = k.value_or(key128{});
    }
    if (t) {
      secure_wipe(*t);
    }
    return good ? optional<key_pair>(out) : nullopt;
  }
  /** @brief f6: shows that one has the key. */
  [[nodiscard]] static tag check(const key128 &key, const key128 &n1, const key128 &n2, const key128 &r,
                                 const array<std::byte, 3> &io, const address &a1, const address &a2) noexcept {
    mac m(key.as_span());
    const auto one = whole(a1);
    const auto two = whole(a2);
    return given(m.update(n1).update(n2).update(r).update(io).update(one).update(two).finish());
  }
  /** @brief g2: the six digits that both sides show. */
  [[nodiscard]] static optional<std::uint32_t> number(span<const std::byte> u, span<const std::byte> v, const key128 &x,
                                                      const key128 &y) noexcept {
    mac m(x.as_span());
    const tag t = given(m.update(u).update(v).update(y).finish());
    if (!t) {
      return nullopt;
    }
    std::uint32_t n = 0;
    for (std::size_t i = 12; i < 16; ++i) {
      n = n << 8U | std::to_integer<std::uint32_t>((*t)[i]);
    }
    return n % 1'000'000U;
  }
  /** @brief ah: whether a changing address was made with @p key, which has its lowest byte first. */
  [[nodiscard]] static bool made_with(const key128 &key, const address &a) noexcept {
    if (!a.random || a.bytes[0] >> 6U != 1U || key == key128{}) {
      return false;
    }
    typename Crypto::blocks blocks{};
    key128 block{};
    for (std::size_t i = 0; i < 3; ++i) {
      block[13U + i] = static_cast<std::byte>(a.bytes[i]);
    }
    const key128 k = reversed(key);
    return blocks.begin(k.as_span()) && blocks.encrypt(block.as_span()) && block[13] == std::byte{a.bytes[3]} &&
           block[14] == std::byte{a.bytes[4]} && block[15] == std::byte{a.bytes[5]};
  }
};

} // namespace detail

/** @brief Whether @p a is an address of the device that @p b remembers. @p Crypto is that of the host. */
template <typename Crypto> [[nodiscard]] bool is_from(const bond &b, const address &a) noexcept {
  return b.peer == a || detail::toolbox<Crypto>::made_with(b.address_key, a);
}

namespace detail {

/** @brief How the two make sure that nobody is between them. */
enum class pairing_method : std::uint8_t { nothing, compare, show, enter };

[[nodiscard]] constexpr pairing_method method_of(io_capability me, io_capability they) noexcept {
  constexpr auto compares = [](io_capability c) noexcept {
    return c == io_capability::display_yes_no || c == io_capability::keyboard_display;
  };
  constexpr auto types = [](io_capability c) noexcept {
    return c == io_capability::keyboard || c == io_capability::keyboard_display;
  };
  if (me == io_capability::none || they == io_capability::none) {
    return pairing_method::nothing;
  }
  if (compares(me) && compares(they)) {
    return pairing_method::compare;
  }
  if (me == io_capability::keyboard) {
    return pairing_method::enter; // if the other one is a keyboard, too, both type the same
  }
  if (types(they)) {
    return they == io_capability::keyboard || !types(me) ? pairing_method::show : pairing_method::enter;
  }
  return types(me) ? pairing_method::enter : pairing_method::nothing;
}

/** @brief One side of a pairing (LE Secure Connections). Messages go in with `received` and come out of `next`.
 *
 * Both sides send a public key, and get the same secret. Then each promises a random number (`confirm`) before it knows
 * that of the other, so that nobody in between can choose numbers that go well together; that is done once if the user
 * compares digits that depend on all of it, and for each of the 20 bits of digits that are typed. In the end each shows
 * that it has the same key (`check`), and the connection is encrypted with it. */
template <typename Crypto> class pairing {
  using tools = toolbox<Crypto>;
  enum message : std::uint8_t {
    request = 0x01,
    response = 0x02,
    confirm = 0x03,
    random = 0x04,
    failed = 0x05,
    identity = 0x08,
    identity_address = 0x09,
    security_request = 0x0B,
    public_key = 0x0C,
    check = 0x0D,
    keypress = 0x0E,
  };
  static constexpr unsigned rounds = 20; // the bits of six digits
  static constexpr std::uint8_t identity_key = 2;
  static constexpr unsigned remembers = 0x01;
  static constexpr unsigned wants_person = 0x04;
  static constexpr unsigned secure_connections = 0x08;
  static constexpr duration patience = duration::from_secs(30);

public:
  static constexpr std::size_t longest = 65;

  /** @brief For a new connection. */
  void begin(bool central, const address &me, const address &peer, const security_options &o) noexcept {
    wipe();
    central_ = central;
    me_ = me;
    peer_ = peer;
    options_ = o;
    dead_ = false;
    count_ = 0;
    asked_ = false;
    until_ = nullopt;
  }

  [[nodiscard]] bool is_busy() const noexcept { return expects_.has_value() || encrypts_; }
  /** @brief The key that the connection is to be encrypted with, once, for the central; for the other, when asked. */
  [[nodiscard]] bool take_encrypt() noexcept { return std::exchange(start_, false); }
  [[nodiscard]] bool has_key() const noexcept { return encrypts_; }
  /** @brief With its lowest byte first. */
  [[nodiscard]] key128 key() const noexcept { return reversed(s_.keys.connection); }
  [[nodiscard]] bool is_authenticated() const noexcept { return method_ != pairing_method::nothing; }
  /** @brief Whether the other side asked for an encrypted connection. */
  [[nodiscard]] bool take_asked() noexcept { return std::exchange(asked_, false); }
  /** @brief When `tick` has to be called. */
  [[nodiscard]] optional<instant> until() const noexcept { return is_busy() ? until_ : nullopt; }

  /** @brief The central begins to pair; the other one asks for it, or for the key that both have. */
  void start() noexcept {
    if (dead_ || is_busy() || count_ != 0) {
      return;
    }
    if (central_) {
      expects_ = response;
      moved_ = true;
      send(request);
    } else {
      send(security_request);
    }
  }
  [[nodiscard]] result<void> same_number(bool same) noexcept {
    if (!waits_for_user_ || method_ != pairing_method::compare) {
      return reloco::unexpected(error::invalid_state);
    }
    waits_for_user_ = false;
    if (!same) {
      wrong_ = security_error::different_numbers;
    } else if (central_ || early_) {
      send_check();
    }
    return {};
  }
  /** @brief What the user typed; nothing: they gave up. */
  template <typename App> void typed(link_id link, optional<std::uint32_t> number, App &app) noexcept {
    if (!waits_for_user_ || method_ != pairing_method::enter) {
      return;
    }
    waits_for_user_ = false;
    if (!number) {
      fail(link, security_error::entry_failed, app);
      return;
    }
    number_ = *number;
    if (central_ || early_) {
      early_ = false;
      send_confirm(link, app);
    }
  }
  [[nodiscard]] bool waits_for_number() const noexcept { return waits_for_user_ && method_ == pairing_method::enter; }

  /** @brief What happens without a message: call it before `next`. */
  template <typename App> void tick(link_id link, instant now, App &app) noexcept {
    if (wrong_) {
      fail(link, *wrong_, app);
    }
    if (!is_busy()) {
      return;
    }
    if (std::exchange(moved_, false)) {
      until_ = now + patience;
    } else if (until_ && now >= *until_) {
      dead_ = true; // nothing more on this connection
      stop(link, security_error::timed_out, app);
    }
  }
  template <typename App> void received(link_id link, span<const std::byte> in, App &app) noexcept {
    if (in.empty() || dead_) {
      return;
    }
    const auto code = std::to_integer<std::uint8_t>(in[0]);
    if (code == failed) {
      if (is_busy()) {
        stop(link, in.size() == 2U ? static_cast<security_error>(in[1]) : security_error::unspecified, app);
      }
      return;
    }
    if (code == keypress) {
      return; // the other user types
    }
    if (code == security_request) {
      asked_ = asked_ || (central_ && !is_busy());
      return;
    }
    if (code == request && !is_busy() && !central_) {
      moved_ = true;
      requested(link, in, app);
      return;
    }
    if (!is_busy()) { // what is late after a failure, or not for this side
      if (count_ == 0) {
        why_ = security_error::unknown_command;
        send(failed);
      }
      return;
    }
    // Each message is an answer to all that was sent before.
    if (!expects_ || code != *expects_ || count_ != 0 || in.size() != size_of(code)) {
      fail(link, in.size() != size_of(code) ? security_error::bad_parameters : security_error::unspecified, app);
      return;
    }
    moved_ = true;
    const auto body = in.subspan(1);
    switch (*expects_) {
    case response:
      responded(link, in, app);
      break;
    case public_key:
      key_came(link, body, app);
      break;
    case confirm:
      confirm_came(link, body, app);
      break;
    case random:
      random_came(link, body, app);
      break;
    case check:
      check_came(link, body, app);
      break;
    case identity:
      reversed_copy(s_.address_key, body);
      expects_ = identity_address;
      break;
    case identity_address:
      address_came(link, body, app);
      break;
    default:
      break; // nothing else is ever expected
    }
  }
  /** @brief The connection is encrypted with the key of this pairing. */
  template <typename App> void encrypted(link_id link, App &app) noexcept {
    encrypts_ = false;
    moved_ = true;
    if (wants_identity_) {
      expects_ = identity;
    } else {
      finish(link, app);
    }
  }
  /** @brief It could not be encrypted. */
  template <typename App> void not_encrypted(link_id link, security_error why, App &app) noexcept {
    stop(link, why, app);
  }

  /** @brief The next message, for which @p out has `longest` bytes; 0: there is none. */
  [[nodiscard]] std::size_t next(span<std::byte> out) noexcept {
    if (count_ == 0) {
      return 0;
    }
    const std::uint8_t code = queue_[0];
    queue_[0] = queue_[1];
    --count_;
    out[0] = static_cast<std::byte>(code);
    const auto body = out.subspan(1);
    switch (code) {
    case request:
    case response: {
      const auto io = mine();
      body[0] = io[2];
      body[1] = io[1];
      body[2] = io[0];
      body[3] = std::byte{16};
      body[4] = static_cast<std::byte>(!central_ && wants_identity_ ? identity_key : 0U);
      body[5] = static_cast<std::byte>(central_ && options_.remember ? identity_key : 0U);
      break;
    }
    case public_key:
      put_reversed(body.first(32), s_.my_key.as_span().first(32));
      put_reversed(body.subspan(32, 32), s_.my_key.as_span().subspan(32));
      break;
    case confirm:
    case check:
      put_reversed(body.first(16), s_.promise);
      break;
    case random:
      put_reversed(body.first(16), s_.my_nonce);
      break;
    case security_request:
      body[0] = static_cast<std::byte>(my_way());
      break;
    default:
      body[0] = static_cast<std::byte>(why_);
      break;
    }
    return size_of(code);
  }

private:
  using x_and_y = array<std::byte, 64>;
  /** @brief What is wiped afterwards. Numbers have their highest byte first. */
  struct secrets {
    array<std::byte, 32> secret{};
    x_and_y my_key{};
    x_and_y their_key{};
    array<std::byte, 32> shared{};
    key128 my_nonce{};
    key128 their_nonce{};
    key128 promise{};       // what is sent next of `confirm` and `check`
    key128 their_promise{}; // a `confirm`
    typename tools::key_pair keys{};
    key128 address_key{}; // with the lowest byte first
  };

  [[nodiscard]] static constexpr std::size_t size_of(std::uint8_t code) noexcept {
    switch (code) {
    case request:
    case response:
      return 7;
    case confirm:
    case random:
    case check:
    case identity:
      return 17;
    case identity_address:
      return 8;
    case public_key:
      return longest;
    default:
      return 2;
    }
  }
  static void reversed_copy(key128 &out, span<const std::byte> in) noexcept { out.as_span().copy_from(in.first(16)); }
  void send(message m) noexcept {
    queue_[count_ == 0 ? 0 : 1] = m;
    count_ = count_ == 0 ? 1 : 2;
  }
  void wipe() noexcept {
    secure_wipe(s_.secret);
    secure_wipe(s_.shared);
    secure_wipe(s_.my_nonce);
    secure_wipe(s_.keys.check);
    secure_wipe(s_.keys.connection);
    secure_wipe(s_.address_key);
    s_ = secrets{};
    number_ = 0;
    round_ = 0;
    expects_ = nullopt;
    encrypts_ = start_ = waits_for_user_ = early_ = wants_identity_ = remembered_ = false;
    wrong_ = nullopt;
  }
  template <typename App> void stop(link_id link, security_error why, App &app) noexcept {
    wipe();
    count_ = 0;
    app.not_secured(link, why);
  }
  template <typename App> void fail(link_id link, security_error why, App &app) noexcept {
    stop(link, why, app);
    why_ = static_cast<unsigned>(why) <= 0x0EU ? why : security_error::unspecified;
    send(failed);
  }

  /** @brief What was said about this side: how to pair, outside data, and what it has; as `check` takes it. */
  [[nodiscard]] array<std::byte, 3> mine() const noexcept {
    return {{static_cast<std::byte>(my_way()), std::byte{0}, static_cast<std::byte>(options_.io)}};
  }
  [[nodiscard]] unsigned my_way() const noexcept {
    return secure_connections | (options_.remember ? remembers : 0U) |
           (options_.authenticated || options_.io != io_capability::none ? wants_person : 0U);
  }
  /** @brief Notes what the other side has, in a request or a response, and begins; nothing: it is good. */
  template <typename App>
  [[nodiscard]] optional<security_error> begin_with(span<const std::byte> in, App &app) noexcept {
    theirs_ = {{in[3], in[2], in[1]}};
    const auto how = std::to_integer<unsigned>(in[3]);
    const auto size = std::to_integer<unsigned>(in[4]);
    const auto io = std::to_integer<unsigned>(in[1]);
    if (io > 4U || std::to_integer<unsigned>(in[2]) > 1U || size < 7U || size > 16U) {
      return security_error::bad_parameters;
    }
    if (in[2] != std::byte{0}) {
      return security_error::no_outside_data;
    }
    if (size != 16U) {
      return security_error::short_key;
    }
    const bool person = ((how | my_way()) & wants_person) != 0;
    method_ = person ? method_of(options_.io, static_cast<io_capability>(io)) : pairing_method::nothing;
    if ((how & secure_connections) == 0 || (options_.authenticated && method_ == pairing_method::nothing)) {
      return security_error::not_good_enough;
    }
    remembered_ = options_.remember && (how & remembers) != 0;
    wants_identity_ = remembered_ && (std::to_integer<unsigned>(in[central_ ? 6 : 5]) & identity_key) != 0;
    if (!app.random(s_.secret.as_span()) || !Crypto::public_key(s_.secret.as_span(), s_.my_key.as_span())) {
      return security_error::no_random;
    }
    return nullopt;
  }
  template <typename App> void requested(link_id link, span<const std::byte> in, App &app) noexcept {
    if (in.size() != size_of(request)) {
      fail(link, security_error::bad_parameters, app);
      return;
    }
    if (!app.may_pair(link)) {
      fail(link, security_error::not_allowed, app);
      return;
    }
    wipe();
    if (const auto why = begin_with(in, app)) {
      fail(link, *why, app);
      return;
    }
    count_ = 0; // a request for security is answered by this
    expects_ = public_key;
    send(response);
  }
  template <typename App> void responded(link_id link, span<const std::byte> in, App &app) noexcept {
    if (const auto why = begin_with(in, app)) {
      fail(link, *why, app);
      return;
    }
    expects_ = public_key;
    send(public_key);
  }
  template <typename App> void key_came(link_id link, span<const std::byte> in, App &app) noexcept {
    put_reversed(s_.their_key.as_span().first(32), in.first(32));
    put_reversed(s_.their_key.as_span().subspan(32), in.subspan(32, 32));
    // One's own key back would make all that follows look right to this side.
    if (same(s_.their_key.as_span().first(32), s_.my_key.as_span().first(32)) ||
        !Crypto::agree(s_.secret.as_span(), s_.their_key.as_span(), s_.shared.as_span())) {
      fail(link, security_error::wrong_check, app);
      return;
    }
    secure_wipe(s_.secret);
    if (!central_) {
      send(public_key);
    }
    expects_ = confirm;
    if (method_ == pairing_method::enter) {
      waits_for_user_ = true;
      app.enter_number(link);
      return;
    }
    if (method_ == pairing_method::show) {
      array<std::byte, 8> some{};
      if (!app.random(some.as_span())) {
        fail(link, security_error::no_random, app);
        return;
      }
      std::uint64_t v = 0;
      for (const std::byte b : some) {
        v = v << 8U | std::to_integer<std::uint64_t>(b);
      }
      number_ = static_cast<std::uint32_t>(v % 1'000'000U);
      app.show_number(link, number_);
      if (central_) {
        send_confirm(link, app);
      }
      return;
    }
    if (central_) {
      (void)new_nonce(link, app);
    } else {
      send_confirm(link, app); // the one who answers promises first
      if (expects_) {
        expects_ = random;
      }
    }
  }
  [[nodiscard]] bool has_digits() const noexcept {
    return method_ == pairing_method::show || method_ == pairing_method::enter;
  }
  /** @brief What a promise is about besides the nonce: a bit of the digits. */
  [[nodiscard]] std::byte bit() const noexcept {
    return has_digits() ? static_cast<std::byte>(0x80U | (number_ >> round_ & 1U)) : std::byte{0};
  }
  template <typename App> [[nodiscard]] bool new_nonce(link_id link, App &app) noexcept {
    if (!app.random(s_.my_nonce.as_span())) {
      fail(link, security_error::no_random, app);
      return false;
    }
    return true;
  }
  template <typename App> void send_confirm(link_id link, App &app) noexcept {
    if (!new_nonce(link, app)) {
      return;
    }
    const auto made =
        tools::confirm(s_.my_key.as_span().first(32), s_.their_key.as_span().first(32), s_.my_nonce, bit());
    if (!made) {
      fail(link, security_error::unspecified, app);
      return;
    }
    s_.promise = *made;
    send(confirm);
    if (has_digits() && !central_) {
      expects_ = random;
    }
  }
  template <typename App> void confirm_came(link_id link, span<const std::byte> in, App &app) noexcept {
    if (early_ || (central_ && waits_for_user_)) { // it has to wait for ours
      fail(link, security_error::unspecified, app);
      return;
    }
    put_reversed(s_.their_promise, in);
    if (central_) {
      expects_ = random;
      send(random);
    } else if (waits_for_user_) {
      early_ = true;
    } else {
      send_confirm(link, app);
    }
  }
  template <typename App> void random_came(link_id link, span<const std::byte> in, App &app) noexcept {
    put_reversed(s_.their_nonce, in);
    if (central_ || has_digits()) {
      const auto made =
          tools::confirm(s_.their_key.as_span().first(32), s_.my_key.as_span().first(32), s_.their_nonce, bit());
      if (!made || !same(*made, s_.their_promise)) {
        fail(link, security_error::wrong_confirmation, app);
        return;
      }
    }
    if (!central_) {
      send(random);
    }
    if (has_digits() && ++round_ < rounds) {
      expects_ = confirm;
      if (central_) {
        send_confirm(link, app);
      }
      return;
    }
    agreed(link, app);
  }
  /** @brief Both nonces are known, and with them the keys. */
  template <typename App> void agreed(link_id link, App &app) noexcept {
    const auto &n1 = central_ ? s_.my_nonce : s_.their_nonce;
    const auto &n2 = central_ ? s_.their_nonce : s_.my_nonce;
    const auto made = tools::keys(s_.shared, n1, n2, central_ ? me_ : peer_, central_ ? peer_ : me_);
    secure_wipe(s_.shared);
    if (!made) {
      fail(link, security_error::unspecified, app);
      return;
    }
    s_.keys = *made;
    expects_ = check;
    if (method_ == pairing_method::compare) {
      const auto &k1 = central_ ? s_.my_key : s_.their_key;
      const auto &k2 = central_ ? s_.their_key : s_.my_key;
      const auto digits = tools::number(k1.as_span().first(32), k2.as_span().first(32), n1, n2);
      if (!digits) {
        fail(link, security_error::unspecified, app);
        return;
      }
      waits_for_user_ = true;
      app.compare_number(link, *digits);
    } else if (central_) {
      send_check();
    }
  }
  /** @brief The digits that were typed, as `check` takes them. */
  [[nodiscard]] key128 digits() const noexcept {
    key128 r{};
    if (has_digits()) {
      for (std::size_t i = 0; i < 4; ++i) {
        r[15U - i] = static_cast<std::byte>(number_ >> (8U * i) & 0xFFU);
      }
    }
    return r;
  }
  void send_check() noexcept {
    const auto made = tools::check(s_.keys.check, s_.my_nonce, s_.their_nonce, digits(), mine(), me_, peer_);
    if (!made) {
      wrong_ = security_error::unspecified;
      return;
    }
    s_.promise = *made;
    send(check);
    if (!central_) { // the other one has shown already that it has the key
      expects_ = nullopt;
      encrypts_ = true;
    }
  }
  template <typename App> void check_came(link_id link, span<const std::byte> in, App &app) noexcept {
    if (early_ || (central_ && waits_for_user_)) {
      fail(link, security_error::unspecified, app);
      return;
    }
    const auto made = tools::check(s_.keys.check, s_.their_nonce, s_.my_nonce, digits(), theirs_, peer_, me_);
    key128 came{};
    put_reversed(came, in);
    if (!made || !same(*made, came)) {
      fail(link, security_error::wrong_check, app);
      return;
    }
    if (central_) {
      expects_ = nullopt;
      encrypts_ = start_ = true;
    } else if (waits_for_user_) {
      early_ = true;
    } else {
      send_check();
    }
  }
  template <typename App> void address_came(link_id link, span<const std::byte> in, App &app) noexcept {
    const auto kind = std::to_integer<unsigned>(in[0]);
    const address a = address::from(in.subspan(1, 6), kind == 1U);
    if (kind > 1U || (a.random && a.bytes[0] >> 6U != 3U)) { // one that it keeps
      fail(link, security_error::bad_parameters, app);
      return;
    }
    // Without a key for changing addresses it comes back with the one that it has now, if that is one that it keeps.
    if (s_.address_key != key128{} || (peer_.random && peer_.bytes[0] >> 6U != 3U)) {
      peer_ = a;
    }
    finish(link, app);
  }
  template <typename App> void finish(link_id link, App &app) noexcept {
    bond b;
    b.peer = peer_;
    b.key = key();
    b.address_key = s_.address_key;
    b.authenticated = is_authenticated();
    const bool told = remembered_;
    wipe();
    if (told) {
      app.paired(link, b);
    }
    secure_wipe(b.key);
    secure_wipe(b.address_key);
  }

  secrets s_{};
  security_options options_{};
  address me_{};
  address peer_{};
  array<std::byte, 3> theirs_{};
  optional<instant> until_{};
  optional<security_error> wrong_{}; // found while there was nobody to tell
  security_error why_{security_error::unspecified};
  pairing_method method_{pairing_method::nothing};
  array<std::uint8_t, 2> queue_{}; // messages to be sent
  std::uint8_t count_{0};
  optional<message> expects_{}; // what has to come next
  std::uint32_t number_{0};
  unsigned round_{0};
  bool central_{false};
  bool encrypts_{false}; // both have the key, and the connection is to be encrypted with it
  bool start_{false};
  bool waits_for_user_{false};
  bool early_{false}; // the other side has gone on while this one waits for its user
  bool wants_identity_{false};
  bool remembered_{false};
  bool asked_{false};
  bool moved_{false};
  bool dead_{false};
};

/** @brief What a host has for a connection that can be encrypted. */
template <typename Crypto> struct security_link {
  enum class step : std::uint8_t { nothing, encrypt, give_key, refuse_key };
  pairing<Crypto> pair{};
  step next{step::nothing}; // for the controller
  key128 key{};
  bool key_is_authenticated{false};
  bool key_is_new{false}; // it is that of `pair`
  bool wanted{false};     // the program wants it
  optional<optional<std::uint32_t>> typed{};
  array<std::byte, 4U + pairing<Crypto>::longest> bytes{}; // the message that is being sent, with its head
  std::size_t size{0};

  /** @brief Takes the key of a device that is remembered; false if it is not. */
  [[nodiscard]] bool find(const address &peer, span<const bond> bonds) noexcept {
    for (const bond &b : bonds) {
      if (is_from<Crypto>(b, peer)) {
        key = b.key;
        key_is_authenticated = b.authenticated;
        key_is_new = false;
        return true;
      }
    }
    return false;
  }
  void take_new_key() noexcept {
    key = pair.key();
    key_is_authenticated = pair.is_authenticated();
    key_is_new = true;
  }
};

} // namespace detail

/** @brief For `host`: pairing is refused, and nothing is encrypted. */
struct no_security {
  static constexpr bool on = false;
  struct link {};
};
/** @brief For `host`: with pairing and encryption, by the AES and the P-256 of @p Crypto: `library_crypto` of
 * `ble_crypto.hpp`, or your own, such as that of the chip. */
template <typename Crypto> struct security {
  static constexpr bool on = true;
  using crypto = Crypto;
  using link = detail::security_link<Crypto>;
};

} // namespace reloco::ble
