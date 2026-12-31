// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file snmp.hpp
 * @brief Lets a network management system watch a device, and set it: an SNMP agent (versions 1, 2c and 3), and its
 * notifications (traps). No I/O, and no allocation.
 *
 * @code
 * struct my_mib {                                          // the names in order, and what each one is now
 *   bool next(snmp::oid &name) const noexcept { return snmp::next_of(names, name); }
 *   snmp::value get(const snmp::oid &name) const noexcept {
 *     return name == names[0]   ? snmp::value::text("a pump")
 *            : name == names[1] ? snmp::value::gauge(pressure)
 *                               : snmp::value::missing();
 *   }
 * };
 * snmp::options o;
 * o.engine_id = my_engine;                                 // for version 3; see engine_id_from_mac
 * o.boots = boots;                                         // counted in flash
 * o.users = my_users;
 * snmp::agent agent(o);
 *
 * // A datagram came at port 161; send the answer back, if there is one:
 * const std::size_t n = agent.handle(datagram, room, mib, uptime);
 * auto trap = agent.write_trap(room, my_users[0], what, with, uptime);       // to port 162 of the manager
 * @endcode
 *
 * - `next` sets its argument to the first name after it, or returns false. A table is one name for each cell, column by
 *   column. A MIB that can be changed also has `set(name, value, commit)`: first all values of a request are tried with
 *   `commit` false, and then, if none was refused, they are set.
 * - Versions 1 and 2c send the community, which is their password, in clear text, and are off until
 *   `options::read_community` is set. Version 3 has users. Theirs is HMAC-SHA-256 (`usmHMAC192SHA256AuthProtocol`), by
 *   the crypto library that `digest.hpp` uses; without one, reloco's own code, which is not for security, does it.
 * - Version 3 encrypts with AES-128 in CFB mode if `options::cipher` does that, by a call of your crypto library.
 * - `boots` has to be larger after every start, or old messages would be taken again.
 * - A small question can have a large answer: let nobody outside of the network reach port 161.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "digest.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "function_ref.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco::snmp {

inline constexpr std::uint16_t port = 161;
inline constexpr std::uint16_t trap_port = 162;
inline constexpr std::size_t max_oid = 40; ///< Numbers of the longest name.

/** @brief The name of a variable, or of anything else: 1.3.6.1.2.1.1.1.0, for one. */
class oid {
public:
  constexpr oid() noexcept = default;
  /** @brief From its numbers. */
  template <typename... Ints> [[nodiscard]] static constexpr oid of(Ints... numbers) noexcept {
    static_assert(sizeof...(Ints) <= max_oid, "oid: too long");
    oid o;
    (o.add(static_cast<std::uint32_t>(numbers)), ...);
    return o;
  }
  /** @brief From "1.3.6.1". `invalid_argument` if it is none. */
  [[nodiscard]] static result<oid> parse(string_view text) noexcept {
    oid o;
    std::uint64_t number = 0;
    bool digits = false;
    for (const char c : text) {
      if (c == '.' && digits) {
        if (!o.add(static_cast<std::uint32_t>(number))) {
          return reloco::unexpected(error::invalid_argument);
        }
        number = 0;
        digits = false;
        continue;
      }
      number = number * 10U + static_cast<unsigned char>(c) - '0';
      if (c < '0' || c > '9' || number > 0xFFFFFFFFU) {
        return reloco::unexpected(error::invalid_argument);
      }
      digits = true;
    }
    if (!digits || !o.add(static_cast<std::uint32_t>(number))) {
      return reloco::unexpected(error::invalid_argument);
    }
    return o;
  }

  /** @brief Adds a number to its end; false if it is full. */
  constexpr bool add(std::uint32_t number) noexcept {
    if (size_ == max_oid) {
      return false;
    }
    numbers_[size_] = number;
    ++size_;
    return true;
  }
  /** @brief This name with @p number at its end, such as the index in a table. */
  [[nodiscard]] constexpr oid operator/(std::uint32_t number) const noexcept {
    oid o = *this;
    (void)o.add(number);
    return o;
  }
  [[nodiscard]] constexpr span<const std::uint32_t> numbers() const noexcept RELOCO_LIFETIMEBOUND {
    return numbers_.as_span().first(size_);
  }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
  [[nodiscard]] constexpr bool starts_with(const oid &o) const noexcept {
    std::size_t same = 0;
    while (same < size_ && same < o.size_ && numbers_[same] == o.numbers_[same]) {
      ++same;
    }
    return same == o.size_;
  }
  friend constexpr bool operator==(const oid &a, const oid &b) noexcept {
    return a.size_ == b.size_ && a.starts_with(b);
  }
  friend constexpr bool operator!=(const oid &a, const oid &b) noexcept { return !(a == b); }
  friend constexpr bool operator<(const oid &a, const oid &b) noexcept {
    const std::size_t both = a.size_ < b.size_ ? a.size_ : b.size_;
    for (std::size_t i = 0; i < both; ++i) {
      if (a.numbers_[i] != b.numbers_[i]) {
        return a.numbers_[i] < b.numbers_[i];
      }
    }
    return a.size_ < b.size_;
  }

private:
  array<std::uint32_t, max_oid> numbers_{};
  std::size_t size_{0};
};

/** @brief For `next` of a MIB whose names are all in @p sorted. */
[[nodiscard]] constexpr bool next_of(span<const oid> sorted, oid &name) noexcept {
  std::size_t low = 0;
  std::size_t high = sorted.size();
  while (low < high) { // the first one after `name`
    const std::size_t middle = low + (high - low) / 2U;
    if (name < sorted[middle]) {
      high = middle;
    } else {
      low = middle + 1U;
    }
  }
  if (low >= sorted.size()) {
    return false;
  }
  name = sorted[low];
  return true;
}

enum class type : std::uint8_t {
  integer = 0x02, ///< 32 bits, with a sign.
  octets = 0x04,
  null = 0x05,
  object = 0x06,
  address = 0x40, ///< Of IPv4.
  counter = 0x41,
  gauge = 0x42,
  ticks = 0x43, ///< Of 10 ms.
  opaque = 0x44,
  counter64 = 0x46, ///< Not in version 1.
  no_object = 0x80,
  no_instance = 0x81,
  end_of_view = 0x82,
};

/** @brief What a variable is. Its bytes are somewhere else. */
struct RELOCO_POINTER value {
  snmp::type type{snmp::type::null};
  std::int64_t number{0};           ///< Of the numbers; also of `counter64`, as bits.
  span<const std::byte> bytes{};    ///< Of `octets`, `address` and `opaque`; of a received `object`, in BER.
  span<const std::uint32_t> name{}; ///< Of an `object` to send.

  [[nodiscard]] static constexpr value integer(std::int32_t v) noexcept { return {snmp::type::integer, v, {}, {}}; }
  [[nodiscard]] static constexpr value counter(std::uint32_t v) noexcept { return {snmp::type::counter, v, {}, {}}; }
  [[nodiscard]] static constexpr value gauge(std::uint32_t v) noexcept { return {snmp::type::gauge, v, {}, {}}; }
  [[nodiscard]] static constexpr value counter64(std::uint64_t v) noexcept {
    return {snmp::type::counter64, static_cast<std::int64_t>(v), {}, {}};
  }
  [[nodiscard]] static constexpr value ticks(duration d) noexcept {
    return {snmp::type::ticks, static_cast<std::int64_t>(d.as_millis() / 10U & 0xFFFFFFFFU), {}, {}};
  }
  [[nodiscard]] static value text(string_view s RELOCO_LIFETIMEBOUND) noexcept {
    return {snmp::type::octets, 0, s.as_bytes(), {}};
  }
  [[nodiscard]] static constexpr value octets(span<const std::byte> s RELOCO_LIFETIMEBOUND) noexcept {
    return {snmp::type::octets, 0, s, {}};
  }
  /** @brief An IPv4 address, highest byte first. */
  [[nodiscard]] static constexpr value address(span<const std::byte> s RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_ASSERT(s.size() == 4, "snmp: not an IPv4 address");
    return {snmp::type::address, 0, s, {}};
  }
  [[nodiscard]] static constexpr value object(const oid &o RELOCO_LIFETIMEBOUND) noexcept {
    return {snmp::type::object, 0, {}, o.numbers()};
  }
  /** @brief There is no such variable. */
  [[nodiscard]] static constexpr value missing() noexcept { return {snmp::type::no_object, 0, {}, {}}; }
};
struct RELOCO_POINTER binding {
  oid name{};
  snmp::value value{};
};

/** @brief Why a request failed; `set` of a MIB returns one. */
enum class status : std::uint8_t {
  good = 0,
  too_big = 1,
  no_such_name = 2, ///< Version 1 only, as the next two: `agent` translates.
  bad_value = 3,
  read_only = 4,
  failed = 5,
  no_access = 6,
  wrong_type = 7,
  wrong_length = 8,
  wrong_value = 10,
  no_creation = 11,
  inconsistent_value = 12,
  resource_unavailable = 13,
  commit_failed = 14,
  not_writable = 17,
};

namespace detail {

/** @brief One value in BER, which has more than one way to write a length, unlike DER (`der.hpp`). */
struct RELOCO_POINTER element {
  std::uint8_t tag{0};
  span<const std::byte> content{};
};
class RELOCO_POINTER reader {
public:
  constexpr reader() noexcept = default;
  explicit constexpr reader(span<const std::byte> in RELOCO_LIFETIMEBOUND) noexcept : rest_(in) {}

  [[nodiscard]] constexpr bool at_end() const noexcept { return rest_.empty(); }
  [[nodiscard]] constexpr std::size_t left() const noexcept { return rest_.size(); }
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<element> next() noexcept {
    if (rest_.size() < 2) {
      return nullopt;
    }
    std::size_t size = std::to_integer<std::size_t>(rest_[1]);
    span<const std::byte> after = rest_.subspan(2);
    if (size >= 0x80) {
      const std::size_t n = size & 0x7FU;
      if (n == 0 || n > 4 || after.size() < n) {
        return nullopt;
      }
      size = 0;
      for (const std::byte b : after.first(n)) {
        size = (size & 0xFFFFFFU) << 8U | std::to_integer<std::size_t>(b);
      }
      after = after.subspan(n);
    }
    if (size > after.size()) {
      return nullopt;
    }
    const element e{std::to_integer<std::uint8_t>(rest_[0]), after.first(size)};
    rest_ = after.subspan(size);
    return e;
  }
  [[nodiscard]] RELOCO_LT_RETURN(input) optional<span<const std::byte>> next(std::uint8_t tag) noexcept {
    const auto e = next();
    if (!e.has_value() || e->tag != tag) {
      return nullopt;
    }
    return e->content;
  }
  [[nodiscard]] optional<std::int64_t> integer() noexcept {
    const auto c = next(0x02);
    return c.has_value() ? number(*c, true) : optional<std::int64_t>();
  }

  /** @brief Up to 64 bits; those without a sign may have a zero before them. */
  [[nodiscard]] static optional<std::int64_t> number(span<const std::byte> c, bool with_sign) noexcept {
    if (c.size() == 9 && !with_sign && c[0] == std::byte{0}) {
      c = c.subspan(1);
    }
    if (c.empty() || c.size() > 8) {
      return nullopt;
    }
    std::uint64_t v = with_sign && (std::to_integer<unsigned>(c[0]) & 0x80U) != 0 ? ~std::uint64_t{0} : 0;
    for (const std::byte b : c) {
      v = v << 8U | std::to_integer<std::uint64_t>(b);
    }
    return static_cast<std::int64_t>(v);
  }
  [[nodiscard]] static bool name(span<const std::byte> c, oid &out) noexcept {
    out = oid();
    std::uint64_t v = 0;
    bool ended = false;
    for (const std::byte b : c) {
      v = v << 7U | std::to_integer<std::uint64_t>(b & std::byte{0x7F});
      ended = (b & std::byte{0x80}) == std::byte{0};
      if (v > 0xFFFFFFFFU) {
        return false;
      }
      if (!ended) {
        continue;
      }
      if (out.size() == 0) {
        const std::uint64_t first = v < 80 ? v / 40U : 2U;
        (void)out.add(static_cast<std::uint32_t>(first));
        v -= first * 40U;
      }
      if (!out.add(static_cast<std::uint32_t>(v))) {
        return false;
      }
      v = 0;
    }
    return ended;
  }

private:
  span<const std::byte> rest_ RELOCO_LT(input){};
};

/** @brief Writes from the start to the end. The length of what consists of others always has two bytes, which come when
 * it is known. */
class RELOCO_POINTER writer {
public:
  explicit writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept
      : out_(out.first(out.size() < 65'535 ? out.size() : 65'535)) {}

  [[nodiscard]] std::size_t size() const noexcept { return at_; }
  [[nodiscard]] bool good() const noexcept { return !full_; }
  [[nodiscard]] span<std::byte> written() const noexcept { return out_.first(at_); }
  /** @brief Goes back to where `size()` was @p at. */
  void rewind(std::size_t at) noexcept {
    at_ = at < at_ ? at : at_;
    full_ = false;
  }

  void raw(span<const std::byte> b) noexcept {
    if (full_ || out_.size() - at_ < b.size()) {
      full_ = true;
      return;
    }
    out_.subspan(at_).first(b.size()).copy_from(b);
    at_ += b.size();
  }
  void byte(std::uint8_t b) noexcept {
    const array<std::byte, 1> one{static_cast<std::byte>(b)};
    raw(one.as_span());
  }
  [[nodiscard]] std::size_t begin(std::uint8_t tag) noexcept {
    byte(tag);
    byte(0x82);
    byte(0);
    byte(0);
    return at_;
  }
  void end(std::size_t from) noexcept {
    if (full_ || from < 2 || from > at_) {
      return;
    }
    const std::size_t size = at_ - from;
    out_[from - 2U] = static_cast<std::byte>(size >> 8U & 0xFFU);
    out_[from - 1U] = static_cast<std::byte>(size & 0xFFU);
  }
  void octets(std::uint8_t tag, span<const std::byte> b) noexcept {
    byte(tag);
    if (b.size() >= 0x80) {
      byte(0x82);
      byte(static_cast<std::uint8_t>(b.size() >> 8U & 0xFFU));
      full_ = full_ || b.size() > 65'535;
    }
    byte(static_cast<std::uint8_t>(b.size() & 0xFFU));
    raw(b);
  }
  void number(std::uint8_t tag, std::int64_t v, bool with_sign = true) noexcept {
    array<std::byte, 9> b{};
    b[0] = std::byte{with_sign && v < 0 ? std::uint8_t{0xFF} : std::uint8_t{0}};
    for (std::size_t i = 0; i < 8; ++i) {
      b[8 - i] = static_cast<std::byte>(static_cast<std::uint64_t>(v) >> (8U * i) & 0xFFU);
    }
    // As short as can be: the first bit still tells the sign.
    std::size_t skip = 0;
    while (skip < 8 && b[skip] == b[0] && ((b[skip + 1U] ^ b[0]) & std::byte{0x80}) == std::byte{0}) {
      ++skip;
    }
    octets(tag, b.as_span().subspan(skip));
  }
  void integer(std::int64_t v) noexcept { number(0x02, v); }
  void name(span<const std::uint32_t> numbers) noexcept {
    const std::uint32_t first = numbers.empty() ? 0 : numbers[0];
    const std::uint32_t second = numbers.size() < 2 ? 0 : numbers[1];
    full_ = full_ || first > 2 || (first < 2 && second > 39);
    const auto rest = numbers.subspan(numbers.size() < 2 ? numbers.size() : 2);
    std::size_t size = part_size(std::uint64_t{first} * 40U + second);
    for (const std::uint32_t n : rest) {
      size += part_size(n);
    }
    byte(0x06);
    if (size >= 0x80) {
      byte(0x82);
      byte(static_cast<std::uint8_t>(size >> 8U & 0xFFU));
    }
    byte(static_cast<std::uint8_t>(size & 0xFFU));
    part(std::uint64_t{first} * 40U + second);
    for (const std::uint32_t n : rest) {
      part(n);
    }
  }
  void put(const oid &o, const value &v) noexcept {
    const std::size_t from = begin(0x30);
    name(o.numbers());
    const auto tag = static_cast<std::uint8_t>(v.type);
    switch (v.type) {
    case type::integer:
      number(tag, v.number);
      break;
    case type::counter:
    case type::gauge:
    case type::ticks:
    case type::counter64:
      number(tag, v.number, false);
      break;
    case type::object:
      if (v.name.empty()) {
        octets(tag, v.bytes);
      } else {
        name(v.name);
      }
      break;
    case type::octets:
    case type::address:
    case type::opaque:
      octets(tag, v.bytes);
      break;
    default:
      octets(tag, {});
      break;
    }
    end(from);
  }

private:
  [[nodiscard]] static std::size_t part_size(std::uint64_t n) noexcept {
    return n < 0x80 ? 1U : n < 0x4000 ? 2U : n < 0x20'0000 ? 3U : n < 0x1000'0000 ? 4U : 5U;
  }
  void part(std::uint64_t n) noexcept {
    for (std::size_t i = part_size(n); i-- != 0;) {
      byte(static_cast<std::uint8_t>((n >> (7U * i) & 0x7FU) | (i != 0 ? 0x80U : 0U)));
    }
  }

  span<std::byte> out_;
  std::size_t at_{0};
  bool full_{false};
};

template <typename Mib, typename = void> struct can_set : std::false_type {};
template <typename Mib>
struct can_set<Mib, std::void_t<decltype(std::declval<Mib &>().set(
                        std::declval<const oid &>(), std::declval<const value &>(), true))>> : std::true_type {};

} // namespace detail

/** @brief The name of this agent in version 3, from the MAC address of the device and its maker's number at IANA
 * (enterprise number). */
[[nodiscard]] constexpr array<std::byte, 11> engine_id_from_mac(std::uint32_t maker,
                                                                const array<std::uint8_t, 6> &mac) noexcept {
  array<std::byte, 11> id{static_cast<std::byte>(0x80U | (maker >> 24U & 0x7FU)),
                          static_cast<std::byte>(maker >> 16U & 0xFFU), static_cast<std::byte>(maker >> 8U & 0xFFU),
                          static_cast<std::byte>(maker & 0xFFU), std::byte{3}};
  for (std::size_t i = 0; i < mac.size(); ++i) {
    id[5 + i] = static_cast<std::byte>(mac[i]);
  }
  return id;
}

/** @brief The key that @p password gives with the agent @p engine_id, as managers compute it (RFC 3414), for
 * `user::key`. Its first 16 bytes are a key for AES-128, `user::privacy_key`. It hashes a megabyte: do so once, and
 * keep the key. `invalid_argument` for a password of less than 8 characters. */
[[nodiscard]] inline result<sha256_digest> key_from_password(string_view password,
                                                             span<const std::byte> engine_id) noexcept {
  if (password.size() < 8) {
    return reloco::unexpected(error::invalid_argument);
  }
  sha256_digest key{};
  {
    sha256_hasher h;
    for (std::size_t left = 1U << 20U; left != 0;) {
      const string_view part = password.substr(0, left < password.size() ? left : password.size());
      h.update(part.as_bytes());
      left -= part.size();
    }
    const auto r = h.finish();
    if (!r) {
      return reloco::unexpected(r.error());
    }
    key = *r;
  }
  sha256_hasher h;
  h.update(key.as_span()).update(engine_id).update(key.as_span());
  secure_wipe(key.as_span());
  return h.finish();
}

/** @brief Somebody who may ask with version 3. */
struct RELOCO_POINTER user {
  string_view name{};
  span<const std::byte> key{};         ///< 32 bytes, see `key_from_password`. Without one, anybody can be this user.
  span<const std::byte> privacy_key{}; ///< 16 bytes. Without one, nothing is encrypted; with one, everything is.
  bool can_write{false};
};

/** @brief AES-128 in CFB mode with feedback of 128 bits, over the data in place: whether to encrypt or to decrypt, the
 * key and the initialization vector of 16 bytes, and the data. False if it fails. */
using cipher_ref = function_ref<bool(bool, span<const std::byte>, span<const std::byte>, span<std::byte>)>;

/** @brief What an agent borrows, all of it. */
struct RELOCO_POINTER options {
  string_view read_community{};      ///< For versions 1 and 2c. Empty: nobody can ask with them,
  string_view write_community{};     ///< or set anything.
  span<const user> users{};          ///< For version 3,
  span<const std::byte> engine_id{}; ///< which also needs this, 5 to 32 bytes, unlike that of any other agent,
  std::uint32_t boots{1};            ///< and how often the agent has started.
  optional<cipher_ref> cipher{};
};

/** @brief Answers requests; see the file comment. */
class RELOCO_POINTER agent {
public:
  explicit agent(const options &o RELOCO_LIFETIMEBOUND) noexcept : options_(o) {}

  /**
   * @brief Answers @p request with what @p mib has, into @p out, which should have at least 484 bytes, and 1400 if
   * there is room. The size of the answer; 0 if there is none, as for whoever gave a wrong password. @p request is
   * decrypted in place. @p uptime is how long the agent has been running.
   */
  template <typename Mib>
  [[nodiscard]] std::size_t handle(span<std::byte> request, span<std::byte> out, Mib &mib, duration uptime) noexcept {
    detail::reader all(request);
    const auto body = all.next(0x30);
    if (!body.has_value()) {
      return 0;
    }
    detail::reader in(*body);
    const auto version = in.integer();
    if (!version.has_value()) {
      return 0;
    }
    if (*version == 3) {
      return handle_3(request, out, mib, uptime);
    }
    const auto community = in.next(0x04);
    const auto pdu = in.next();
    if ((*version != 0 && *version != 1) || !community.has_value() || !pdu.has_value()) {
      return 0;
    }
    const access a = same(*community, options_.write_community)  ? access::write
                     : same(*community, options_.read_community) ? access::read
                                                                 : access::none;
    if (a == access::none) {
      return 0;
    }
    detail::writer w(out);
    const std::size_t from = w.begin(0x30);
    w.integer(*version);
    w.octets(0x04, *community);
    if (!answer(w, *pdu, a, *version == 0, mib)) {
      return 0;
    }
    w.end(from);
    return w.good() ? w.size() : 0;
  }

  /** @brief Tells the manager of @p what with version 2c, and @p with what: a trap. `capacity_exceeded` if it does not
   * fit into @p out. */
  [[nodiscard]] result<span<const std::byte>> write_trap(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                         string_view community, const oid &what,
                                                         span<const binding> with, duration uptime) noexcept {
    detail::writer w(out);
    const std::size_t from = w.begin(0x30);
    w.integer(1);
    w.octets(0x04, community.as_bytes());
    put_trap(w, what, with, uptime);
    w.end(from);
    if (!w.good()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return span<const std::byte>(out).first(w.size());
  }
  /** @brief The same with version 3, as @p as, whom the manager has to know. `invalid_state` if it cannot be encrypted
   * or signed. */
  [[nodiscard]] result<span<const std::byte>> write_trap(span<std::byte> out RELOCO_LIFETIMEBOUND, const user &as,
                                                         const oid &what, span<const binding> with,
                                                         duration uptime) noexcept {
    detail::writer w(out);
    const unsigned level = level_of(as);
    const marks m = begin_3(w, message_, as.name, level, uptime);
    put_trap(w, what, with, uptime);
    const std::size_t size = end_3(w, m, as, level);
    if (size == 0) {
      return reloco::unexpected(w.good() ? error::invalid_state : error::capacity_exceeded);
    }
    return span<const std::byte>(out).first(size);
  }

private:
  enum class access : std::uint8_t { none, read, write };
  enum class report : std::uint8_t {
    none,
    level = 1,
    time = 2,
    user = 3,
    engine = 4,
    digest = 5,
    decryption = 6,
  };
  static constexpr std::size_t mac_size = 24;
  static constexpr unsigned signs = 1;
  static constexpr unsigned encrypts = 2;

  /** @brief A request being read. */
  struct RELOCO_POINTER question {
    std::int64_t id{0};
    std::int64_t first{0};
    std::int64_t second{0};
    span<const std::byte> bindings{};
    bool old{false}; // version 1
  };
  struct outcome {
    status what{status::good};
    std::size_t where{0};
  };
  /** @brief Where a part of a request is, which is decrypted while it is read. */
  struct piece {
    std::size_t at{0};
    std::size_t size{0};
    [[nodiscard]] span<const std::byte> of(span<const std::byte> all RELOCO_LIFETIMEBOUND) const noexcept {
      return all.subspan(at, size);
    }
  };
  /** @brief The head of a message of version 3. */
  struct security {
    std::int64_t id{0};
    std::int64_t max{0};
    unsigned flags{0};
    std::int64_t boots{0};
    std::int64_t time{0};
    piece engine{};
    piece user{};
    piece mac{};
    piece salt{};
    piece content{}; ///< What is in the sequence of a plain message, or the encrypted octets.
  };
  /** @brief Of a message that is being written. */
  struct marks {
    std::size_t all{0};
    std::size_t mac_end{0};
    std::size_t secret{0};
    std::size_t scoped{0};
    std::uint32_t time{0};
    std::uint64_t salt{0};
  };

  [[nodiscard]] static bool same(span<const std::byte> a, string_view b) noexcept {
    return !b.empty() && a.size() == b.size() && ct_eq(a, b.as_bytes()).declassify();
  }
  [[nodiscard]] static unsigned level_of(const user &u) noexcept {
    return (u.key.empty() ? 0U : signs) | (u.privacy_key.empty() ? 0U : encrypts);
  }

  // The requests, in any version.

  /** @brief Writes the answer to @p pdu; false if there is none. */
  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE bool answer(detail::writer &w, const detail::element &pdu, access a, bool old,
                                            Mib &mib) noexcept {
    detail::reader in(pdu.content);
    const auto id = in.integer();
    const auto first = in.integer();
    const auto second = in.integer();
    const auto bindings = in.next(0x30);
    if (!id.has_value() || !first.has_value() || !second.has_value() || !bindings.has_value() || pdu.tag < 0xA0 ||
        pdu.tag > 0xA5 || pdu.tag == 0xA2 || pdu.tag == 0xA4 || (old && pdu.tag == 0xA5)) {
      return false;
    }
    const question q{*id, *first, *second, *bindings, old};
    const std::size_t from = w.size();
    const std::size_t begun = begin_answer(w, q, {});
    const std::size_t list = w.begin(0x30);
    outcome o;
    if (pdu.tag == 0xA5) {
      o = answer_bulk(w, q, mib);
    } else if (pdu.tag == 0xA3) {
      o = answer_set(w, q, a, mib);
    } else {
      o = answer_get(w, q, pdu.tag == 0xA1, mib);
    }
    if (o.what == status::good && !w.good()) {
      o = {status::too_big, 0};
    }
    if (o.what == status::good) {
      w.end(list);
      w.end(begun);
      return true;
    }
    // The error, and the variables as they came, except for one that says that they do not fit.
    w.rewind(from);
    const std::size_t again = begin_answer(w, q, {old ? translated(o.what) : o.what, o.where});
    w.octets(0x30, o.what == status::too_big && !old ? span<const std::byte>() : q.bindings);
    w.end(again);
    return w.good();
  }
  [[nodiscard]] static std::size_t begin_answer(detail::writer &w, const question &q, outcome o) noexcept {
    const std::size_t from = w.begin(0xA2);
    w.integer(q.id);
    w.integer(static_cast<std::int64_t>(o.what));
    w.integer(static_cast<std::int64_t>(o.where));
    return from;
  }
  [[nodiscard]] static status translated(status s) noexcept {
    switch (s) {
    case status::good:
    case status::too_big:
    case status::no_such_name:
    case status::bad_value:
    case status::failed:
      return s;
    case status::wrong_type:
    case status::wrong_length:
    case status::wrong_value:
    case status::inconsistent_value:
      return status::bad_value;
    case status::resource_unavailable:
    case status::commit_failed:
      return status::failed;
    default:
      return status::no_such_name;
    }
  }
  /** @brief The next variable of a list; `failed` if it is none. */
  [[nodiscard]] RELOCO_NOINLINE static status read_binding(detail::reader &list, oid &name,
                                                           optional<optional<detail::element> &> to) noexcept {
    const auto one = list.next(0x30);
    if (!one.has_value()) {
      return status::failed;
    }
    detail::reader parts(*one);
    const auto n = parts.next(0x06);
    if (!n.has_value() || !detail::reader::name(*n, name)) {
      return status::failed;
    }
    if (to.has_value()) {
      *to = parts.next();
      return to->has_value() ? status::good : status::failed;
    }
    return status::good;
  }
  [[nodiscard]] static constexpr bool is_missing(type t) noexcept { return static_cast<std::uint8_t>(t) >= 0x80; }

  /** @brief Writes the variable after @p name, which becomes its name; `no_such_name` if there is none. */
  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE static status put_next(detail::writer &w, oid &name, bool old, Mib &mib) noexcept {
    for (;;) {
      const oid before = name;
      if (!mib.next(name)) {
        name = before;
        return status::no_such_name;
      }
      if (!(before < name)) { // a MIB out of order would never end
        return status::failed;
      }
      const value v = mib.get(name);
      if (!is_missing(v.type) && !(old && v.type == type::counter64)) {
        w.put(name, v);
        return status::good;
      }
    }
  }

  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE static outcome answer_get(detail::writer &w, const question &q, bool next,
                                                          Mib &mib) noexcept {
    detail::reader list(q.bindings);
    oid name;
    for (std::size_t i = 1; !list.at_end() && w.good(); ++i) {
      if (const status s = read_binding(list, name, nullopt); s != status::good) {
        return {s, i};
      }
      if (next) {
        const status s = put_next(w, name, q.old, mib);
        if (s == status::no_such_name && !q.old) {
          w.put(name, {type::end_of_view, 0, {}, {}});
        } else if (s != status::good) {
          return {s, i};
        }
        continue;
      }
      const value v = mib.get(name);
      if (q.old && (is_missing(v.type) || v.type == type::counter64)) {
        return {status::no_such_name, i};
      }
      w.put(name, v);
    }
    return {};
  }

  /** @brief The first few variables once, and of the others as many as were asked for, or as fit. */
  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE static outcome answer_bulk(detail::writer &w, const question &q, Mib &mib) noexcept {
    detail::reader list(q.bindings);
    const std::int64_t once = q.first > 0 ? q.first : 0;
    std::size_t row = w.size();
    std::size_t number = 1;
    oid name;
    bool more = false;
    for (; !list.at_end() && w.good(); ++number) {
      if (static_cast<std::int64_t>(number) == once + 1) {
        row = w.size();
      }
      if (static_cast<std::int64_t>(number) > once && q.second <= 0) {
        return {};
      }
      if (const status s = read_binding(list, name, nullopt); s != status::good) {
        return {s, number};
      }
      const status s = put_next(w, name, false, mib);
      if (s == status::no_such_name) {
        w.put(name, {type::end_of_view, 0, {}, {}});
      } else if (s != status::good) {
        return {s, number};
      }
      more = more || (s == status::good && static_cast<std::int64_t>(number) > once);
    }
    // Each further row begins where the last one in the answer ends.
    for (std::int64_t i = 1; more && w.good() && i < q.second; ++i) {
      const std::size_t end = w.size();
      more = false;
      while (row < end && w.good()) {
        const std::size_t done = w.size();
        detail::reader last(span<const std::byte>(w.written()).first(end).subspan(row));
        const std::size_t left = last.left();
        optional<detail::element> was{};
        if (read_binding(last, name, was) != status::good) {
          return {status::failed, 0};
        }
        row += left - last.left();
        const status s = put_next(w, name, false, mib);
        if (s == status::no_such_name) {
          w.put(name, {type::end_of_view, 0, {}, {}});
        } else if (s != status::good) {
          return {s, 0};
        }
        more = more || s == status::good;
        if (!w.good()) { // a shorter answer is as good
          w.rewind(done);
          return {};
        }
      }
      row = end;
    }
    return {};
  }

  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE static outcome answer_set(detail::writer &w, const question &q, access a,
                                                          Mib &mib) noexcept {
    if (a != access::write) {
      return {status::no_access, 1};
    }
    if constexpr (detail::can_set<Mib>::value) {
      for (const bool commit : {false, true}) {
        if (const outcome o = set_all(q, mib, commit); o.what != status::good) {
          return o;
        }
      }
      w.raw(q.bindings);
      return {};
    } else {
      (void)w;
      (void)mib;
      return {status::not_writable, 1};
    }
  }
  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE static outcome set_all(const question &q, Mib &mib, bool commit) noexcept {
    detail::reader list(q.bindings);
    oid name;
    optional<detail::element> e;
    for (std::size_t i = 1; !list.at_end(); ++i) {
      if (const status s = read_binding(list, name, e); s != status::good) {
        return {s, i};
      }
      const auto v = to_value(*e);
      if (!v.has_value()) {
        return {status::wrong_type, i};
      }
      if (const status s = mib.set(name, *v, commit); s != status::good) {
        return {commit ? status::commit_failed : s, i};
      }
    }
    return {};
  }
  [[nodiscard]] static optional<value> to_value(const detail::element &e) noexcept {
    value v;
    v.type = static_cast<type>(e.tag);
    switch (v.type) {
    case type::integer:
    case type::counter:
    case type::gauge:
    case type::ticks:
    case type::counter64: {
      const auto n = detail::reader::number(e.content, v.type == type::integer);
      if (!n.has_value() || (v.type == type::integer && (*n < -0x8000'0000LL || *n > 0x7FFF'FFFFLL)) ||
          (v.type != type::integer && v.type != type::counter64 && (*n < 0 || *n > 0xFFFF'FFFFLL))) {
        return nullopt;
      }
      v.number = *n;
      return v;
    }
    case type::octets:
    case type::object:
    case type::opaque:
      v.bytes = e.content;
      return v;
    case type::address:
      v.bytes = e.content;
      return e.content.size() == 4 ? optional<value>(v) : optional<value>();
    default:
      return nullopt;
    }
  }

  RELOCO_NOINLINE void put_trap(detail::writer &w, const oid &what, span<const binding> with,
                                duration uptime) noexcept {
    ++message_;
    const std::size_t from = w.begin(0xA7);
    w.integer(message_ & 0x7FFF'FFFF);
    w.integer(0);
    w.integer(0);
    const std::size_t list = w.begin(0x30);
    w.put(oid::of(1, 3, 6, 1, 2, 1, 1, 3, 0), value::ticks(uptime));
    w.put(oid::of(1, 3, 6, 1, 6, 3, 1, 1, 4, 1, 0), value::object(what));
    for (const binding &b : with) {
      w.put(b.name, b.value);
    }
    w.end(list);
    w.end(from);
  }

  // Version 3 (RFC 3412, RFC 3414).

  template <typename Mib>
  [[nodiscard]] RELOCO_NOINLINE std::size_t handle_3(span<std::byte> request, span<std::byte> out, Mib &mib,
                                                     duration uptime) noexcept {
    if (options_.engine_id.size() < 5 || options_.engine_id.size() > 32) {
      return 0;
    }
    const optional<security> head = read_head(request);
    if (!head.has_value()) {
      return 0;
    }
    const security &s = *head;
    // Whoever may send an answer has room for it.
    const std::size_t room = s.max > 484 ? (s.max < 65'535 ? static_cast<std::size_t>(s.max) : 65'535U) : 484U;
    detail::writer w(out.first(out.size() < room ? out.size() : room));
    const std::size_t place = find(s.user.of(request));
    const user nobody{};
    const user &who = place < options_.users.size() ? options_.users[place] : nobody;
    const report bad = check(request, s, who, place < options_.users.size(), uptime);
    const report worse = bad == report::none ? decrypt(request, s, who) : bad;
    if (worse != report::none) {
      return (s.flags & 4U) != 0 ? write_report(w, s.id, who, worse, uptime) : 0;
    }
    detail::reader scoped(s.content.of(request));
    detail::reader in(scoped.next(0x30).value_or(span<const std::byte>()));
    const auto engine = in.next(0x04);
    const auto context = in.next(0x04);
    const auto pdu = in.next();
    if (!engine.has_value() || !context.has_value() || !context->empty() || !pdu.has_value()) {
      return 0;
    }
    const marks m = begin_3(w, s.id, who.name, s.flags & 3U, uptime);
    if (!answer(w, *pdu, who.can_write ? access::write : access::read, false, mib)) {
      return 0;
    }
    return end_3(w, m, who, s.flags & 3U);
  }

  [[nodiscard]] static piece piece_of(span<const std::byte> all, span<const std::byte> part) noexcept {
    if (part.empty()) {
      return {};
    }
    RELOCO_UNSAFE("the reader's parts are of what it reads") {
      return {static_cast<std::size_t>(part.data() - all.data()), part.size()};
    }
  }
  /** @brief All but the content. */
  [[nodiscard]] RELOCO_NOINLINE static optional<security> read_head(span<const std::byte> request) noexcept {
    detail::reader all(request);
    const auto body = all.next(0x30);
    detail::reader in(body.value_or(span<const std::byte>()));
    (void)in.integer();
    const auto head = in.next(0x30);
    const auto parameters = in.next(0x04);
    if (!head.has_value() || !parameters.has_value()) {
      return nullopt;
    }
    security s;
    s.content = piece_of(request, body->last(in.left()));
    if (!read_global(*head, s) || !read_parameters(request, *parameters, s)) {
      return nullopt;
    }
    if ((s.flags & encrypts) != 0) {
      const auto c = in.next(0x04);
      if (!c.has_value() || (s.flags & signs) == 0) {
        return nullopt;
      }
      s.content = piece_of(request, *c);
    }
    return s;
  }
  [[nodiscard]] static bool read_global(span<const std::byte> head, security &s) noexcept {
    detail::reader global(head);
    const auto id = global.integer();
    const auto max = global.integer();
    const auto flags = global.next(0x04);
    const auto model = global.integer();
    if (!id.has_value() || *id < 0 || *id > 0x7FFF'FFFF || !max.has_value() || !flags.has_value() ||
        flags->size() != 1 || model.value_or(0) != 3) {
      return false;
    }
    s.id = *id;
    s.max = *max;
    s.flags = std::to_integer<unsigned>((*flags)[0]);
    return true;
  }
  [[nodiscard]] RELOCO_NOINLINE static bool read_parameters(span<const std::byte> request,
                                                            span<const std::byte> parameters, security &s) noexcept {
    detail::reader outer(parameters);
    detail::reader p(outer.next(0x30).value_or(span<const std::byte>()));
    const auto engine = p.next(0x04);
    const auto boots = p.integer();
    const auto time = p.integer();
    const auto name = p.next(0x04);
    const auto mac = p.next(0x04);
    const auto salt = p.next(0x04);
    if (!engine.has_value() || !boots.has_value() || !time.has_value() || !name.has_value() || !mac.has_value() ||
        !salt.has_value()) {
      return false;
    }
    s.engine = piece_of(request, *engine);
    s.boots = *boots;
    s.time = *time;
    s.user = piece_of(request, *name);
    s.mac = piece_of(request, *mac);
    s.salt = piece_of(request, *salt);
    return true;
  }
  [[nodiscard]] std::size_t find(span<const std::byte> name) const noexcept {
    std::size_t i = 0;
    while (i < options_.users.size() && !options_.users[i].name.as_bytes().equals(name)) {
      ++i;
    }
    return i;
  }

  [[nodiscard]] report check(span<const std::byte> request, const security &s, const user &who, bool known,
                             duration uptime) const noexcept {
    if (!s.engine.of(request).equals(options_.engine_id)) {
      return report::engine; // the manager asks who we are
    }
    if (!known) {
      return report::user;
    }
    const unsigned level = level_of(who);
    if ((s.flags & 3U) != level || ((level & encrypts) != 0 && !options_.cipher.has_value())) {
      return report::level;
    }
    if (level == 0) {
      return report::none;
    }
    if (s.mac.size != mac_size || !is_signed(request, s, who)) {
      return report::digest;
    }
    const auto now = static_cast<std::int64_t>(uptime.as_secs() & 0x7FFF'FFFFU);
    const bool recent = s.time >= 0 && s.time <= 0x7FFF'FFFF && s.time - now <= 150 && now - s.time <= 150;
    return s.boots == std::int64_t{options_.boots} && recent ? report::none : report::time;
  }
  /** @brief The signature is over the message with zeros in its place. */
  [[nodiscard]] RELOCO_NOINLINE static bool is_signed(span<const std::byte> request, const security &s,
                                                      const user &who) noexcept {
    const array<std::byte, mac_size> zeros{};
    hmac_sha256_hasher h(who.key);
    h.update(request.first(s.mac.at)).update(zeros.as_span()).update(request.subspan(s.mac.at).subspan(mac_size));
    const auto mac = h.finish();
    return mac.has_value() && ct_eq(mac->as_span().first(mac_size), s.mac.of(request)).declassify();
  }
  [[nodiscard]] RELOCO_NOINLINE report decrypt(span<std::byte> request, const security &s,
                                               const user &who) const noexcept {
    if ((s.flags & encrypts) == 0) {
      return report::none;
    }
    if (s.salt.size != 8 || !options_.cipher.has_value()) {
      return report::decryption;
    }
    const auto iv =
        vector_for(static_cast<std::uint32_t>(s.boots), static_cast<std::uint32_t>(s.time), s.salt.of(request));
    return (*options_.cipher)(false, who.privacy_key, iv.as_span(), request.subspan(s.content.at, s.content.size))
               ? report::none
               : report::decryption;
  }
  [[nodiscard]] static array<std::byte, 16> vector_for(std::uint32_t boots, std::uint32_t time,
                                                       span<const std::byte> salt) noexcept {
    array<std::byte, 16> iv{};
    for (std::size_t i = 0; i < 4; ++i) {
      iv[i] = static_cast<std::byte>(boots >> (24U - 8U * i) & 0xFFU);
      iv[4 + i] = static_cast<std::byte>(time >> (24U - 8U * i) & 0xFFU);
    }
    iv.as_span().subspan(8).copy_from(salt.first(8));
    return iv;
  }

  /** @brief Begins a message of version 3, up to its PDU. */
  [[nodiscard]] RELOCO_NOINLINE marks begin_3(detail::writer &w, std::int64_t id, string_view name, unsigned level,
                                              duration uptime) noexcept {
    marks m;
    m.time = static_cast<std::uint32_t>(uptime.as_secs() & 0x7FFF'FFFFU);
    ++salt_;
    m.salt = salt_;
    const array<std::byte, 8> salt = salt_bytes(m.salt);
    const array<std::byte, 1> flags{static_cast<std::byte>(level)};
    const array<std::byte, mac_size> zeros{};

    m.all = w.begin(0x30);
    w.integer(3);
    const std::size_t head = w.begin(0x30);
    w.integer(id & 0x7FFF'FFFF);
    w.integer(65'507);
    w.octets(0x04, flags.as_span());
    w.integer(3);
    w.end(head);
    const std::size_t outer = w.begin(0x04);
    const std::size_t parameters = w.begin(0x30);
    w.octets(0x04, options_.engine_id);
    w.integer(options_.boots);
    w.integer(m.time);
    w.octets(0x04, name.as_bytes());
    w.octets(0x04, zeros.as_span().first((level & signs) != 0 ? mac_size : 0));
    m.mac_end = w.size();
    w.octets(0x04, salt.as_span().first((level & encrypts) != 0 ? 8 : 0));
    w.end(parameters);
    w.end(outer);
    m.secret = (level & encrypts) != 0 ? w.begin(0x04) : w.size();
    m.scoped = w.begin(0x30);
    w.octets(0x04, options_.engine_id);
    w.octets(0x04, {});
    return m;
  }
  /** @brief Encrypts and signs it; its size, or 0. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t end_3(detail::writer &w, const marks &m, const user &as,
                                                  unsigned level) const noexcept {
    w.end(m.scoped);
    if ((level & encrypts) != 0) {
      w.end(m.secret);
      const auto iv = vector_for(options_.boots, m.time, salt_bytes(m.salt).as_span());
      if (!w.good() || !options_.cipher.has_value() ||
          !(*options_.cipher)(true, as.privacy_key, iv.as_span(), w.written().subspan(m.secret))) {
        return 0;
      }
    }
    w.end(m.all);
    if (!w.good()) {
      return 0;
    }
    if ((level & signs) != 0) {
      const auto mac = hmac_sha256(as.key, w.written());
      if (!mac) {
        return 0;
      }
      w.written().first(m.mac_end).last(mac_size).copy_from(mac->as_span().first(mac_size));
    }
    return w.size();
  }
  [[nodiscard]] static array<std::byte, 8> salt_bytes(std::uint64_t v) noexcept {
    array<std::byte, 8> salt{};
    for (std::size_t i = 0; i < salt.size(); ++i) {
      salt[i] = static_cast<std::byte>(v >> (56U - 8U * i) & 0xFFU);
    }
    return salt;
  }

  /** @brief Tells a manager what was wrong: who we are, and what time we have, for one. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t write_report(detail::writer &w, std::int64_t id, const user &who,
                                                         report why, duration uptime) noexcept {
    const auto number = static_cast<std::uint8_t>(why);
    ++reports_[number];
    const bool trusted = why == report::time;
    const marks m = begin_3(w, id, trusted ? who.name : string_view(), trusted ? signs : 0U, uptime);
    const std::size_t from = w.begin(0xA8);
    w.integer(0);
    w.integer(0);
    w.integer(0);
    const std::size_t list = w.begin(0x30);
    w.put(oid::of(1, 3, 6, 1, 6, 3, 15, 1, 1, number, 0), value::counter(reports_[number]));
    w.end(list);
    w.end(from);
    return end_3(w, m, who, trusted ? signs : 0U);
  }

  options options_;
  std::uint32_t message_{0};
  std::uint64_t salt_{0};
  array<std::uint32_t, 7> reports_{};
};

} // namespace reloco::snmp
