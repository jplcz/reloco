// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dns.hpp
 * @brief The messages of DNS that find the addresses of a name, and the settings for it, without any I/O. The lookup on
 * a reactor is `io/dns.hpp`.
 *
 * @code
 * reloco::array<std::byte, dns::max_query> query;
 * auto n = dns::write_query(query.as_span(), id, "example.org", dns::record_type::a);
 * // send query.first(*n), receive a message
 * const auto keep = [&](const net::socket_address &a) noexcept { return found.try_push_back(a); };
 * auto answer = dns::read_response(message, query.as_span().first(*n), 443, keep);
 * @endcode
 *
 * `read_response` checks that the message answers that very query, so that others are easily ignored, and follows
 * aliases (CNAME) in it. A message may be anything: nothing in it leads out of its bounds or around in circles.
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../function_ref.hpp"
#include "../inline_vector.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "address.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::net::dns {

enum class record_type : std::uint16_t { a = 1, aaaa = 28 };

/** @brief The longest name, as text without a dot at the end. */
inline constexpr std::size_t max_name = 253;
/** @brief The longest query. */
inline constexpr std::size_t max_query = 12 + max_name + 2 + 4;

enum class response_status : std::uint8_t {
  good,          ///< The name exists; it may still have no address of this type.
  no_such_name,  ///< It does not (NXDOMAIN).
  server_failed, ///< The server cannot say.
};

/** @brief What a response says. */
struct response {
  response_status status{response_status::good};
  bool truncated{false};      ///< There is more: ask again over TCP.
  std::size_t addresses{0};   ///< How many the callback got.
  std::uint32_t time_to_live; ///< For how many seconds they are good.
};

namespace detail {

[[nodiscard]] constexpr std::uint16_t load_u16(span<const std::byte> m, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(m[at]) << 8U | std::to_integer<unsigned>(m[at + 1U]));
}
constexpr void store_u16(span<std::byte> m, std::size_t at, std::uint16_t v) noexcept {
  m[at] = static_cast<std::byte>(v >> 8U);
  m[at + 1U] = static_cast<std::byte>(v & 0xFFU);
}

/** @brief Writes the size of the label from @p size_at to @p at in front of it, and begins the next one; false if it is
 * no label. */
[[nodiscard]] inline bool end_label(span<std::byte> out, std::size_t &size_at, std::size_t &at) noexcept {
  const std::size_t size = at - size_at - 1U;
  out[size_at] = static_cast<std::byte>(size);
  size_at = at;
  ++at;
  return size != 0 && size < 64;
}
[[nodiscard]] constexpr std::byte lower(std::byte b) noexcept {
  return b >= std::byte{'A'} && b <= std::byte{'Z'} ? b | std::byte{0x20} : b;
}
[[nodiscard]] constexpr bool same_text(span<const std::byte> a, span<const std::byte> b) noexcept {
  bool same = a.size() == b.size();
  for (std::size_t i = 0; same && i < a.size(); ++i) {
    same = lower(a[i]) == lower(b[i]);
  }
  return same;
}

/** @brief Goes through the labels of a name in a message, also where it points back to an earlier one. */
class RELOCO_POINTER name_cursor {
public:
  name_cursor(span<const std::byte> message RELOCO_LIFETIMEBOUND, std::size_t at) noexcept
      : message_(message), at_(at), lowest_(at) {}

  /** @brief The next label, empty at the end; nothing if the name is malformed. */
  [[nodiscard]] optional<span<const std::byte>> next() noexcept {
    while (at_ < message_.size()) {
      const auto size = std::to_integer<std::size_t>(message_[at_]);
      if (size < 64) {
        const std::size_t begin = at_ + 1U;
        if (message_.size() - begin < size) {
          break;
        }
        at_ = begin + size;
        end_ = jumped_ ? end_ : at_;
        return message_.subspan(begin, size);
      }
      if (size < 192 || message_.size() - at_ < 2) {
        break;
      }
      const std::size_t to = load_u16(message_, at_) & 0x3FFFU;
      if (to >= lowest_) { // only ever back, so this ends
        break;
      }
      end_ = jumped_ ? end_ : at_ + 2U;
      jumped_ = true;
      at_ = to;
      lowest_ = to;
    }
    return nullopt;
  }
  /** @brief Where what follows the name begins, once `next` gave its end. */
  [[nodiscard]] std::size_t end() const noexcept { return end_; }

private:
  span<const std::byte> message_;
  std::size_t at_;
  std::size_t lowest_;
  std::size_t end_{0};
  bool jumped_{false};
};

/** @brief The end of the name at @p at; nothing if it is malformed. */
[[nodiscard]] inline optional<std::size_t> after_name(span<const std::byte> message, std::size_t at) noexcept {
  name_cursor c(message, at);
  for (;;) {
    const auto label = c.next();
    if (!label.has_value()) {
      return nullopt;
    }
    if (label->empty()) {
      return c.end();
    }
  }
}
[[nodiscard]] inline bool same_name(span<const std::byte> message, std::size_t a, std::size_t b) noexcept {
  name_cursor x(message, a);
  name_cursor y(message, b);
  for (;;) {
    const auto p = x.next();
    const auto q = y.next();
    if (!p.has_value() || !q.has_value() || !same_text(*p, *q)) {
      return false;
    }
    if (p->empty()) {
      return true;
    }
  }
}

/** @brief One answer of a message. */
struct record {
  std::size_t name{0}; ///< Where its owner's name is.
  std::uint16_t type{0};
  std::uint16_t of_class{0};
  std::uint32_t time_to_live{0};
  std::size_t data{0};
  std::size_t size{0};
};
/** @brief The record at @p at, which becomes the end of it. */
[[nodiscard]] inline optional<record> next_record(span<const std::byte> message, std::size_t &at) noexcept {
  const auto head = after_name(message, at);
  if (!head.has_value() || message.size() - *head < 10) {
    return nullopt;
  }
  record r;
  r.name = at;
  r.type = load_u16(message, *head);
  r.of_class = load_u16(message, *head + 2U);
  r.time_to_live = std::uint32_t{load_u16(message, *head + 4U)} << 16U | load_u16(message, *head + 6U);
  r.size = load_u16(message, *head + 8U);
  r.data = *head + 10U;
  if (message.size() - r.data < r.size) {
    return nullopt;
  }
  at = r.data + r.size;
  return r;
}

} // namespace detail

/** @brief Writes the question for the addresses of @p name; its size. `invalid_argument` if that is no name: letters
 * outside ASCII have to be in Punycode. @p id is a random number. */
[[nodiscard]] inline result<std::size_t> write_query(span<std::byte> out, std::uint16_t id, string_view name,
                                                     record_type type) noexcept {
  if (name.ends_with('.')) {
    name = name.substr(0, name.size() - 1);
  }
  if (name.empty() || name.size() > max_name) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (out.size() < 12 + name.size() + 2 + 4) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const array<std::byte, 12> head{static_cast<std::byte>(id >> 8U),
                                  static_cast<std::byte>(id & 0xFFU),
                                  std::byte{1}, // please look further
                                  std::byte{0},
                                  std::byte{0},
                                  std::byte{1}};
  out.first(head.size()).copy_from(head.as_span());
  std::size_t size_at = head.size();
  std::size_t at = size_at + 1U;
  for (const char c : name) {
    if (c == '.') {
      if (!detail::end_label(out, size_at, at)) {
        return reloco::unexpected(error::invalid_argument);
      }
      continue;
    }
    if (c <= ' ' || c > '~') {
      return reloco::unexpected(error::invalid_argument);
    }
    out[at] = static_cast<std::byte>(c);
    ++at;
  }
  if (!detail::end_label(out, size_at, at)) {
    return reloco::unexpected(error::invalid_argument);
  }
  out[size_at] = std::byte{0};
  detail::store_u16(out, at, static_cast<std::uint16_t>(type));
  detail::store_u16(out, at + 2U, 1); // the Internet
  return at + 4U;
}

/** @brief Fills up the @p size bytes of a query in @p out, so that its length says little about the name (RFC 7830, RFC
 * 8467); its new size, a multiple of @p block. For encrypted connections. `read_response` takes the query without it.
 */
[[nodiscard]] inline result<std::size_t> pad_query(span<std::byte> out, std::size_t size,
                                                   std::size_t block = 128) noexcept {
  // OPT, a record with the root for a name, which holds one option, the padding.
  constexpr array<std::byte, 15> head{std::byte{0}, std::byte{0}, std::byte{41}, std::byte{4}, std::byte{208}};
  RELOCO_ASSERT(size > 16 && size <= max_query && block != 0 && block <= 1024, "dns: not a query of write_query");
  const std::size_t least = size + head.size();
  const std::size_t total = least + (block - 1U) - (least + (block - 1U)) % block;
  if (out.size() < total) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const std::size_t zeros = total - least;
  const span<std::byte> record = out.first(total).subspan(size);
  record.fill(std::byte{0});
  record.first(head.size()).copy_from(head.as_span());
  detail::store_u16(record, 9, static_cast<std::uint16_t>(zeros + 4U));
  detail::store_u16(record, 11, 12); // padding
  detail::store_u16(record, 13, static_cast<std::uint16_t>(zeros));
  detail::store_u16(out, 10, 1); // one additional record
  return total;
}

/**
 * @brief Reads @p message, the answer to @p query, and calls @p each with every address, at @p port. `bad_message` if
 * it is malformed or answers another question; also the first error of @p each.
 */
[[nodiscard]] inline result<response> read_response(span<const std::byte> message, span<const std::byte> query,
                                                    std::uint16_t port,
                                                    function_ref<result<void>(const socket_address &)> each) noexcept {
  RELOCO_ASSERT(query.size() > 16, "dns: not a query of write_query");
  // It has the same id and question, is a response, and to the same kind of request.
  if (message.size() < query.size() || detail::load_u16(message, 0) != detail::load_u16(query, 0) ||
      (message[2] & std::byte{0xF8}) != std::byte{0x80} || detail::load_u16(message, 4) != 1 ||
      !detail::same_text(message.subspan(12, query.size() - 12), query.subspan(12))) {
    return reloco::unexpected(error::bad_message);
  }
  response out{response_status::good, (message[2] & std::byte{2}) != std::byte{0}, 0, ~std::uint32_t{0}};
  const auto code = std::to_integer<unsigned>(message[3] & std::byte{15});
  if (code != 0) {
    out.status = code == 3 ? response_status::no_such_name : response_status::server_failed;
    out.time_to_live = 0;
    return out;
  }
  const std::uint16_t type = detail::load_u16(query, query.size() - 4);
  const std::size_t count = detail::load_u16(message, 6);
  std::size_t wanted = 12; // where the name is whose addresses we want
  // The aliases can be in any order, so go through the answers once for each one, and a last time for the addresses.
  for (int aliases = 0; aliases < 16; ++aliases) {
    std::size_t at = query.size();
    bool alias = false;
    for (std::size_t i = 0; i < count; ++i) {
      const auto r = detail::next_record(message, at);
      if (!r.has_value()) {
        if (out.truncated) {
          break;
        }
        return reloco::unexpected(error::bad_message);
      }
      if (r->of_class != 1 || !detail::same_name(message, r->name, wanted)) {
        continue;
      }
      if (r->type == 5) {
        out.time_to_live = r->time_to_live < out.time_to_live ? r->time_to_live : out.time_to_live;
        wanted = r->data;
        alias = true;
        break;
      }
      if (r->type != type) {
        continue;
      }
      result<void> kept{};
      if (type == static_cast<std::uint16_t>(record_type::a) && r->size == 4) {
        array<std::uint8_t, 4> octets{};
        for (std::size_t k = 0; k < octets.size(); ++k) {
          octets[k] = std::to_integer<std::uint8_t>(message[r->data + k]);
        }
        kept = each(socket_address(ipv4_address(octets), port));
      } else if (type == static_cast<std::uint16_t>(record_type::aaaa) && r->size == 16) {
        array<std::uint8_t, 16> octets{};
        for (std::size_t k = 0; k < octets.size(); ++k) {
          octets[k] = std::to_integer<std::uint8_t>(message[r->data + k]);
        }
        kept = each(socket_address(ipv6_address(octets), port));
      } else {
        return reloco::unexpected(error::bad_message);
      }
      if (!kept) {
        return reloco::unexpected(kept.error());
      }
      ++out.addresses;
      out.time_to_live = r->time_to_live < out.time_to_live ? r->time_to_live : out.time_to_live;
    }
    if (!alias) {
      break;
    }
  }
  return out;
}

/** @brief Whom to ask, and how: `/etc/resolv.conf` and `/etc/hosts`, or whatever a program puts here. */
struct resolver_config {
  inline_vector<socket_address, 3> servers{}; ///< Asked in this order.
  string search{};                            ///< Domains to try behind short names, with spaces between them.
  string hosts{};                             ///< Names known without asking, as in `/etc/hosts`.
  std::size_t dots{1};                        ///< A name with so many is first tried as it is.
  duration timeout{duration::from_secs(5)};   ///< How long to wait for each server.
  std::size_t attempts{2};                    ///< How often each is asked.

  /** @brief From the text of a `resolv.conf`, whose unknown lines are skipped. Without a server in it, one on this
   * machine is asked. */
  [[nodiscard]] static result<resolver_config>
  parse(string_view resolv_conf, allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    result<resolver_config> c;
    c->search = string(alloc);
    c->hosts = string(alloc);
    while (!resolv_conf.empty()) {
      RELOCO_RETURN_IF_ERROR(c->read_line(cut_line(resolv_conf)));
    }
    if (c->servers.empty()) {
      (void)c->servers.try_push_back(socket_address(ipv4_address::loopback(), 53));
    }
    return c;
  }

  /** @brief Calls @p each with the addresses that `hosts` has for @p name, at @p port; how many. */
  [[nodiscard]] result<std::size_t> find_host(string_view name, std::uint16_t port,
                                              function_ref<result<void>(const socket_address &)> each) const noexcept {
    std::size_t found = 0;
    for (string_view text = hosts.view(); !text.empty();) {
      string_view line = cut_line(text);
      const string_view address = cut_word(line);
      for (string_view word = cut_word(line); !word.empty(); word = cut_word(line)) {
        if (word.eq_ignore_ascii_case(name)) {
          if (const auto a = to_address(address, port); a.has_value()) {
            RELOCO_RETURN_IF_ERROR(each(*a));
            ++found;
          }
          break;
        }
      }
    }
    return found;
  }

  /** @brief The @p at -th name to ask for when a program looks for @p name, written to @p out; empty after the last. */
  [[nodiscard]] string_view candidate(string_view name, std::size_t at,
                                      span<char> out RELOCO_LIFETIMEBOUND) const noexcept {
    std::size_t dots_in = 0;
    for (const char c : name) {
      dots_in += c == '.' ? 1U : 0U;
    }
    const bool complete = name.ends_with('.');
    const bool as_it_is_first = complete || dots_in >= dots;
    std::size_t number = 0;
    if (as_it_is_first && at == number++) {
      return join(out, name, {});
    }
    if (!complete) {
      for (const string_view domain : search.view().split_whitespace()) {
        if (name.size() + 1U + domain.size() <= max_name && at == number++) {
          return join(out, name, domain);
        }
      }
    }
    return !as_it_is_first && at == number ? join(out, name, {}) : string_view();
  }

  /** @brief @p text as an address, if it is one. */
  [[nodiscard]] static optional<socket_address> to_address(string_view text, std::uint16_t port) noexcept {
    if (const auto v4 = ipv4_address::parse(text); v4) {
      return socket_address(*v4, port);
    }
    if (const auto v6 = ipv6_address::parse(text); v6) {
      return socket_address(*v6, port);
    }
    return nullopt;
  }

private:
  /** @brief Takes the first line off @p text, and gives it without its comment. */
  [[nodiscard]] static string_view cut_line(string_view &text) noexcept {
    const std::size_t end = text.find('\n');
    const string_view line = text.substr(0, end); // npos: all of it
    text = end == string_view::npos ? string_view() : text.substr(end + 1);
    return line.substr(0, line.find('#'));
  }
  /** @brief Takes the first word off @p line; empty if there is none. */
  [[nodiscard]] static string_view cut_word(string_view &line) noexcept {
    line = line.trim_ascii_start();
    std::size_t end = 0;
    while (end < line.size() && !string_view::is_ascii_whitespace(line[end])) {
      ++end;
    }
    const string_view word = line.substr(0, end);
    line = line.substr(end);
    return word;
  }

  /** @brief `name`, or `name.domain`; empty if that is too long to be a name. */
  [[nodiscard]] static string_view join(span<char> out RELOCO_LIFETIMEBOUND, string_view name,
                                        string_view domain) noexcept {
    const std::size_t size = name.size() + (domain.empty() ? 0 : 1 + domain.size());
    if (size > out.size()) {
      return {};
    }
    out.first(name.size()).copy_from(span<const char>(name));
    if (!domain.empty()) {
      out[name.size()] = '.';
      out.subspan(name.size() + 1U, domain.size()).copy_from(span<const char>(domain));
    }
    return string_view(out.first(size));
  }

  /** @brief One line of a `resolv.conf`. */
  [[nodiscard]] RELOCO_NOINLINE result<void> read_line(string_view line) noexcept {
    line = line.substr(0, line.find(';'));
    const string_view key = cut_word(line);
    const bool domains = key == "search" || key == "domain";
    if (domains) {
      search.clear(); // the last such line counts
    }
    for (string_view word = cut_word(line); !word.empty(); word = cut_word(line)) {
      if (domains) {
        RELOCO_RETURN_IF_ERROR(search.try_append(word));
        RELOCO_RETURN_IF_ERROR(search.try_append(" "));
      } else if (key == "nameserver") {
        add_server(word);
      } else if (key == "options") {
        set_option(word);
      }
    }
    return {};
  }
  void add_server(string_view word) noexcept {
    if (const auto a = to_address(word, 53); a.has_value() && !servers.full()) {
      (void)servers.try_push_back(*a);
    }
  }
  void set_option(string_view word) noexcept {
    const std::size_t colon = word.find(':');
    if (colon == string_view::npos) {
      return;
    }
    const string_view key = word.substr(0, colon);
    const auto value = word.substr(colon + 1).try_parse<std::uint8_t>();
    if (!value) {
      return;
    }
    if (key == "ndots") {
      dots = *value < 15 ? *value : 15U; // the limits of the C library
    } else if (key == "timeout" && *value != 0) {
      timeout = duration::from_secs(*value < 30 ? *value : 30U);
    } else if (key == "attempts" && *value != 0) {
      attempts = *value < 5 ? *value : 5U;
    }
  }
};

} // namespace reloco::net::dns
