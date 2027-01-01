// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file ble.hpp
 * @brief Bluetooth Low Energy, the small parts: addresses, UUIDs, what devices say when they advertise, and the
 * packets between a host and its controller on a serial line. `ble_host.hpp` is the host itself.
 *
 * @code
 * constexpr ble::uuid heart_rate(0x180D);                                   // of 16 bits, or reloco::uuid
 *
 * ble::advertisement ad;                                                    // at most 31 bytes
 * ad.flags().name("Pulse").service(heart_rate);
 * if (ad.complete()) host.advertise(ad);                                    // else something had no room
 *
 * if (ble::has_service(report.data, heart_rate)) print(ble::name_of(report.data).value_or("?"));
 * for (const ble::ad_part p : ble::ad_parts(report.data)) { ... }           // p.type, p.data
 *
 * ble::h4_reader<> reader;                                                  // bytes from a UART
 * while (auto packet = reader.take(bytes)) { host.received(*packet, app); }
 * @endcode
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "uuid.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::ble {

namespace detail {

/** @brief Numbers with the low byte first, as Bluetooth has all of them. The caller knows that there is room. */
[[nodiscard]] constexpr std::uint16_t get16(span<const std::byte> in, std::size_t at) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<unsigned>(in[at]) | std::to_integer<unsigned>(in[at + 1U]) << 8U);
}
constexpr void put16(span<std::byte> out, std::size_t at, std::uint16_t v) noexcept {
  out[at] = static_cast<std::byte>(v & 0xFFU);
  out[at + 1U] = static_cast<std::byte>(v >> 8U);
}
[[nodiscard]] inline string_view text_of(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("bytes read as the characters that they are, as many as there are") {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    return string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  }
}

} // namespace detail

/** @brief What a service or a characteristic is: 128 bits, of which those that the Bluetooth SIG has given need 16. */
class uuid {
public:
  constexpr uuid() noexcept = default;
  // NOLINTNEXTLINE(google-explicit-constructor): a number is how the SIG's are written
  constexpr uuid(std::uint16_t assigned) noexcept : short_(true), bytes_(base()) {
    bytes_[12] = static_cast<std::byte>(assigned & 0xFFU);
    bytes_[13] = static_cast<std::byte>(assigned >> 8U);
  }
  // NOLINTNEXTLINE(google-explicit-constructor): the same thing
  constexpr uuid(const reloco::uuid &full) noexcept {
    for (std::size_t i = 0; i < 16; ++i) {
      bytes_[i] = static_cast<std::byte>(full.bytes()[15U - i]);
    }
    settle();
  }
  /** @brief From 2 or 16 bytes of a packet; nothing for any other number. */
  [[nodiscard]] static constexpr optional<uuid> from(span<const std::byte> in) noexcept {
    if (in.size() == 2) {
      return uuid(detail::get16(in, 0));
    }
    if (in.size() != 16) {
      return nullopt;
    }
    uuid u;
    u.bytes_.as_span().copy_from(in);
    u.settle();
    return u;
  }
  /** @brief As packets have it: 2 or 16 bytes. */
  [[nodiscard]] constexpr span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return short_ ? span<const std::byte>(bytes_).subspan(12, 2) : span<const std::byte>(bytes_);
  }
  [[nodiscard]] constexpr bool is_short() const noexcept { return short_; }
  /** @brief The 16 bits of one from the SIG; nothing for others. */
  [[nodiscard]] constexpr optional<std::uint16_t> assigned() const noexcept {
    return short_ ? optional<std::uint16_t>(detail::get16(bytes_, 12)) : nullopt;
  }
  [[nodiscard]] constexpr reloco::uuid full() const noexcept {
    array<std::uint8_t, 16> out{};
    for (std::size_t i = 0; i < 16; ++i) {
      out[i] = std::to_integer<std::uint8_t>(bytes_[15U - i]);
    }
    return reloco::uuid(out);
  }
  friend constexpr bool operator==(const uuid &a, const uuid &b) noexcept { return a.bytes_ == b.bytes_; }
  friend constexpr bool operator!=(const uuid &a, const uuid &b) noexcept { return !(a == b); }

private:
  /** @brief 00000000-0000-1000-8000-00805F9B34FB, backwards. */
  [[nodiscard]] static constexpr array<std::byte, 16> base() noexcept {
    return {{std::byte{0xFB}, std::byte{0x34}, std::byte{0x9B}, std::byte{0x5F}, std::byte{0x80}, std::byte{0},
             std::byte{0}, std::byte{0x80}, std::byte{0}, std::byte{0x10}, std::byte{0}, std::byte{0}, std::byte{0},
             std::byte{0}, std::byte{0}, std::byte{0}}};
  }
  constexpr void settle() noexcept {
    array<std::byte, 16> like = base();
    like[12] = bytes_[12];
    like[13] = bytes_[13];
    short_ = like == bytes_;
  }

  bool short_{false};
  array<std::byte, 16> bytes_{}; // the last byte first
};

/** @brief Where a device is reached. */
struct address {
  array<std::uint8_t, 6> bytes{}; ///< As it is written: `C0:11:...` begins with 0xC0.
  bool random{false};             ///< Made up by the device, and not given by the IEEE.

  /** @brief `C0:11:22:33:44:55`. */
  [[nodiscard]] static result<address> parse(string_view text, bool random = false) noexcept {
    address a;
    a.random = random;
    if (text.size() != 17) {
      return reloco::unexpected(error::bad_message);
    }
    for (std::size_t i = 0; i < 17; ++i) {
      const char c = text[i];
      if (i % 3U == 2) {
        if (c != ':' && c != '-') {
          return reloco::unexpected(error::bad_message);
        }
        continue;
      }
      const unsigned d = c >= '0' && c <= '9'   ? static_cast<unsigned>(c - '0')
                         : c >= 'A' && c <= 'F' ? static_cast<unsigned>(c - 'A') + 10U
                         : c >= 'a' && c <= 'f' ? static_cast<unsigned>(c - 'a') + 10U
                                                : 16U;
      if (d == 16U) {
        return reloco::unexpected(error::bad_message);
      }
      a.bytes[i / 3U] = static_cast<std::uint8_t>(unsigned{a.bytes[i / 3U]} << 4U | d);
    }
    return a;
  }
  /** @brief The text that `parse` takes. */
  [[nodiscard]] constexpr array<char, 17> text() const noexcept {
    constexpr string_view digits = "0123456789ABCDEF";
    array<char, 17> out{};
    for (std::size_t i = 0; i < 6; ++i) {
      out[i * 3U] = digits[bytes[i] >> 4U];
      out[i * 3U + 1U] = digits[bytes[i] & 15U];
      if (i != 5) {
        out[i * 3U + 2U] = ':';
      }
    }
    return out;
  }
  /** @brief A static random address: one of 46 random bits, which a device keeps at least until it starts again. */
  [[nodiscard]] static constexpr address from_random(std::uint64_t random) noexcept {
    address a;
    a.random = true;
    for (std::uint8_t &b : a.bytes) {
      b = static_cast<std::uint8_t>(random & 0xFFU);
      random >>= 8U;
    }
    a.bytes[0] = static_cast<std::uint8_t>(a.bytes[0] | 0xC0U);
    return a;
  }
  /** @brief From 6 bytes of a packet, which has the last one first. */
  [[nodiscard]] static constexpr address from(span<const std::byte> in, bool random) noexcept {
    address a;
    a.random = random;
    for (std::size_t i = 0; i < 6; ++i) {
      a.bytes[i] = std::to_integer<std::uint8_t>(in[5U - i]);
    }
    return a;
  }
  constexpr void put(span<std::byte> out, std::size_t at) const noexcept {
    for (std::size_t i = 0; i < 6; ++i) {
      out[at + i] = static_cast<std::byte>(bytes[5U - i]);
    }
  }
  friend constexpr bool operator==(const address &a, const address &b) noexcept {
    return a.random == b.random && a.bytes == b.bytes;
  }
  friend constexpr bool operator!=(const address &a, const address &b) noexcept { return !(a == b); }
};

// ---- advertising ----

/** @brief What a part of an advertisement is; there are more. */
enum class ad_type : std::uint8_t {
  flags = 0x01,
  some_services_16 = 0x02,
  all_services_16 = 0x03,
  some_services_128 = 0x06,
  all_services_128 = 0x07,
  short_name = 0x08,
  name = 0x09,
  power = 0x0A,
  service_data_16 = 0x16,
  appearance = 0x19,
  service_data_128 = 0x21,
  manufacturer = 0xFF,
};

/** @brief Writes what a device says when it advertises, or when it is asked for more. */
class advertisement {
public:
  static constexpr std::size_t max_size = 31;

  /** @brief Anybody may find it, and it has no classic Bluetooth. Most devices begin with this. */
  constexpr advertisement &flags(std::uint8_t bits = 0x06) noexcept RELOCO_LIFETIMEBOUND {
    return begin(ad_type::flags, 1).byte(bits);
  }
  /** @brief The name, or what fits of it. */
  constexpr advertisement &name(string_view text) noexcept RELOCO_LIFETIMEBOUND {
    const std::size_t room = max_size - size_ < 2U ? 0U : max_size - size_ - 2U;
    std::size_t n = text.size() < room ? text.size() : room;
    while (n != 0 && n < text.size() && (static_cast<unsigned char>(text[n]) & 0xC0U) == 0x80U) {
      --n; // not within a character
    }
    complete_ = complete_ && (n != 0 || text.empty());
    if (n != 0) {
      begin(n == text.size() ? ad_type::name : ad_type::short_name, n);
      for (const char c : text.substr(0, n)) {
        byte(static_cast<std::uint8_t>(c));
      }
    }
    return *this;
  }
  /** @brief A service that it has. */
  constexpr advertisement &service(const uuid &u) noexcept RELOCO_LIFETIMEBOUND {
    return begin(u.is_short() ? ad_type::some_services_16 : ad_type::some_services_128, u.bytes().size())
        .all(u.bytes());
  }
  constexpr advertisement &service_data(const uuid &u, span<const std::byte> data) noexcept RELOCO_LIFETIMEBOUND {
    return begin(u.is_short() ? ad_type::service_data_16 : ad_type::service_data_128, u.bytes().size() + data.size())
        .all(u.bytes())
        .all(data);
  }
  /** @brief What only its maker understands; @p company is a number that the SIG gave it. */
  constexpr advertisement &manufacturer(std::uint16_t company,
                                        span<const std::byte> data) noexcept RELOCO_LIFETIMEBOUND {
    return begin(ad_type::manufacturer, 2U + data.size()).two(company).all(data);
  }
  /** @brief What it looks like, such as 0x0340 for a heart rate sensor. */
  constexpr advertisement &appearance(std::uint16_t category) noexcept RELOCO_LIFETIMEBOUND {
    return begin(ad_type::appearance, 2).two(category);
  }
  /** @brief Any other part. */
  constexpr advertisement &part(ad_type type, span<const std::byte> data) noexcept RELOCO_LIFETIMEBOUND {
    return begin(type, data.size()).all(data);
  }

  /** @brief Whether all of it had room. */
  [[nodiscard]] constexpr bool complete() const noexcept { return complete_; }
  [[nodiscard]] constexpr span<const std::byte> bytes() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_).first(size_);
  }

private:
  /** @brief Begins a part with @p size bytes, or leaves all of it out. */
  constexpr advertisement &begin(ad_type type, std::size_t size) noexcept RELOCO_LIFETIMEBOUND {
    room_ = max_size - size_ >= 2U && size <= max_size - size_ - 2U;
    complete_ = complete_ && room_;
    return room_ ? byte(static_cast<std::uint8_t>(size + 1U)).byte(static_cast<std::uint8_t>(type)) : *this;
  }
  constexpr advertisement &byte(std::uint8_t b) noexcept RELOCO_LIFETIMEBOUND {
    if (room_ && size_ < max_size) {
      bytes_[size_++] = static_cast<std::byte>(b);
    }
    return *this;
  }
  constexpr advertisement &two(std::uint16_t v) noexcept RELOCO_LIFETIMEBOUND {
    return byte(static_cast<std::uint8_t>(v & 0xFFU)).byte(static_cast<std::uint8_t>(v >> 8U));
  }
  constexpr advertisement &all(span<const std::byte> data) noexcept RELOCO_LIFETIMEBOUND {
    for (const std::byte b : data) {
      byte(std::to_integer<std::uint8_t>(b));
    }
    return *this;
  }

  array<std::byte, max_size> bytes_{};
  std::size_t size_{0};
  bool room_{true};
  bool complete_{true};
};

/** @brief A part of what was advertised. */
struct RELOCO_POINTER ad_part {
  ad_type type{ad_type::flags};
  span<const std::byte> data{};
};
/** @brief The parts of an advertisement, for a loop. It ends before one that is longer than the rest. */
class RELOCO_POINTER ad_parts {
public:
  class RELOCO_POINTER iterator {
  public:
    constexpr explicit iterator(span<const std::byte> rest RELOCO_LIFETIMEBOUND) noexcept : rest_(rest) { settle(); }
    [[nodiscard]] constexpr ad_part operator*() const noexcept {
      return {static_cast<ad_type>(std::to_integer<std::uint8_t>(rest_[1])), rest_.subspan(2, size() - 1U)};
    }
    constexpr iterator &operator++() noexcept RELOCO_LIFETIMEBOUND {
      rest_ = rest_.subspan(size() + 1U);
      settle();
      return *this;
    }
    [[nodiscard]] constexpr bool operator==(const iterator &o) const noexcept { return rest_.size() == o.rest_.size(); }
    [[nodiscard]] constexpr bool operator!=(const iterator &o) const noexcept { return !(*this == o); }

  private:
    [[nodiscard]] constexpr std::size_t size() const noexcept { return std::to_integer<std::size_t>(rest_[0]); }
    constexpr void settle() noexcept {
      if (!rest_.empty() && (size() == 0 || size() >= rest_.size())) {
        rest_ = {};
      }
    }
    span<const std::byte> rest_;
  };
  constexpr explicit ad_parts(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept : data_(data) {}
  [[nodiscard]] constexpr iterator begin() const noexcept { return iterator(data_); }
  [[nodiscard]] constexpr iterator end() const noexcept { return iterator({}); }

private:
  span<const std::byte> data_;
};
/** @brief The name in an advertisement, if it has one; it may be the beginning of a longer one. */
[[nodiscard]] inline optional<string_view> name_of(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept {
  for (const ad_part p : ad_parts(data)) {
    if (p.type == ad_type::name || p.type == ad_type::short_name) {
      return detail::text_of(p.data);
    }
  }
  return nullopt;
}
/** @brief Whether an advertisement says that the device has the service @p u. */
[[nodiscard]] constexpr bool has_service(span<const std::byte> data, const uuid &u) noexcept {
  for (const ad_part p : ad_parts(data)) {
    const auto type = static_cast<unsigned>(p.type);
    const std::size_t each = type == 2U || type == 3U ? 2U : type == 6U || type == 7U ? 16U : 0U;
    for (std::size_t at = 0; each != 0 && p.data.size() - at >= each; at += each) {
      if (uuid::from(p.data.subspan(at, each)) == u) {
        return true;
      }
    }
  }
  return false;
}

// ---- packets for the controller ----

/** @brief What a packet between host and controller is; the first byte on a serial line (H4). */
enum class hci_type : std::uint8_t { command = 1, acl = 2, event = 4 };

struct RELOCO_POINTER hci_packet {
  hci_type type{hci_type::event};
  span<const std::byte> bytes{};
};

/** @brief Puts packets together from the bytes of a serial line (H4). @p Room: for the longest packet; with 259 all
 * events fit, and data packets with up to 255 bytes. */
template <std::size_t Room = 259> class h4_reader {
  static_assert(Room >= 257, "h4_reader: an event may have 257 bytes");

public:
  /**
   * @brief Takes bytes from the front of @p in, until a packet is complete: that packet, which stays as it is until the
   * next call. `try_again` when all bytes were taken. `bad_message` for a byte that begins no packet: the line has lost
   * something, and the controller has to be reset. `capacity_exceeded` for a packet that is too long, which is skipped.
   */
  [[nodiscard]] result<hci_packet> take(span<const std::byte> &in) noexcept RELOCO_LIFETIMEBOUND {
    if (done_) {
      begun_ = false;
      done_ = false;
    }
    while (!in.empty()) {
      if (!begun_) {
        const auto first = std::to_integer<unsigned>(in[0]);
        in = in.subspan(1);
        if (first != 2U && first != 4U) {
          return reloco::unexpected(error::bad_message);
        }
        type_ = static_cast<hci_type>(first);
        begun_ = true;
        size_ = 0;
        skip_ = 0;
        continue;
      }
      if (skip_ != 0) {
        const std::size_t n = std::min(skip_, in.size());
        in = in.subspan(n);
        skip_ -= n;
        if (skip_ == 0) {
          begun_ = false;
          return reloco::unexpected(error::capacity_exceeded);
        }
        continue;
      }
      const std::size_t head = type_ == hci_type::event ? 2U : 4U;
      const std::size_t all = size_ < head ? head : head + content();
      if (all > Room) {
        skip_ = all - size_;
        continue;
      }
      const std::size_t n = std::min(all - size_, in.size());
      room_.as_span().subspan(size_, n).copy_from(in.first(n));
      in = in.subspan(n);
      size_ += n;
      if (size_ >= head && size_ == head + content()) {
        done_ = true;
        return hci_packet{type_, span<const std::byte>(room_).first(size_)};
      }
    }
    return reloco::unexpected(error::try_again);
  }

private:
  [[nodiscard]] std::size_t content() const noexcept {
    return type_ == hci_type::event ? std::to_integer<std::size_t>(room_[1]) : detail::get16(room_, 2);
  }

  array<std::byte, Room> room_{};
  std::size_t size_{0};
  std::size_t skip_{0};
  hci_type type_{hci_type::event};
  bool begun_{false};
  bool done_{false};
};

} // namespace reloco::ble
