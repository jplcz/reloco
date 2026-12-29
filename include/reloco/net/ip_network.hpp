// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ip_network.hpp
 * @brief Networks of IP addresses, such as `10.1.0.0/16`, and what kind of address one is.
 *
 * @code
 * auto office = reloco::net::ipv4_network::parse("10.1.0.0/16");           // result
 * if (office->contains(peer)) allow();
 * for (auto part : office->split(18)) assign(part);                        // four networks: /18
 * if (reloco::net::is_private(peer)) ...
 * @endcode
 *
 * - `parse` refuses an address with bits behind the prefix, such as `10.1.2.3/16`, which is often a mistake; `around`
 *   and `parse_around` clear them.
 * - For many networks at once, such as routes, `prefix_table.hpp` finds the one that fits best.
 */

#include "../detail/assert.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../optional.hpp"
#include "../prefix_table.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "address.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::net {

/** @brief All addresses that begin with the same bits. */
template <typename Address> class basic_ip_network {
  using bits = reloco::detail::prefix_bits<Address>;

public:
  using address_type = Address;
  static constexpr unsigned max_prefix = bits::width;

  /** @brief The network of @p prefix bits, at most `max_prefix`, that @p inside is in. */
  [[nodiscard]] static constexpr basic_ip_network around(const Address &inside, unsigned prefix = max_prefix) noexcept {
    RELOCO_ASSERT(prefix <= max_prefix, "ip_network: prefix too long");
    return basic_ip_network(bits::clear_from(inside, prefix), prefix);
  }
  /** @brief From text such as "10.1.0.0/16"; without a slash, the address alone. */
  [[nodiscard]] static result<basic_ip_network> parse(string_view text) noexcept {
    const auto parts = split_text(text);
    if (!parts) {
      return reloco::unexpected(parts.error());
    }
    const basic_ip_network out = around(parts->address_, parts->prefix_);
    if (out.address_ != parts->address_) {
      return reloco::unexpected(error::invalid_argument);
    }
    return out;
  }
  /** @brief As `parse`, but the address may be any in the network, as in the settings of an interface. */
  [[nodiscard]] static result<basic_ip_network> parse_around(string_view text) noexcept {
    const auto parts = split_text(text);
    if (!parts) {
      return reloco::unexpected(parts.error());
    }
    return around(parts->address_, parts->prefix_);
  }
  /** @brief From an address in it and a mask such as 255.255.0.0. `invalid_argument` if there is a one behind a zero in
   * the mask. */
  [[nodiscard]] static result<basic_ip_network> with_mask(const Address &inside, const Address &mask) noexcept {
    unsigned n = 0;
    while (n < max_prefix && bits::bit(mask, n)) {
      ++n;
    }
    if (bits::clear_from(mask, n) != mask) {
      return reloco::unexpected(error::invalid_argument);
    }
    return around(inside, n);
  }

  /** @brief The first address, which names the network. */
  [[nodiscard]] constexpr const Address &address() const noexcept RELOCO_LIFETIMEBOUND { return address_; }
  /** @brief The last one; for IPv4 usually the broadcast address. */
  [[nodiscard]] constexpr Address last() const noexcept { return fill(address_, prefix_); }
  /** @brief How many bits are the same for all. */
  [[nodiscard]] constexpr unsigned prefix() const noexcept { return prefix_; }
  /** @brief Such as 255.255.0.0. */
  [[nodiscard]] constexpr Address mask() const noexcept { return bits::clear_from(fill(Address::any(), 0), prefix_); }

  [[nodiscard]] constexpr bool contains(const Address &a) const noexcept {
    return bits::common(address_, a, prefix_) == prefix_;
  }
  /** @brief Whether all of @p other is in this one. */
  [[nodiscard]] constexpr bool contains(const basic_ip_network &other) const noexcept {
    return other.prefix_ >= prefix_ && contains(other.address_);
  }
  /** @brief Whether there is an address in both. Then one contains the other. */
  [[nodiscard]] constexpr bool overlaps(const basic_ip_network &other) const noexcept {
    return contains(other) || other.contains(*this);
  }
  /** @brief The network of twice the size that this one is in; none for that of all addresses. */
  [[nodiscard]] constexpr optional<basic_ip_network> parent() const noexcept {
    return prefix_ == 0 ? optional<basic_ip_network>() : optional<basic_ip_network>(around(address_, prefix_ - 1U));
  }
  /** @brief The network of the same size that follows; none after the last. */
  [[nodiscard]] constexpr optional<basic_ip_network> next() const noexcept {
    auto octets = address_.octets();
    unsigned carry = prefix_ == 0 ? 0U : 1U << (7U - (prefix_ - 1U) % 8U);
    for (std::size_t i = prefix_ == 0 ? 0U : (prefix_ - 1U) / 8U + 1U; i-- != 0 && carry != 0;) {
      carry += octets[i];
      octets[i] = static_cast<std::uint8_t>(carry & 0xFFU);
      carry >>= 8U;
    }
    return prefix_ == 0 || carry != 0 ? optional<basic_ip_network>()
                                      : optional<basic_ip_network>(basic_ip_network(Address(octets), prefix_));
  }

  /** @brief The parts of a network, one after the other. */
  class parts {
  public:
    class iterator {
    public:
      [[nodiscard]] constexpr const basic_ip_network &operator*() const noexcept RELOCO_LIFETIMEBOUND { return *at_; }
      constexpr iterator &operator++() noexcept RELOCO_LIFETIMEBOUND {
        at_ = at_->next();
        if (at_.has_value() && !all_.contains(*at_)) {
          at_ = nullopt;
        }
        return *this;
      }
      [[nodiscard]] friend constexpr bool operator==(const iterator &a, const iterator &b) noexcept {
        return a.at_ == b.at_;
      }
      [[nodiscard]] friend constexpr bool operator!=(const iterator &a, const iterator &b) noexcept {
        return !(a == b);
      }

    private:
      friend class parts;
      constexpr iterator(const basic_ip_network &all, const optional<basic_ip_network> &at) noexcept
          : all_(all), at_(at) {}
      basic_ip_network all_;
      optional<basic_ip_network> at_;
    };
    [[nodiscard]] constexpr iterator begin() const noexcept {
      return iterator(all_, prefix_ < all_.prefix_ || prefix_ > max_prefix
                                ? optional<basic_ip_network>()
                                : optional<basic_ip_network>(basic_ip_network(all_.address_, prefix_)));
    }
    [[nodiscard]] constexpr iterator end() const noexcept { return iterator(all_, nullopt); }

  private:
    friend class basic_ip_network;
    constexpr parts(const basic_ip_network &all, unsigned prefix) noexcept : all_(all), prefix_(prefix) {}
    basic_ip_network all_;
    unsigned prefix_;
  };
  /** @brief The networks of @p prefix bits in this one; none if it is smaller than that. With `max_prefix`, all its
   * addresses. */
  [[nodiscard]] constexpr parts split(unsigned prefix) const noexcept { return parts(*this, prefix); }

  /** @brief Such as "10.1.0.0/16". */
  [[nodiscard]] result<string> try_to_string() const noexcept {
    auto out = address_.try_to_string();
    if (!out) {
      return out;
    }
    array<char, 4> tail{'/'};
    std::size_t n = 1;
    for (unsigned unit = prefix_ >= 100U ? 100U : prefix_ >= 10U ? 10U : 1U; unit != 0; unit /= 10U) {
      tail[n++] = static_cast<char>('0' + prefix_ / unit % 10U);
    }
    if (const auto ok = out->try_append(string_view(span<const char>(tail.as_span().first(n)))); !ok) {
      return reloco::unexpected(ok.error());
    }
    return out;
  }

  [[nodiscard]] friend constexpr bool operator==(const basic_ip_network &a, const basic_ip_network &b) noexcept {
    return a.prefix_ == b.prefix_ && a.address_ == b.address_;
  }
  [[nodiscard]] friend constexpr bool operator!=(const basic_ip_network &a, const basic_ip_network &b) noexcept {
    return !(a == b);
  }

private:
  constexpr basic_ip_network(const Address &address, unsigned prefix) noexcept : address_(address), prefix_(prefix) {}

  /** @brief @p a with ones behind its first @p kept bits. */
  [[nodiscard]] static constexpr Address fill(const Address &a, unsigned kept) noexcept {
    auto octets = a.octets();
    for (std::size_t i = kept / 8U; i < octets.size(); ++i) {
      octets[i] = static_cast<std::uint8_t>(octets[i] | (i == kept / 8U ? 0xFFU >> (kept % 8U) : 0xFFU));
    }
    return Address(octets);
  }
  /** @brief The address and the prefix as they are in the text. */
  [[nodiscard]] static result<basic_ip_network> split_text(string_view text) noexcept {
    const std::size_t slash = text.find('/');
    const auto address = Address::parse(text.substr(0, slash));
    if (!address) {
      return reloco::unexpected(address.error());
    }
    unsigned prefix = max_prefix;
    if (slash != string_view::npos) {
      const string_view digits = text.substr(slash + 1);
      prefix = 0;
      for (const char c : digits) {
        prefix = c >= '0' && c <= '9' && prefix <= max_prefix ? prefix * 10U + static_cast<unsigned>(c - '0')
                                                              : max_prefix + 1U;
      }
      if (digits.empty() || (digits.size() > 1 && digits[0] == '0') || prefix > max_prefix) {
        return reloco::unexpected(error::invalid_argument);
      }
    }
    return basic_ip_network(*address, prefix);
  }

  Address address_;
  unsigned prefix_;
};

using ipv4_network = basic_ip_network<ipv4_address>;
using ipv6_network = basic_ip_network<ipv6_address>;

namespace detail {
[[nodiscard]] constexpr bool begins_with(const ipv6_address &a, std::uint8_t first, std::uint8_t second,
                                         unsigned prefix) noexcept {
  array<std::uint8_t, 16> octets{};
  octets[0] = first;
  octets[1] = second;
  return ipv6_network::around(ipv6_address(octets), prefix).contains(a);
}
} // namespace detail

/** @brief The machine itself: 127.0.0.0/8 or ::1. */
[[nodiscard]] constexpr bool is_loopback(const ipv4_address &a) noexcept { return a.octets()[0] == 127; }
[[nodiscard]] constexpr bool is_loopback(const ipv6_address &a) noexcept { return a == ipv6_address::loopback(); }
/** @brief For networks of one's own, not routed in the internet: 10/8, 172.16/12, 192.168/16 (RFC 1918), fc00::/7. */
[[nodiscard]] constexpr bool is_private(const ipv4_address &a) noexcept {
  return ipv4_network::around({10, 0, 0, 0}, 8).contains(a) || ipv4_network::around({172, 16, 0, 0}, 12).contains(a) ||
         ipv4_network::around({192, 168, 0, 0}, 16).contains(a);
}
[[nodiscard]] constexpr bool is_private(const ipv6_address &a) noexcept { return detail::begins_with(a, 0xFC, 0, 7); }
/** @brief Only valid on one link: 169.254/16, fe80::/10. */
[[nodiscard]] constexpr bool is_link_local(const ipv4_address &a) noexcept {
  return ipv4_network::around({169, 254, 0, 0}, 16).contains(a);
}
[[nodiscard]] constexpr bool is_link_local(const ipv6_address &a) noexcept {
  return detail::begins_with(a, 0xFE, 0x80, 10);
}
/** @brief For groups: 224/4, ff00::/8. */
[[nodiscard]] constexpr bool is_multicast(const ipv4_address &a) noexcept { return a.octets()[0] >> 4U == 14; }
[[nodiscard]] constexpr bool is_multicast(const ipv6_address &a) noexcept { return a.octets()[0] == 0xFF; }

} // namespace reloco::net
