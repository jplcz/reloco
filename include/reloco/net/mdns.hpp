// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mdns.hpp
 * @brief Names and services on the local network without a server: Multicast DNS (RFC 6762) and DNS-based service
 * discovery (RFC 6763), as Bonjour and Avahi do them. Without sockets and memory allocation: `io/mdns.hpp` runs these
 * on a reactor.
 *
 * @code
 * namespace mdns = reloco::net::mdns;
 *
 * // Offers a web server: "Lamp in the kitchen", at lamp.local.
 * const reloco::array<reloco::string_view, 1> text{"path=/status"};
 * const reloco::array<mdns::service, 1> services{mdns::service{"Lamp in the kitchen", "_http._tcp", 80, text}};
 * mdns::responder offer({"lamp", addresses}, services);
 *
 * // Finds the web servers. An entry goes when its service does.
 * reloco::array<mdns::found_service, 16> room;
 * mdns::browser find("_http._tcp", room.as_span());
 * for (const mdns::found_service &s : find.services())
 *   if (s.is_ready()) connect(s.address(0));
 *
 * // Finds the addresses of lamp.local.
 * mdns::host_query ask("lamp");
 * @endcode
 *
 * All three are used in the same way, by whoever has the socket: UDP port 5353, in the group `group()` or `group_v6()`,
 * sending with 255 hops:
 *
 * @code
 * auto good = offer.start(now, random);
 * // For each message that comes; what is written to `out` goes to its sender only:
 * std::size_t size = offer.receive(message, sender, now, out);
 * // At offer.deadline() and after each message, until it is 0; what is written goes to the group:
 * std::size_t size = offer.poll(now, out);
 * @endcode
 *
 * - `out` has `max_message` bytes at least.
 * - If a name is taken, the responder takes another one: "Lamp in the kitchen (2)", or lamp-2.local. `instance_name`
 * and `host_name` tell which.
 * - Before a program ends, `leave` says goodbye; or the others believe for some time that the service is there.
 * - One object serves one network interface. For another one, or for IPv6 besides IPv4, make another with the same
 * host, addresses and services, and join the group there.
 * - Anyone on the network can answer whatever they like. What is found is a hint where to connect, and TLS, or a key,
 *   says who is there.
 * - Not here: names outside `.local`, subtypes, records with other types, and answers that a name has no such record.
 */

#include "../array.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inline_vector.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../random.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "address.hpp"
#include "dns.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::net::mdns {

inline constexpr std::uint16_t port = 5353;
/** @brief The largest message that is sent. */
inline constexpr std::size_t max_message = 1440;
/** @brief How many services a responder can offer. */
inline constexpr std::size_t max_services = 16;

[[nodiscard]] constexpr ipv4_address group() noexcept { return {224, 0, 0, 251}; }
[[nodiscard]] constexpr ipv6_address group_v6() noexcept {
  return ipv6_address(array<std::uint8_t, 16>{0xFF, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFB});
}

/** @brief This machine. */
struct RELOCO_POINTER host {
  string_view name;                     ///< Without `.local`: up to 63 bytes, without a dot.
  span<const socket_address> addresses; ///< Those that others on this network can reach; the ports do not matter.
};

/** @brief Something that this machine offers. */
struct RELOCO_POINTER service {
  string_view instance;           ///< What people call it: any UTF-8, up to 63 bytes.
  string_view type;               ///< Such as `_http._tcp`.
  std::uint16_t port{0};          ///< Where it is.
  span<const string_view> text{}; ///< More about it: `key=value` each, up to 255 bytes.
};

namespace detail {

namespace dns = net::dns::detail;

enum record : std::uint16_t { a = 1, ptr = 12, txt = 16, aaaa = 28, srv = 33, any = 255 };
inline constexpr std::uint16_t internet = 1;
inline constexpr std::uint16_t top_bit = 0x8000; // of a class: this is the whole set; or: answer me alone

inline constexpr std::uint32_t long_life = 4500; // seconds
inline constexpr std::uint32_t short_life = 120; // of what depends on the host's address or name

[[nodiscard]] inline bool is_label(string_view l) noexcept { return !l.empty() && l.size() <= 63; }

/** @brief A name under `.local`: maybe a label, with a number if others have it too, and maybe a type, `_http._tcp`. */
class RELOCO_POINTER name {
public:
  RELOCO_NOINLINE name(string_view first RELOCO_LIFETIMEBOUND, string_view type RELOCO_LIFETIMEBOUND,
                       unsigned number = 0) noexcept
      : first_(first), type_(type), dot_(static_cast<std::uint8_t>(std::min<std::size_t>(type.find('.'), 64))) {
    if (number < 2) {
      return;
    }
    // "base (2)", or for a host "base-2": the tail is written from its end.
    const bool is_host = type.empty();
    std::size_t at = tail_.size();
    if (!is_host) {
      --at;
      tail_[at] = ')';
    }
    for (; number != 0; number /= 10) {
      --at;
      tail_[at] = static_cast<char>('0' + number % 10);
    }
    --at;
    tail_[at] = is_host ? '-' : '(';
    if (!is_host) {
      --at;
      tail_[at] = ' ';
    }
    tail_at_ = static_cast<std::uint8_t>(at);
    std::size_t n = std::min(first.size(), std::size_t{63} - tail().size());
    while (n != 0 && n < first.size() && (static_cast<unsigned char>(first[n]) & 0xC0U) == 0x80U) {
      --n; // not in the middle of a character
    }
    first_ = first.substr(0, n);
  }

  /** @brief Whether the type is one: `_http`, a dot, and `_tcp` or `_udp`. */
  [[nodiscard]] static bool is_type(string_view type) noexcept {
    const auto dot = type.find('.');
    if (dot == string_view::npos) {
      return false;
    }
    const string_view protocol = type.substr(dot + 1);
    return dot > 1 && dot <= 63 && type.starts_with('_') && (protocol == "_tcp" || protocol == "_udp");
  }

  [[nodiscard]] std::size_t count() const noexcept {
    return (first_.empty() ? 0U : 1U) + (type_.empty() ? 0U : 2U) + 1U;
  }
  /** @brief Label @p i, but for its tail. */
  [[nodiscard]] string_view label(std::size_t i) const noexcept {
    if (i == 0 && !first_.empty()) {
      return first_;
    }
    i -= first_.empty() ? 0U : 1U;
    if (type_.empty() || i == 2) {
      return "local";
    }
    return i == 0 ? type_.substr(0, dot_) : type_.substr(dot_ + std::size_t{1});
  }
  [[nodiscard]] span<const char> tail(std::size_t i = 0) const noexcept RELOCO_LIFETIMEBOUND {
    return tail_.as_span().subspan(i == 0 ? tail_at_ : tail_.size());
  }
  [[nodiscard]] std::size_t size(std::size_t i) const noexcept { return label(i).size() + tail(i).size(); }
  /** @brief Whether @p text is label @p i; the case of letters does not matter. */
  [[nodiscard]] bool is(std::size_t i, span<const std::byte> text) const noexcept {
    const string_view l = label(i);
    return text.size() == size(i) && dns::same_text(text.first(l.size()), l.as_bytes()) &&
           text.subspan(l.size()).equals(tail(i).as_bytes());
  }

private:
  string_view first_;
  string_view type_;
  array<char, 8> tail_{};
  std::uint8_t tail_at_{8};
  std::uint8_t dot_;
};
[[nodiscard]] inline name every_type() noexcept { return {"_services", "_dns-sd._udp"}; }

/** @brief Whether the name at @p at is @p n, without its first @p skip labels. */
[[nodiscard]] RELOCO_NOINLINE inline bool is_name(span<const std::byte> message, std::size_t at, const name &n,
                                                  std::size_t skip = 0) noexcept {
  dns::name_cursor c(message, at);
  for (std::size_t i = skip; i < n.count(); ++i) {
    const auto got = c.next();
    if (!got.has_value() || !n.is(i, *got)) {
      return false;
    }
  }
  const auto end = c.next();
  return end.has_value() && end->empty();
}

/** @brief Writes a message. What does not fit is noted, and can be taken back. */
class RELOCO_POINTER writer {
public:
  /** @brief Where names begin in the message, also those within others: part of the node, not on the stack. */
  using name_table = array<std::uint16_t, 24>;
  /** @brief The four parts of a message. */
  enum section : std::uint8_t { questions, answers, authorities, additional };

  writer(span<std::byte> out RELOCO_LIFETIMEBOUND, name_table &known RELOCO_LIFETIMEBOUND, bool response = true,
         std::uint16_t id = 0) noexcept
      : out_(out.first(std::min(out.size(), max_message))), known_(known) {
    good_ = out_.size() >= 12;
    if (good_) {
      out_.first(12).fill(std::byte{0});
      dns::store_u16(out_, 0, id);
      out_[2] = response ? std::byte{0x84} : std::byte{0};
    }
  }

  [[nodiscard]] bool good() const noexcept { return good_; }
  [[nodiscard]] bool empty() const noexcept { return at_ == 12; }
  /** @brief The size of the message, or 0 if it has nothing. */
  [[nodiscard]] std::size_t finish() const noexcept { return good_ && !empty() ? at_ : 0; }

  /** @brief What to go back to. */
  struct mark {
    std::uint16_t at;
    std::uint16_t names;
    array<std::uint16_t, 4> counts;
  };
  [[nodiscard]] mark here() const noexcept { return {at_, names_, counts_}; }
  void back_to(const mark &m) noexcept {
    at_ = m.at;
    names_ = m.names;
    counts_ = m.counts;
    good_ = true;
    for (std::size_t i = 0; i < counts_.size(); ++i) {
      dns::store_u16(out_, 4 + 2 * i, counts_[i]);
    }
  }

  void question(const name &n, std::uint16_t type, std::uint16_t of_class) noexcept {
    put_name(n);
    put_u16(type);
    put_u16(of_class);
    count(questions);
  }
  /** @brief The question at @p at in another message, as it is there. */
  void question(span<const std::byte> message, std::size_t at) noexcept {
    dns::name_cursor c(message, at);
    for (auto l = c.next(); l.has_value(); l = c.next()) {
      put_u8(l->size());
      put(*l);
      if (l->empty()) {
        put(message.subspan(c.end(), 4));
        break;
      }
    }
    count(questions);
  }

  void begin_record(section s, const name &owner, std::uint16_t type, std::uint16_t of_class,
                    std::uint32_t life) noexcept {
    put_name(owner);
    put_u16(type);
    put_u16(of_class);
    put_u16(life >> 16U);
    put_u16(life & 0xFFFFU);
    size_at_ = at_;
    put_u16(0);
    count(s);
  }
  void end_record() noexcept {
    if (good_) {
      dns::store_u16(out_, size_at_, static_cast<std::uint16_t>(at_ - size_at_ - 2));
    }
  }
  /** @brief Names that were there already become a reference. */
  RELOCO_NOINLINE void put_name(const name &n) noexcept {
    for (std::size_t i = 0; i < n.count(); ++i) {
      for (std::size_t k = 0; good_ && k < names_; ++k) {
        if (is_name(out_.first(at_), known_[k], n, i)) {
          put_u16(0xC000U | known_[k]);
          return;
        }
      }
      if (good_ && names_ < known_.size()) {
        known_[names_] = static_cast<std::uint16_t>(at_);
        ++names_;
      }
      put_u8(n.size(i));
      put(n.label(i).as_bytes());
      put(n.tail(i).as_bytes());
    }
    put_u8(0);
  }
  void put(span<const std::byte> bytes) noexcept {
    good_ = good_ && bytes.size() <= out_.size() - at_;
    if (good_) {
      out_.subspan(at_, bytes.size()).copy_from(bytes);
      at_ = static_cast<std::uint16_t>(at_ + bytes.size());
    }
  }
  void put_u8(std::size_t v) noexcept {
    const array<std::byte, 1> bytes{static_cast<std::byte>(v & 0xFFU)};
    put(bytes.as_span());
  }
  void put_u16(std::size_t v) noexcept {
    put_u8(v >> 8U);
    put_u8(v);
  }

private:
  void count(section s) noexcept {
    ++counts_[s];
    if (good_) {
      dns::store_u16(out_, 4 + 2 * std::size_t{s}, counts_[s]);
    }
  }

  span<std::byte> out_;
  std::uint16_t at_{12};
  std::uint16_t size_at_{0};
  array<std::uint16_t, 4> counts_{};
  name_table &known_; // the first names_ of them
  std::uint16_t names_{0};
  bool good_{true};
};

/** @brief Goes through a message: its questions first, then the records of the other parts. */
class RELOCO_POINTER reader {
public:
  explicit reader(span<const std::byte> message RELOCO_LIFETIMEBOUND) noexcept : message_(message) {
    if (message.size() < 12 || (message[2] & std::byte{0x78}) != std::byte{0} ||
        (message[3] & std::byte{0x0F}) != std::byte{0}) {
      return; // not even that, or not a usual one
    }
    is_response_ = (message[2] & std::byte{0x80}) != std::byte{0};
    is_query_ = !is_response_;
    questions_ = dns::load_u16(message, 4);
    answers_ = dns::load_u16(message, 6);
    authorities_ = std::uint32_t{answers_} + dns::load_u16(message, 8);
    records_ = authorities_ + dns::load_u16(message, 10);
  }
  [[nodiscard]] bool is_response() const noexcept { return is_response_; }
  [[nodiscard]] bool is_query() const noexcept { return is_query_; }
  /** @brief More answers that the asker knows will follow. */
  [[nodiscard]] bool is_truncated() const noexcept { return (message_[2] & std::byte{2}) != std::byte{0}; }
  [[nodiscard]] std::uint16_t id() const noexcept { return dns::load_u16(message_, 0); }
  [[nodiscard]] std::size_t questions() const noexcept { return questions_; }
  [[nodiscard]] span<const std::byte> bytes() const noexcept { return message_; }

  struct question {
    std::size_t name;
    std::uint16_t type;
    std::uint16_t of_class;
    [[nodiscard]] bool wants(std::uint16_t t) const noexcept { return type == t || type == any; }
    [[nodiscard]] bool is_internet() const noexcept {
      return (of_class & ~unsigned{top_bit} & 0xFFFFU) == internet || (of_class & ~unsigned{top_bit} & 0xFFFFU) == any;
    }
  };
  [[nodiscard]] RELOCO_NOINLINE optional<question> next_question() noexcept {
    if (asked_ == questions_) {
      return nullopt;
    }
    const auto end = dns::after_name(message_, at_);
    if (!end.has_value() || message_.size() - *end < 4) {
      stop();
      return nullopt;
    }
    const question q{at_, dns::load_u16(message_, *end), dns::load_u16(message_, *end + 2)};
    at_ = *end + 4;
    ++asked_;
    return q;
  }

  struct item : dns::record {
    bool is_answer{false};
    bool is_authority{false};
    bool is_whole{false}; ///< It replaces all others of its name and type.
  };
  /** @brief Reads the next record of the Internet class into @p out; whether there is one. */
  [[nodiscard]] RELOCO_NOINLINE bool next_record(item &out) noexcept {
    while (next_question().has_value()) {
    }
    while (seen_ < records_) {
      const auto r = dns::next_record(message_, at_);
      if (!r.has_value()) {
        stop();
        break;
      }
      static_cast<dns::record &>(out) = *r;
      out.is_answer = seen_ < answers_;
      out.is_authority = !out.is_answer && seen_ < authorities_;
      out.is_whole = (r->of_class & top_bit) != 0;
      ++seen_;
      if ((r->of_class & ~unsigned{top_bit} & 0xFFFFU) == internet) {
        return true;
      }
    }
    return false;
  }

private:
  void stop() noexcept {
    asked_ = questions_;
    seen_ = records_;
  }

  span<const std::byte> message_;
  std::size_t at_{12};
  std::uint32_t records_{0};
  std::uint32_t authorities_{0}; // where they end
  std::uint32_t seen_{0};
  std::uint16_t questions_{0};
  std::uint16_t asked_{0};
  std::uint16_t answers_{0};
  bool is_response_{false};
  bool is_query_{false};
};

/** @brief The address in an A or AAAA record; nothing if it has another size. */
[[nodiscard]] RELOCO_NOINLINE inline optional<socket_address>
address_of(span<const std::byte> message, const dns::record &r, std::uint32_t scope) noexcept {
  if (r.type == a && r.size == 4) {
    array<std::uint8_t, 4> o{};
    for (std::size_t i = 0; i < o.size(); ++i) {
      o[i] = std::to_integer<std::uint8_t>(message[r.data + i]);
    }
    return socket_address(ipv4_address(o), 0);
  }
  if (r.type == aaaa && r.size == 16) {
    array<std::uint8_t, 16> o{};
    for (std::size_t i = 0; i < o.size(); ++i) {
      o[i] = std::to_integer<std::uint8_t>(message[r.data + i]);
    }
    const bool link_local = o[0] == 0xFE && (o[1] & 0xC0U) == 0x80U; // good on this interface only
    return socket_address(ipv6_address(o), 0, link_local ? scope : 0);
  }
  return nullopt;
}
/** @brief The same address, whatever the port and the interface. */
[[nodiscard]] RELOCO_NOINLINE inline bool same_host(const socket_address &x, const socket_address &y) noexcept {
  return x.is_ipv4() == y.is_ipv4() && (x.is_ipv4() ? x.ipv4() == y.ipv4() : x.ipv6() == y.ipv6());
}

/** @brief Whether that is the address in the record. */
[[nodiscard]] RELOCO_NOINLINE inline bool has_address(span<const std::byte> message, const dns::record &r,
                                                      const socket_address &address) noexcept {
  const auto its = address_of(message, r, 0);
  return its.has_value() && same_host(*its, address);
}

[[nodiscard]] inline instant earlier(const instant &x, const instant &y) noexcept { return y < x ? y : x; }
inline void lower(optional<instant> &to, const instant &t) noexcept {
  if (!to.has_value() || t < *to) {
    to = t;
  }
}
/** @brief A time to live, which others choose, within reason. */
[[nodiscard]] inline duration life_of(std::uint32_t seconds) noexcept {
  return duration::from_secs(seconds == 0 ? 1U : std::min(seconds, 86400U)); // 0: it is gone; a second later here
}

} // namespace detail

/**
 * @brief Offers a host name and services; see the file comment. It refers to the host, the services and their texts,
 * which must outlive it.
 */
class RELOCO_POINTER responder {
public:
  responder(host h RELOCO_LIFETIMEBOUND, span<const service> services RELOCO_LIFETIMEBOUND) noexcept
      : host_(h), services_(services) {}

  /** @brief Begins to ask whether the names are free. `invalid_argument` if a name, a type or a text is not possible,
   * or there are too many services. @p random need not be secret. */
  [[nodiscard]] result<void> start(instant now, std::uint64_t random) noexcept {
    if (!is_valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    random_ = random;
    number_.as_span().fill(1);
    pending_.as_span().fill(0);
    announcements_ = 0;
    const duration wait = some_millis(0, 250);
    probe_again(now + wait);
    return {};
  }

  /** @brief Reads a message from @p sender. If it wants an answer for itself, that is written to @p out; its size. */
  [[nodiscard]] std::size_t receive(span<const std::byte> message, const socket_address &sender, instant now,
                                    span<std::byte> out) noexcept {
    if (phase_ == phase::off) {
      return 0;
    }
    const detail::reader m(message);
    if (m.is_response()) {
      if (sender.port() == port) {
        look_for_conflicts(m, now);
      }
      return 0;
    }
    if (!m.is_query()) {
      return 0;
    }
    if (phase_ == phase::probing) {
      give_way(m, now);
      return 0;
    }
    return phase_ == phase::running ? take_questions(m, sender, now, out) : 0;
  }

  /** @brief Writes what is to be sent to the group now; its size, or 0. Call it again until then. */
  [[nodiscard]] std::size_t poll(instant now, span<std::byte> out) noexcept {
    if (phase_ == phase::probing && now >= at_) {
      if (probes_ == 3) {
        phase_ = phase::running;
        announcements_ = 2;
        changed_ = true;
      } else {
        return write_probe(now, out);
      }
    }
    if (phase_ == phase::running && announcements_ != 0 && now >= at_) {
      --announcements_;
      at_ = now + duration::from_secs(1);
      for (std::size_t i = 0; i <= services_.size(); ++i) {
        want(i, all_of(i), now);
      }
    }
    if (phase_ != phase::running && phase_ != phase::leaving) {
      return 0;
    }
    return write_due(now, out);
  }
  /** @brief When to call `poll` next; nothing if only a message can change something. */
  [[nodiscard]] optional<instant> deadline() const noexcept {
    optional<instant> out;
    if (phase_ == phase::probing || (phase_ == phase::running && announcements_ != 0) || phase_ == phase::leaving) {
      out = at_;
    }
    for (std::size_t i = 0; i <= services_.size() && phase_ == phase::running; ++i) {
      if (pending_[i] != 0) {
        detail::lower(out, due_[i]);
      }
    }
    return out;
  }

  /** @brief Says goodbye with the next `poll`; then it is `finished`. */
  void leave(instant now) noexcept {
    if (phase_ != phase::running) {
      phase_ = phase::off; // nobody knows of it
      return;
    }
    phase_ = phase::leaving;
    at_ = now;
    for (std::size_t i = 0; i <= services_.size(); ++i) {
      pending_[i] = static_cast<std::uint8_t>(all_of(i) & ~every_type_bit);
      due_[i] = now;
    }
  }
  [[nodiscard]] bool finished() const noexcept { return phase_ == phase::off; }

  /** @brief Whether the names are its own by now. */
  [[nodiscard]] bool is_ready() const noexcept { return phase_ == phase::running; }
  /** @brief Whether that, or a name, changed since this was called before. */
  [[nodiscard]] bool take_change() noexcept {
    const bool was = changed_;
    changed_ = false;
    return was;
  }
  /** @brief The name that service @p i has, written to @p out, which has 63 bytes at least. */
  [[nodiscard]] string_view instance_name(std::size_t i,
                                          span<char> out RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
    return text_of(instance_labels(i), out);
  }
  /** @brief The same for the host, without `.local`. */
  [[nodiscard]] string_view host_name(span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    return text_of(host_labels(), out);
  }

private:
  enum class phase : std::uint8_t { off, probing, running, leaving };
  enum class lives : std::uint8_t { usual, none, brief };
  // What there is about a service; item 0 is the host, service i is item i + 1.
  static constexpr std::uint8_t ptr_bit = 1;
  static constexpr std::uint8_t srv_bit = 2;
  static constexpr std::uint8_t txt_bit = 4;
  static constexpr std::uint8_t every_type_bit = 8;
  static constexpr std::uint8_t address_bit = 16;
  using bits = array<std::uint8_t, max_services + 1>;

  [[nodiscard]] static string_view text_of(const detail::name &n, span<char> out RELOCO_LIFETIMEBOUND) noexcept {
    const string_view l = n.label(0);
    const span<const char> tail = n.tail();
    out.first(l.size()).copy_from(span<const char>(l));
    out.subspan(l.size(), tail.size()).copy_from(tail);
    return string_view(out.first(l.size() + tail.size()));
  }
  [[nodiscard]] bool is_valid() const noexcept {
    bool good = detail::is_label(host_.name) && host_.name.find('.') == string_view::npos &&
                services_.size() <= max_services && host_.addresses.size() <= 8;
    for (const service &s : services_) {
      good = good && detail::is_label(s.instance) && detail::name::is_type(s.type);
      std::size_t size = 0;
      for (const string_view t : s.text) {
        good = good && !t.empty() && t.size() <= 255;
        size += t.size() + 1;
      }
      good = good && size <= 900; // so that it fits into a message with all the rest
    }
    return good;
  }
  [[nodiscard]] static constexpr std::uint8_t all_of(std::size_t i) noexcept {
    return i == 0 ? address_bit : static_cast<std::uint8_t>(ptr_bit | srv_bit | txt_bit | every_type_bit);
  }
  [[nodiscard]] duration some_millis(std::uint64_t from, std::uint64_t to) noexcept {
    random_ = splitmix64(random_).next();
    return duration::from_millis(from + random_ % (to - from + 1));
  }

  [[nodiscard]] detail::name host_labels() const noexcept { return {host_.name, {}, number_[0]}; }
  [[nodiscard]] detail::name instance_labels(std::size_t i) const noexcept {
    return {services_[i].instance, services_[i].type, number_[i + 1]};
  }
  [[nodiscard]] detail::name type_labels(std::size_t i) const noexcept { return {{}, services_[i].type}; }
  [[nodiscard]] detail::name labels_of(std::size_t item) const noexcept {
    return item == 0 ? host_labels() : instance_labels(item - 1);
  }

  /** @brief The records whose time has come. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t write_due(instant now, span<std::byte> out) noexcept {
    bits due{};
    for (std::size_t i = 0; i <= services_.size(); ++i) {
      due[i] = now >= due_[i] ? pending_[i] : std::uint8_t{0};
    }
    detail::writer w(out, names_);
    const bits before = due;
    write_answers(w, due, phase_ == phase::leaving ? lives::none : lives::usual);
    for (std::size_t i = 0; i <= services_.size(); ++i) {
      const auto sent = static_cast<std::uint8_t>(before[i] & ~due[i]);
      if (sent != 0) {
        pending_[i] = static_cast<std::uint8_t>(pending_[i] & ~sent);
        sent_[i] = now;
        was_sent_[i] = true;
      }
    }
    const std::size_t size = w.finish();
    if (size == 0 && phase_ == phase::leaving) {
      phase_ = phase::off;
      changed_ = true;
    }
    return size;
  }

  // ---- having a name for itself ----

  void probe_again(instant at) noexcept {
    phase_ = phase::probing;
    probes_ = 0;
    probed_ = 0;
    at_ = at;
  }
  /** @brief Asks for the names, with what they are going to be. They may need several messages. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t write_probe(instant now, span<std::byte> out) noexcept {
    std::size_t end = services_.size() + 1;
    for (; end > probed_; --end) {
      const std::size_t size = write_items(end, out);
      if (size != 0) {
        probed_ = end;
        if (end == services_.size() + 1) {
          probed_ = 0;
          ++probes_;
          at_ = now + duration::from_millis(250);
        }
        return size;
      }
    }
    phase_ = phase::off; // no room for a single one
    return 0;
  }
  /** @brief The question for the items from probed_ to @p end; its size, 0 if there is not enough room. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t write_items(std::size_t end, span<std::byte> out) noexcept {
    detail::writer w(out, names_, false);
    for (std::size_t i = probed_; i < end; ++i) {
      ask_for_name(w, i);
    }
    for (std::size_t i = probed_; i < end; ++i) {
      if (i == 0) {
        write_addresses(w, detail::writer::authorities, detail::internet, detail::short_life);
      } else {
        write_srv(w, detail::writer::authorities, i - 1, detail::internet, detail::short_life);
      }
    }
    return w.finish();
  }
  RELOCO_NOINLINE void ask_for_name(detail::writer &w, std::size_t i) const noexcept {
    w.question(labels_of(i), detail::any, detail::internet | detail::top_bit);
  }

  /** @brief Someone else has one of the names. */
  RELOCO_NOINLINE void look_for_conflicts(const detail::reader &message, instant now) noexcept {
    detail::reader m = message;
    detail::reader::item r;
    while (m.next_record(r)) {
      if (r.time_to_live == 0) {
        continue;
      }
      for (std::size_t i = 0; i <= services_.size(); ++i) {
        const auto ours = is_ours(m.bytes(), r, i);
        if (!ours.has_value() || *ours) {
          continue;
        }
        if (phase_ == phase::probing) {
          if (number_[i] < 250) {
            ++number_[i];
          }
          ++conflicts_;
          changed_ = true;
        }
        // While it was in use, it may be an old record that someone remembered: ask first.
        const duration wait = conflicts_ > 15 ? duration::from_secs(5) : some_millis(0, 250);
        probe_again(now + wait);
        return;
      }
    }
  }
  /** @brief Whether the record says the same about item @p i as we do; nothing if it is about something else. */
  [[nodiscard]] RELOCO_NOINLINE optional<bool> is_ours(span<const std::byte> message, const detail::dns::record &r,
                                                       std::size_t i) const noexcept {
    const int order = compare(message, r, i);
    return order == unrelated ? optional<bool>() : optional<bool>(order == 0);
  }
  static constexpr int unrelated = 2;
  /** @brief How the record of another one compares to the nearest of ours: -1 it comes first, 0 the same, 1 later. */
  [[nodiscard]] RELOCO_NOINLINE int compare(span<const std::byte> message, const detail::dns::record &r,
                                            std::size_t i) const noexcept {
    if (!detail::is_name(message, r.name, labels_of(i))) {
      return unrelated;
    }
    return i == 0 ? compare_address(message, r) : compare_srv(message, r, services_[i - 1]);
  }
  [[nodiscard]] int compare_address(span<const std::byte> message, const detail::dns::record &r) const noexcept {
    const auto address = detail::address_of(message, r, 0);
    if (!address.has_value() || host_.addresses.empty()) {
      return unrelated;
    }
    int out = 1;
    for (const socket_address &ours : host_.addresses) {
      if (detail::same_host(ours, *address)) {
        return 0;
      }
      if (address->is_ipv4() != ours.is_ipv4()) {
        out = address->is_ipv4() ? -1 : out; // A comes before AAAA
      } else if (is_before(*address, ours)) {
        out = -1;
      }
    }
    return out;
  }
  [[nodiscard]] static bool is_before(const socket_address &x, const socket_address &y) noexcept {
    if (x.is_ipv4()) {
      const auto p = x.ipv4();
      const auto q = y.ipv4();
      return p->octets().as_span().compare(q->octets().as_span()) < 0;
    }
    const auto p = x.ipv6();
    const auto q = y.ipv6();
    return p->octets().as_span().compare(q->octets().as_span()) < 0;
  }
  [[nodiscard]] int compare_srv(span<const std::byte> message, const detail::dns::record &r,
                                const service &s) const noexcept {
    if (r.type != detail::srv || r.size < 7) {
      return r.type == detail::srv ? unrelated : (r.type < detail::srv && r.type != detail::txt ? -1 : unrelated);
    }
    const array<std::byte, 6> ours{std::byte{0},
                                   std::byte{0},
                                   std::byte{0},
                                   std::byte{0},
                                   static_cast<std::byte>(s.port >> 8U),
                                   static_cast<std::byte>(s.port & 0xFFU)};
    if (const int c = message.subspan(r.data, 6).compare(ours.as_span()); c != 0) {
      return c;
    }
    return compare_name(message, r.data + 6, host_labels());
  }
  /** @brief How the name at @p at compares to ours. */
  [[nodiscard]] RELOCO_NOINLINE static int compare_name(span<const std::byte> message, std::size_t at,
                                                        const detail::name &target) noexcept {
    detail::dns::name_cursor cursor(message, at);
    for (std::size_t i = 0; i < target.count(); ++i) {
      const auto theirs = cursor.next();
      if (!theirs.has_value()) {
        return unrelated;
      }
      if (theirs->size() != target.size(i)) {
        return theirs->size() < target.size(i) ? -1 : 1;
      }
      if (!target.is(i, *theirs)) {
        const string_view l = target.label(i);
        const int c = theirs->first(l.size()).compare(l.as_bytes());
        return c != 0 ? c : theirs->subspan(l.size()).compare(target.tail(i).as_bytes());
      }
    }
    const auto end = cursor.next();
    return end.has_value() && end->empty() ? 0 : 1;
  }

  /** @brief Another one asks for the same name at the same time: who has the later record goes on. */
  RELOCO_NOINLINE void give_way(const detail::reader &message, instant now) noexcept {
    for (std::size_t i = 0; i <= services_.size(); ++i) {
      bool later = false;
      bool others = false;
      detail::reader m = message;
      detail::reader::item r;
      while (m.next_record(r)) {
        const int c = r.is_authority ? compare(m.bytes(), r, i) : unrelated;
        later = later || c == 1;
        others = others || c == 0 || c == -1;
      }
      if (later && !others) {
        probe_again(now + duration::from_secs(1));
        return;
      }
    }
  }

  // ---- answers ----

  /** @brief Notes that these are to be sent to the group: not at once more than once in a second. */
  void want(std::size_t i, std::uint8_t what, instant at) noexcept {
    if (what == 0) {
      return;
    }
    const instant after = was_sent_[i] ? sent_[i] + duration::from_secs(1) : at;
    const instant due = after < at ? at : after;
    due_[i] = pending_[i] == 0 ? due : detail::earlier(due_[i], due);
    pending_[i] = static_cast<std::uint8_t>(pending_[i] | what);
  }

  RELOCO_NOINLINE void read_questions(const detail::reader &message, bool simple, bits &group,
                                      bits &alone) const noexcept {
    detail::reader m = message;
    for (auto q = m.next_question(); q.has_value(); q = m.next_question()) {
      if (q->is_internet()) {
        add_wanted(m.bytes(), *q, simple || (q->of_class & detail::top_bit) != 0 ? alone : group);
      }
    }
  }
  [[nodiscard]] RELOCO_NOINLINE std::size_t take_questions(const detail::reader &message, const socket_address &sender,
                                                           instant now, span<std::byte> out) noexcept {
    bits group{};
    bits alone{};
    const bool simple = sender.port() != port; // a usual DNS client, which does not know about groups
    read_questions(message, simple, group, alone);
    bool shared = false;
    for (std::size_t i = 0; i < services_.size(); ++i) {
      if (is_known(message, i)) {
        group[i + 1] = static_cast<std::uint8_t>(group[i + 1] & ~ptr_bit);
        alone[i + 1] = static_cast<std::uint8_t>(alone[i + 1] & ~ptr_bit);
        if (message.questions() == 0) { // the rest of what someone knows who asked before
          pending_[i + 1] = static_cast<std::uint8_t>(pending_[i + 1] & ~ptr_bit);
        }
      }
      shared = shared || (group[i + 1] & (ptr_bit | every_type_bit)) != 0;
    }
    // Others may answer, too: not all at once.
    const instant at = message.is_truncated() ? now + some_millis(400, 500) : shared ? now + some_millis(20, 120) : now;
    for (std::size_t i = 0; i <= services_.size(); ++i) {
      want(i, group[i], at);
    }
    return answer_one(message, alone, simple, out);
  }
  /** @brief The answer for who asked alone. */
  [[nodiscard]] RELOCO_NOINLINE std::size_t answer_one(const detail::reader &message, bits &alone, bool simple,
                                                       span<std::byte> out) noexcept {
    detail::writer w(out, names_, true, simple ? message.id() : std::uint16_t{0});
    if (simple) {
      repeat_questions(w, message);
      if (!w.good()) {
        return 0;
      }
    }
    const bits before = alone;
    write_answers(w, alone, simple ? lives::brief : lives::usual);
    return before == alone ? 0 : w.finish();
  }
  RELOCO_NOINLINE static void repeat_questions(detail::writer &w, const detail::reader &message) noexcept {
    detail::reader m = message;
    for (auto q = m.next_question(); q.has_value() && w.good(); q = m.next_question()) {
      w.question(m.bytes(), q->name);
    }
  }
  RELOCO_NOINLINE void add_wanted(span<const std::byte> message, const detail::reader::question &q,
                                  bits &to) const noexcept {
    if ((q.wants(detail::a) || q.wants(detail::aaaa)) && detail::is_name(message, q.name, host_labels()) &&
        !host_.addresses.empty()) {
      to[0] = address_bit;
    }
    const bool types = q.wants(detail::ptr) && detail::is_name(message, q.name, detail::every_type());
    for (std::size_t i = 0; i < services_.size(); ++i) {
      std::uint8_t what = types ? every_type_bit : std::uint8_t{0};
      if (q.wants(detail::ptr) && detail::is_name(message, q.name, type_labels(i))) {
        what = static_cast<std::uint8_t>(what | ptr_bit);
      }
      if ((q.wants(detail::srv) || q.wants(detail::txt)) && detail::is_name(message, q.name, instance_labels(i))) {
        what = static_cast<std::uint8_t>(what | (q.wants(detail::srv) ? srv_bit : 0) |
                                         (q.wants(detail::txt) ? txt_bit : 0));
      }
      to[i + 1] = static_cast<std::uint8_t>(to[i + 1] | what);
    }
  }
  /** @brief Whether the record leads from the type of service @p i to its name. */
  [[nodiscard]] RELOCO_NOINLINE bool is_pointer(span<const std::byte> message, const detail::dns::record &r,
                                                std::size_t i) const noexcept {
    return detail::is_name(message, r.name, type_labels(i)) && detail::is_name(message, r.data, instance_labels(i));
  }
  /** @brief Whether who asks knows service @p i already, for long enough. */
  [[nodiscard]] RELOCO_NOINLINE bool is_known(const detail::reader &message, std::size_t i) const noexcept {
    detail::reader m = message;
    detail::reader::item r;
    while (m.next_record(r)) {
      if (r.is_answer && r.type == detail::ptr && r.time_to_live >= detail::long_life / 2 &&
          is_pointer(m.bytes(), r, i)) {
        return true;
      }
    }
    return false;
  }

  /** @brief Writes these records, and removes them from @p what, as far as there is room; then what those who ask will
   * want to know next. */
  RELOCO_NOINLINE void write_answers(detail::writer &w, bits &what, lives how) const noexcept {
    bits more{};
    bits written{};
    for (std::size_t i = 0; i <= services_.size(); ++i) {
      for (std::uint8_t bit = 1; bit <= address_bit; bit = static_cast<std::uint8_t>(bit * 2)) {
        if ((what[i] & bit) == 0) {
          continue;
        }
        const detail::writer::mark before = w.here();
        write_one(w, detail::writer::answers, i, bit, how);
        if (!w.good()) {
          w.back_to(before);
          return;
        }
        what[i] = static_cast<std::uint8_t>(what[i] & ~bit);
        written[i] = static_cast<std::uint8_t>(written[i] | bit);
        if (bit == ptr_bit) {
          more[i] = srv_bit | txt_bit;
        }
        if (bit == ptr_bit || bit == srv_bit) {
          more[0] = address_bit;
        }
      }
    }
    if (how == lives::none) {
      return;
    }
    // The host last: it is wanted by all.
    for (std::size_t k = 1; k <= services_.size() + 1; ++k) {
      const std::size_t i = k % (services_.size() + 1);
      for (const std::uint8_t bit : {srv_bit, txt_bit, address_bit}) {
        if ((more[i] & ~written[i] & bit) != 0) {
          const detail::writer::mark before = w.here();
          write_one(w, detail::writer::additional, i, bit, how);
          if (!w.good()) {
            w.back_to(before);
          }
        }
      }
    }
  }
  RELOCO_NOINLINE void write_one(detail::writer &w, detail::writer::section s, std::size_t i, std::uint8_t bit,
                                 lives how) const noexcept {
    const auto life = [how](std::uint32_t usual) noexcept {
      return how == lives::usual ? usual : how == lives::none ? 0U : 10U;
    };
    // A usual DNS client would not know what the top bit means.
    const std::uint16_t whole = how == lives::brief ? detail::internet : detail::internet | detail::top_bit;
    switch (bit) {
    case address_bit:
      write_addresses(w, s, whole, life(detail::short_life));
      break;
    case srv_bit:
      write_srv(w, s, i - 1, whole, life(detail::short_life));
      break;
    case txt_bit:
      w.begin_record(s, instance_labels(i - 1), detail::txt, whole, life(detail::long_life));
      for (const string_view t : services_[i - 1].text) {
        w.put_u8(t.size());
        w.put(t.as_bytes());
      }
      if (services_[i - 1].text.empty()) {
        w.put_u8(0);
      }
      w.end_record();
      break;
    default: {
      const detail::name type = type_labels(i - 1);
      if (bit == ptr_bit) {
        w.begin_record(s, type, detail::ptr, detail::internet, life(detail::long_life));
        w.put_name(instance_labels(i - 1));
      } else {
        w.begin_record(s, detail::every_type(), detail::ptr, detail::internet, life(detail::long_life));
        w.put_name(type);
      }
      w.end_record();
    }
    }
  }
  RELOCO_NOINLINE void write_srv(detail::writer &w, detail::writer::section s, std::size_t i, std::uint16_t of_class,
                                 std::uint32_t life) const noexcept {
    w.begin_record(s, instance_labels(i), detail::srv, of_class, life);
    w.put_u16(0);
    w.put_u16(0);
    w.put_u16(services_[i].port);
    w.put_name(host_labels());
    w.end_record();
  }
  RELOCO_NOINLINE void write_addresses(detail::writer &w, detail::writer::section s, std::uint16_t of_class,
                                       std::uint32_t life) const noexcept {
    const detail::name n = host_labels();
    for (const socket_address &address : host_.addresses) {
      w.begin_record(s, n, address.is_ipv4() ? detail::a : detail::aaaa, of_class, life);
      if (address.is_ipv4()) {
        const auto v4 = address.ipv4();
        for (const std::uint8_t o : v4->octets()) {
          w.put_u8(o);
        }
      } else {
        const auto v6 = address.ipv6();
        for (const std::uint8_t o : v6->octets()) {
          w.put_u8(o);
        }
      }
      w.end_record();
    }
  }

  host host_;
  span<const service> services_;
  std::uint64_t random_{0};
  phase phase_{phase::off};
  std::uint8_t probes_{0};        // of three
  std::uint8_t announcements_{0}; // left
  bool changed_{false};
  unsigned conflicts_{0};
  std::size_t probed_{0}; // items asked for in this round
  instant at_{};          // of the next probe or announcement
  bits number_{};         // in the name
  bits pending_{};        // to be sent to the group
  array<bool, max_services + 1> was_sent_{};
  array<instant, max_services + 1> due_{};
  array<instant, max_services + 1> sent_{};
  detail::writer::name_table names_{}; // of the message that is written
};

namespace detail {
/** @brief Something that was heard, and when to ask again. */
class lifetime {
public:
  [[nodiscard]] bool is_known() const noexcept { return known_; }
  /** @brief To be asked for from @p now on, less and less often. */
  void begin(instant now) noexcept {
    known_ = false;
    ask_ = now;
    step_ = duration::from_secs(1);
  }
  void hear(instant now, std::uint32_t seconds) noexcept {
    const duration life = life_of(seconds);
    known_ = true;
    end_ = now + life;
    step_ = duration::from_millis(life.as_millis() / 20);
    ask_ = seconds == 0 ? end_ : now + step_.saturating_mul(16); // at 80%, 85%...
  }
  [[nodiscard]] bool is_due(instant now) const noexcept { return now >= ask_ && !(known_ && now >= end_); }
  [[nodiscard]] bool is_over(instant now) const noexcept { return known_ && now >= end_; }
  void asked(instant now) noexcept {
    ask_ = now + step_;
    if (!known_) {
      step_ = std::min(step_.saturating_mul(2), duration::from_mins(60));
    }
  }
  /** @brief When something happens to it. */
  [[nodiscard]] instant next() const noexcept { return known_ ? earlier(ask_, end_) : ask_; }
  /** @brief Whether more than half of a long life is left, so that nobody has to say it again. */
  [[nodiscard]] bool is_fresh(instant now) const noexcept {
    return known_ && now + duration::from_secs(long_life / 2) < end_;
  }
  [[nodiscard]] std::uint32_t left(instant now) const noexcept {
    return now < end_ ? static_cast<std::uint32_t>((end_ - now).as_secs()) : 0;
  }

private:
  bool known_{false};
  instant ask_{};
  instant end_{};
  duration step_{};
};

/** @brief Addresses of a host, as they are heard. */
class RELOCO_OWNER address_list {
public:
  [[nodiscard]] span<const socket_address> all() const noexcept RELOCO_LIFETIMEBOUND { return list_; }
  void clear() noexcept { list_.clear(); }

  /** @brief Reads the records about @p n from a message; whether that changed the list. */
  [[nodiscard]] bool read(const reader &message, const name &n, std::uint32_t scope, instant now,
                          lifetime &life) noexcept {
    bool changed = false;
    bool whole4 = false;
    bool whole6 = false;
    reader m = message;
    reader::item r;
    while (m.next_record(r)) {
      if ((r.type != a && r.type != aaaa) || !is_name(m.bytes(), r.name, n)) {
        continue;
      }
      changed = take(m.bytes(), r, scope) || changed;
      if (r.time_to_live != 0) {
        (r.type == a ? whole4 : whole6) |= r.is_whole;
        life.hear(now, r.time_to_live);
      }
    }
    for (std::size_t i = list_.size(); i != 0; --i) { // what is not in a whole set is gone
      if ((list_[i - 1].is_ipv4() ? whole4 : whole6) && !is_in(message, n, list_[i - 1])) {
        changed = list_.try_erase_at(i - 1).has_value() || changed;
      }
    }
    if (list_.empty() && life.is_known()) {
      life.begin(now);
    }
    return changed;
  }

private:
  /** @brief Adds the address in the record, or removes it if it is gone; whether that changed the list. */
  [[nodiscard]] RELOCO_NOINLINE bool take(span<const std::byte> message, const dns::record &r,
                                          std::uint32_t scope) noexcept {
    const auto address = address_of(message, r, scope);
    return address.has_value() && (r.time_to_live == 0 ? remove(*address) : add(*address));
  }
  [[nodiscard]] RELOCO_NOINLINE bool add(const socket_address &address) noexcept {
    for (const socket_address &known : list_) {
      if (same_host(known, address)) {
        return false;
      }
    }
    return list_.size() < list_.capacity() && list_.try_push_back(address).has_value();
  }
  [[nodiscard]] RELOCO_NOINLINE bool remove(const socket_address &address) noexcept {
    for (std::size_t i = 0; i < list_.size(); ++i) {
      if (same_host(list_[i], address)) {
        return list_.try_erase_at(i).has_value();
      }
    }
    return false;
  }
  [[nodiscard]] RELOCO_NOINLINE static bool is_in(const reader &message, const name &n,
                                                  const socket_address &address) noexcept {
    reader m = message;
    reader::item r;
    while (m.next_record(r)) {
      if (r.time_to_live != 0 && has_address(m.bytes(), r, address) && is_name(m.bytes(), r.name, n)) {
        return true;
      }
    }
    return false;
  }

  inline_vector<socket_address, 6> list_{};
};

/** @brief A label that was read. */
class label_text {
public:
  void assign(span<const std::byte> bytes) noexcept {
    size_ = static_cast<std::uint8_t>(std::min(bytes.size(), text_.size()));
    text_.as_span().first(size_).copy_from(bytes.first(size_));
  }
  [[nodiscard]] span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return text_.as_span().first(size_);
  }
  [[nodiscard]] string_view view() const noexcept RELOCO_LIFETIMEBOUND { return string_view::from_bytes(bytes()); }

private:
  array<std::byte, 63> text_{};
  std::uint8_t size_{0};
};
} // namespace detail

/** @brief A service that a `browser` found. */
class found_service {
public:
  /** @brief What people call it: any bytes, which should be UTF-8. */
  [[nodiscard]] string_view instance() const noexcept RELOCO_LIFETIMEBOUND { return instance_.view(); }
  /** @brief Whether it is known where it is: the port and an address. */
  [[nodiscard]] bool is_ready() const noexcept { return used_ && srv_.is_known() && !addresses_.all().empty(); }
  /** @brief The host, without `.local`. */
  [[nodiscard]] string_view host() const noexcept RELOCO_LIFETIMEBOUND { return host_.view(); }
  [[nodiscard]] std::size_t addresses() const noexcept { return addresses_.all().size(); }
  /** @brief Where to connect: @p i is less than `addresses()`. */
  [[nodiscard]] socket_address address(std::size_t i) const noexcept {
    const auto all = addresses_.all();
    const socket_address &at = all[i];
    if (at.is_ipv4()) {
      const auto v4 = at.ipv4();
      return socket_address(*v4, port_);
    }
    const auto v6 = at.ipv6();
    return socket_address(*v6, port_, at.scope());
  }
  /** @brief The value of @p key in the text; empty if there is only the key, nothing if there is not even that. */
  [[nodiscard]] optional<string_view> text(string_view key) const noexcept RELOCO_LIFETIMEBOUND {
    span<const std::byte> left = text_.as_span().first(text_size_);
    while (!left.empty()) {
      const auto size = std::to_integer<std::size_t>(left[0]);
      if (size > left.size() - 1) {
        break;
      }
      const string_view item = string_view::from_bytes(left.subspan(1, size));
      const string_view name = item.substr(0, std::min(item.find('='), item.size()));
      if (!name.empty() && detail::dns::same_text(name.as_bytes(), key.as_bytes())) {
        return item.substr(std::min(name.size() + 1, item.size()));
      }
      left = left.subspan(1 + size);
    }
    return nullopt;
  }

private:
  friend class browser;

  detail::label_text instance_{};
  detail::label_text host_{};
  std::uint16_t port_{0};
  std::uint16_t text_size_{0};
  bool used_{false};
  detail::lifetime ptr_{};
  detail::lifetime srv_{};
  detail::lifetime txt_{};
  detail::lifetime address_{};
  detail::address_list addresses_{};
  array<std::byte, 256> text_{}; // as in the record; items that do not fit are left out
};

/** @brief Finds services of a type; see the file comment. */
class RELOCO_POINTER browser {
public:
  /** @brief @p type is such as `_http._tcp`. When there are more services than @p room, the others are not found. */
  browser(string_view type RELOCO_LIFETIMEBOUND, span<found_service> room RELOCO_LIFETIMEBOUND) noexcept
      : type_(type), room_(room) {}

  /** @brief Begins to ask. `invalid_argument` if there cannot be such a type. */
  [[nodiscard]] result<void> start(instant now, std::uint64_t random) noexcept {
    if (!detail::name::is_type(type_)) {
      return reloco::unexpected(error::invalid_argument);
    }
    for (found_service &s : room_) {
      s.used_ = false;
    }
    used_ = 0;
    running_ = true;
    all_.begin(now + duration::from_millis(20 + random % 101));
    return {};
  }

  /** @brief Reads a message. It never has an answer: 0. */
  [[nodiscard]] std::size_t receive(span<const std::byte> message, const socket_address &sender, instant now,
                                    span<std::byte> /*out*/) noexcept {
    const detail::reader m(message);
    if (running_ && m.is_response() && sender.port() == port) {
      read_instances(m, now);
      for (std::size_t i = 0; i < used_; ++i) {
        read_about(m, sender, now, room_[i]);
      }
    }
    return 0;
  }

  /** @brief Forgets what is over, and writes questions; their size, or 0. */
  [[nodiscard]] std::size_t poll(instant now, span<std::byte> out) noexcept {
    if (!running_) {
      return 0;
    }
    const bool ask = forget_old(now);
    detail::writer w(out, names_, false);
    if (ask) {
      ask_for_type(w);
      all_.asked(now);
    }
    for (std::size_t i = 0; i < used_; ++i) {
      ask_about(w, room_[i], now);
    }
    if (ask) {
      write_known(w, now);
    }
    return w.finish();
  }
  [[nodiscard]] optional<instant> deadline() const noexcept {
    optional<instant> out;
    if (running_) {
      out = all_.next();
      for (std::size_t i = 0; i < used_; ++i) {
        const found_service &s = room_[i];
        detail::lower(out, s.ptr_.next());
        detail::lower(out, s.srv_.next());
        detail::lower(out, s.txt_.next());
        if (s.srv_.is_known()) {
          detail::lower(out, s.address_.next());
        }
      }
    }
    return out;
  }

  void leave(instant /*now*/) noexcept { running_ = false; }
  [[nodiscard]] bool finished() const noexcept { return !running_; }

  /** @brief What is there, in no order. Not all of it `is_ready`. */
  [[nodiscard]] span<const found_service> services() const noexcept RELOCO_LIFETIMEBOUND { return room_.first(used_); }
  /** @brief Whether anything of that changed since this was called before. */
  [[nodiscard]] bool take_change() noexcept {
    const bool was = changed_;
    changed_ = false;
    return was;
  }

private:
  [[nodiscard]] static detail::name labels_of(const detail::label_text &instance RELOCO_LIFETIMEBOUND,
                                              string_view type RELOCO_LIFETIMEBOUND) noexcept {
    return {instance.view(), type};
  }
  [[nodiscard]] static detail::name host_labels(const detail::label_text &host RELOCO_LIFETIMEBOUND) noexcept {
    return {host.view(), {}};
  }
  void remove(std::size_t i) noexcept {
    --used_;
    if (i != used_) {
      room_[i] = std::move(room_[used_]);
    }
    changed_ = true;
  }

  /** @brief Forgets what is over; whether to ask for all of them. */
  [[nodiscard]] RELOCO_NOINLINE bool forget_old(instant now) noexcept {
    bool ask = all_.is_due(now);
    for (std::size_t i = used_; i != 0; --i) {
      found_service &s = room_[i - 1];
      if (s.ptr_.is_over(now)) {
        remove(i - 1);
        continue;
      }
      if (s.srv_.is_over(now)) {
        s.srv_.begin(now);
        changed_ = true;
      }
      if (s.address_.is_over(now)) {
        s.addresses_.clear();
        s.address_.begin(now);
        changed_ = true;
      }
      if (s.txt_.is_over(now)) {
        s.txt_.begin(now);
      }
      if (s.ptr_.is_due(now)) {
        s.ptr_.asked(now);
        ask = true;
      }
    }
    return ask;
  }
  RELOCO_NOINLINE void ask_for_type(detail::writer &w) const noexcept {
    w.question(detail::name({}, type_), detail::ptr, detail::internet);
  }

  RELOCO_NOINLINE void read_instances(const detail::reader &message, instant now) noexcept {
    const detail::name type({}, type_);
    detail::reader m = message;
    detail::reader::item r;
    while (m.next_record(r)) {
      if (r.type != detail::ptr || !detail::is_name(m.bytes(), r.name, type)) {
        continue;
      }
      read_instance(m.bytes(), r, now);
    }
  }
  /** @brief The record is one of an instance of the type. */
  RELOCO_NOINLINE void read_instance(span<const std::byte> message, const detail::dns::record &r,
                                     instant now) noexcept {
    detail::dns::name_cursor c(message, r.data);
    const auto label = c.next();
    if (!label.has_value() || label->empty()) {
      return;
    }
    hear_instance(message, r, *label, now);
  }
  RELOCO_NOINLINE void hear_instance(span<const std::byte> message, const detail::dns::record &r,
                                     span<const std::byte> label, instant now) noexcept {
    std::size_t i = 0;
    while (i < used_ && !detail::dns::same_text(room_[i].instance_.bytes(), label)) {
      ++i;
    }
    if (i == used_) {
      if (r.time_to_live == 0 || used_ == room_.size()) {
        return;
      }
      found_service &s = room_[i];
      s.text_size_ = 0;
      s.host_.assign({});
      s.addresses_.clear();
      s.instance_.assign(label);
      if (!detail::is_name(message, r.data, labels_of(s.instance_, type_))) {
        return; // of another type
      }
      s.used_ = true;
      s.srv_.begin(now);
      s.txt_.begin(now);
      s.address_.begin(now);
      ++used_;
      changed_ = true;
    }
    room_[i].ptr_.hear(now, r.time_to_live);
  }
  RELOCO_NOINLINE void read_about(const detail::reader &message, const socket_address &sender, instant now,
                                  found_service &s) noexcept {
    detail::reader m = message;
    detail::reader::item r;
    while (m.next_record(r)) {
      if ((r.type == detail::srv || r.type == detail::txt) && r.time_to_live != 0 && is_about(m.bytes(), r, s)) {
        if (r.type == detail::txt) {
          read_text(m.bytes().subspan(r.data, r.size), s);
          s.txt_.hear(now, r.time_to_live);
        } else if (r.size >= 7) {
          read_place(m.bytes(), r.data, now, s);
          s.srv_.hear(now, r.time_to_live);
        }
      }
    }
    if (s.srv_.is_known()) {
      read_addresses(message, sender.scope(), now, s);
    }
  }
  [[nodiscard]] RELOCO_NOINLINE bool is_about(span<const std::byte> message, const detail::dns::record &r,
                                              const found_service &s) const noexcept {
    return detail::is_name(message, r.name, labels_of(s.instance_, type_));
  }
  RELOCO_NOINLINE void read_addresses(const detail::reader &message, std::uint32_t scope, instant now,
                                      found_service &s) noexcept {
    changed_ = s.addresses_.read(message, host_labels(s.host_), scope, now, s.address_) || changed_;
  }
  RELOCO_NOINLINE void read_text(span<const std::byte> data, found_service &s) noexcept {
    std::size_t size = 0; // whole items only
    while (size < data.size()) {
      const std::size_t next = size + 1 + std::to_integer<std::size_t>(data[size]);
      if (next > data.size() || next > s.text_.size()) {
        break;
      }
      size = next;
    }
    if (!data.first(size).equals(s.text_.as_span().first(s.text_size_))) {
      s.text_.as_span().first(size).copy_from(data.first(size));
      s.text_size_ = static_cast<std::uint16_t>(size);
      changed_ = true;
    }
  }
  RELOCO_NOINLINE void read_place(span<const std::byte> message, std::size_t at, instant now,
                                  found_service &s) noexcept {
    detail::dns::name_cursor c(message, at + 6);
    const auto label = c.next();
    if (!label.has_value()) {
      return;
    }
    const std::uint16_t where = detail::dns::load_u16(message, at + 4);
    const bool same_host = detail::dns::same_text(s.host_.bytes(), *label);
    changed_ = changed_ || !s.srv_.is_known() || !same_host || where != s.port_;
    s.port_ = where;
    if (!same_host) {
      s.host_.assign(*label);
      s.addresses_.clear();
      s.address_.begin(now);
    }
  }

  RELOCO_NOINLINE void ask_about(detail::writer &w, found_service &s, instant now) const noexcept {
    const detail::writer::mark before = w.here();
    const bool srv = s.srv_.is_due(now);
    const bool txt = s.txt_.is_due(now);
    const bool address = s.srv_.is_known() && s.address_.is_due(now);
    if (srv) {
      w.question(labels_of(s.instance_, type_), detail::srv, detail::internet);
    }
    if (txt) {
      w.question(labels_of(s.instance_, type_), detail::txt, detail::internet);
    }
    if (address) {
      w.question(host_labels(s.host_), detail::a, detail::internet);
      w.question(host_labels(s.host_), detail::aaaa, detail::internet);
    }
    if (!w.good()) {
      w.back_to(before); // with the next message
      return;
    }
    if (srv) {
      s.srv_.asked(now);
    }
    if (txt) {
      s.txt_.asked(now);
    }
    if (address) {
      s.address_.asked(now);
    }
  }
  /** @brief Those that need not answer. */
  RELOCO_NOINLINE void write_known(detail::writer &w, instant now) const noexcept {
    const detail::name type({}, type_);
    for (const found_service &s : services()) {
      if (!s.ptr_.is_fresh(now)) {
        continue;
      }
      const detail::writer::mark before = w.here();
      w.begin_record(detail::writer::answers, type, detail::ptr, detail::internet, s.ptr_.left(now));
      w.put_name(labels_of(s.instance_, type_));
      w.end_record();
      if (!w.good()) {
        w.back_to(before);
        break;
      }
    }
  }

  string_view type_;
  span<found_service> room_; // the first used_ of them
  std::size_t used_{0};
  detail::lifetime all_{}; // the question for all of them
  detail::writer::name_table names_{}; // of the message that is written
  bool running_{false};
  bool changed_{false};
};

/** @brief Finds the addresses of `NAME.local`; see the file comment. It asks until `leave`, and is up to date until
 * then. */
class RELOCO_OWNER host_query {
public:
  /** @brief @p name may have `.local` at its end. */
  explicit host_query(string_view name RELOCO_LIFETIMEBOUND) noexcept
      : name_(name.ends_with(".local") ? name.substr(0, name.size() - 6) : name) {}

  [[nodiscard]] result<void> start(instant now, std::uint64_t /*random*/) noexcept {
    if (!detail::is_label(name_) || name_.find('.') != string_view::npos) {
      return reloco::unexpected(error::invalid_argument);
    }
    running_ = true;
    addresses_.clear();
    life_.begin(now);
    return {};
  }
  [[nodiscard]] std::size_t receive(span<const std::byte> message, const socket_address &sender, instant now,
                                    span<std::byte> /*out*/) noexcept {
    const detail::reader m(message);
    if (running_ && m.is_response() && sender.port() == port &&
        addresses_.read(m, detail::name(name_, {}), sender.scope(), now, life_)) {
      changed_ = true;
    }
    return 0;
  }
  [[nodiscard]] std::size_t poll(instant now, span<std::byte> out) noexcept {
    if (!running_) {
      return 0;
    }
    if (life_.is_over(now)) {
      addresses_.clear();
      life_.begin(now);
      changed_ = true;
    }
    if (!life_.is_due(now)) {
      return 0;
    }
    life_.asked(now);
    detail::writer w(out, names_, false);
    w.question(detail::name(name_, {}), detail::a, detail::internet);
    w.question(detail::name(name_, {}), detail::aaaa, detail::internet);
    return w.finish();
  }
  [[nodiscard]] optional<instant> deadline() const noexcept {
    return running_ ? optional<instant>(life_.next()) : optional<instant>();
  }
  void leave(instant /*now*/) noexcept { running_ = false; }
  [[nodiscard]] bool finished() const noexcept { return !running_; }

  /** @brief The addresses, with port 0. */
  [[nodiscard]] span<const socket_address> addresses() const noexcept RELOCO_LIFETIMEBOUND { return addresses_.all(); }
  [[nodiscard]] bool take_change() noexcept {
    const bool was = changed_;
    changed_ = false;
    return was;
  }

private:
  string_view name_;
  detail::address_list addresses_{};
  detail::lifetime life_{};
  detail::writer::name_table names_{}; // of the message that is written
  bool running_{false};
  bool changed_{false};
};

} // namespace reloco::net::mdns
