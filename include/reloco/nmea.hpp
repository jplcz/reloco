// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file nmea.hpp
 * @brief The sentences of GPS receivers and ship instruments: NMEA 0183. Reads and writes them, without floating point.
 *
 * @code
 * reloco::nmea::receiver<> in;                              // takes what comes from the serial line, byte by byte
 * for (std::byte b : received)
 *   if (auto s = in.push(static_cast<char>(b)))             // optional<sentence>, valid until the next push
 *     if (auto fix = reloco::nmea::fix::read(*s); fix && fix->position) use(fix->position->latitude);
 *
 * reloco::array<char, reloco::nmea::max_size> room;
 * reloco::nmea::writer w(room.as_span(), "PMTK220");       // five times a second, please
 * w.field(200);
 * auto text = w.finish();                                   // "$PMTK220,200*2C\r\n"
 * @endcode
 *
 * - Sentences with a wrong checksum are dropped, and counted by `receiver::errors`. Those without one are fine.
 * - A receiver without a view of the sky sends sentences with empty fields: then `position` is empty.
 * - Angles are whole numbers of 1e-7 degrees, which is about a centimetre; north and east are positive.
 * - `fix` reads GGA, `motion` RMC, from any talker (GP, GN, GL...). For others there is `sentence::field`.
 */

#include "array.hpp"
#include "civil_time.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::nmea {

inline constexpr std::size_t max_size = 82; ///< Of a sentence, with `$` and the end of the line.

namespace detail {
[[nodiscard]] constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }
[[nodiscard]] constexpr int hex_digit(char c) noexcept {
  return is_digit(c) ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}
[[nodiscard]] constexpr unsigned checksum(string_view text) noexcept {
  unsigned sum = 0;
  for (const char c : text) {
    sum ^= static_cast<unsigned char>(c);
  }
  return sum;
}
} // namespace detail

/** @brief Reads "-12.34" as a whole number of units of 10^-@p decimals; more digits are dropped. `bad_message` if it is
 * no number, or too large. */
[[nodiscard]] inline result<std::int64_t> read_decimal(string_view text, unsigned decimals) noexcept {
  const bool negative = !text.empty() && text[0] == '-';
  std::int64_t value = 0;
  bool digits = false;
  bool point = false;
  for (const char c : text.substr(negative ? 1 : 0)) {
    if (c == '.' && !point) {
      point = true;
      continue;
    }
    if (!detail::is_digit(c) || value > 100'000'000'000'000'000) {
      return reloco::unexpected(error::bad_message);
    }
    digits = true;
    if (!point || decimals != 0) {
      value = value * 10 + (c - '0');
      decimals -= point ? 1U : 0U;
    }
  }
  for (; decimals != 0 && value <= 100'000'000'000'000'000; --decimals) {
    value *= 10;
  }
  if (!digits || decimals != 0) {
    return reloco::unexpected(error::bad_message);
  }
  return negative ? -value : value;
}

/** @brief One sentence, whose checksum was right. It borrows the text. */
class RELOCO_POINTER sentence {
public:
  /** @brief Reads "$GPGGA,...*47", with or without the end of the line. `bad_message` if it is none or damaged. */
  [[nodiscard]] static result<sentence> parse(string_view line RELOCO_LIFETIMEBOUND) noexcept {
    while (!line.empty() && (line[line.size() - 1] == '\r' || line[line.size() - 1] == '\n')) {
      line = line.substr(0, line.size() - 1);
    }
    if (line.empty() || (line[0] != '$' && line[0] != '!')) {
      return reloco::unexpected(error::bad_message);
    }
    const bool packed = line[0] == '!';
    line = line.substr(1);
    const std::size_t star = line.find('*');
    if (star != string_view::npos) {
      const string_view sum = line.substr(star + 1);
      line = line.substr(0, star);
      if (sum.size() != 2 || detail::hex_digit(sum[0]) < 0 || detail::hex_digit(sum[1]) < 0 ||
          static_cast<unsigned>(detail::hex_digit(sum[0]) * 16 + detail::hex_digit(sum[1])) != detail::checksum(line)) {
        return reloco::unexpected(error::bad_message);
      }
    }
    for (const char c : line) {
      if (c < ' ' || c > '~' || c == '$' || c == '!') {
        return reloco::unexpected(error::bad_message);
      }
    }
    const sentence out(line, packed);
    if (out.name().empty()) {
      return reloco::unexpected(error::bad_message);
    }
    return out;
  }

  /** @brief All before the first comma: "GPGGA", "PMTK001". */
  [[nodiscard]] string_view name() const noexcept { return text_.substr(0, text_.find(',')); }
  /** @brief What the sentence is about: "GGA". For one of a maker, which begins with P, all of the name. */
  [[nodiscard]] string_view type() const noexcept {
    const string_view n = name();
    return n.size() == 5 && n[0] != 'P' ? n.substr(2) : n;
  }
  /** @brief Who speaks: "GP" for GPS, "GN" for several systems, "P" for a sentence of a maker. */
  [[nodiscard]] string_view talker() const noexcept {
    const string_view n = name();
    return n.substr(0, n.size() - type().size() != 0 ? 2 : 1);
  }
  /** @brief Whether it begins with `!`, as the ones with packed data do (AIS). */
  [[nodiscard]] bool packed() const noexcept { return packed_; }
  /** @brief The field @p i, counted from 1 as in the descriptions; empty if there is none. */
  [[nodiscard]] string_view field(std::size_t i) const noexcept {
    string_view rest = text_;
    for (; i != 0; --i) {
      const std::size_t comma = rest.find(',');
      if (comma == string_view::npos) {
        return {};
      }
      rest = rest.substr(comma + 1);
    }
    return rest.substr(0, rest.find(','));
  }
  /** @brief How many fields come after the name. */
  [[nodiscard]] std::size_t size() const noexcept {
    std::size_t n = 0;
    for (const char c : text_) {
      n += c == ',' ? 1U : 0U;
    }
    return n;
  }
  /** @brief All between `$` and `*`. */
  [[nodiscard]] string_view text() const noexcept { return text_; }

private:
  sentence(string_view text RELOCO_LIFETIMEBOUND, bool packed) noexcept : text_(text), packed_(packed) {}
  string_view text_;
  bool packed_;
};

/** @brief Finds the sentences in what comes from a line. */
template <std::size_t Size = max_size> class receiver {
public:
  /** @brief Takes one character; the sentence, if this one ends it. It is valid until the next call. */
  [[nodiscard]] optional<sentence> push(char c) noexcept RELOCO_LIFETIMEBOUND {
    if (c == '$' || c == '!') {
      errors_ += size_ != 0 ? 1U : 0U; // the end of the last one was lost
      size_ = 0;
    } else if (size_ == 0) {
      return nullopt;
    }
    if (c != '\r' && c != '\n') {
      if (size_ == Size) {
        ++errors_;
        size_ = 0;
      } else {
        text_[size_++] = c;
      }
      return nullopt;
    }
    const std::size_t n = size_;
    size_ = 0;
    const auto out = sentence::parse(string_view(span<const char>(text_).first(n)));
    if (!out) {
      ++errors_;
      return nullopt;
    }
    return *out;
  }
  /** @brief How many sentences were damaged, or longer than `Size`. */
  [[nodiscard]] std::uint32_t errors() const noexcept { return errors_; }

private:
  array<char, Size> text_{};
  std::size_t size_{0};
  std::uint32_t errors_{0};
};

/** @brief In 1e-7 degrees. */
struct coordinates {
  std::int32_t latitude{0};  ///< North is positive.
  std::int32_t longitude{0}; ///< East is positive.
  friend constexpr bool operator==(const coordinates &a, const coordinates &b) noexcept {
    return a.latitude == b.latitude && a.longitude == b.longitude;
  }
  friend constexpr bool operator!=(const coordinates &a, const coordinates &b) noexcept { return !(a == b); }
};

namespace detail {
/** @brief Reads "4807.038","N": degrees and minutes in one, and the direction. */
[[nodiscard]] inline result<std::int32_t> read_angle(string_view text, string_view direction, char positive,
                                                     char negative, std::int64_t most) noexcept {
  const auto v = read_decimal(text, 7);
  if (!v || *v < 0 || direction.size() != 1 || (direction[0] != positive && direction[0] != negative)) {
    return reloco::unexpected(error::bad_message);
  }
  constexpr std::int64_t unit = 10'000'000;
  const std::int64_t degrees = *v / (100 * unit);
  const std::int64_t minutes = *v % (100 * unit);
  const std::int64_t angle = degrees * unit + (minutes + 30) / 60;
  if (minutes >= 60 * unit || angle > most * unit) {
    return reloco::unexpected(error::bad_message);
  }
  return static_cast<std::int32_t>(direction[0] == positive ? angle : -angle);
}
[[nodiscard]] inline result<optional<coordinates>> read_position(const sentence &s, std::size_t first) noexcept {
  if (s.field(first).empty() && s.field(first + 2).empty()) {
    return optional<coordinates>();
  }
  const auto latitude = read_angle(s.field(first), s.field(first + 1), 'N', 'S', 90);
  const auto longitude = read_angle(s.field(first + 2), s.field(first + 3), 'E', 'W', 180);
  if (!latitude || !longitude) {
    return reloco::unexpected(error::bad_message);
  }
  return optional<coordinates>(coordinates{*latitude, *longitude});
}
/** @brief A number that may be missing. */
[[nodiscard]] inline result<optional<std::int32_t>> read_number(string_view text, unsigned decimals) noexcept {
  if (text.empty()) {
    return optional<std::int32_t>();
  }
  const auto v = read_decimal(text, decimals);
  if (!v || *v > 2'000'000'000 || *v < -2'000'000'000) {
    return reloco::unexpected(error::bad_message);
  }
  return optional<std::int32_t>(static_cast<std::int32_t>(*v));
}
/** @brief Reads "123519.25": the milliseconds since midnight. */
[[nodiscard]] inline result<optional<std::uint32_t>> read_clock(string_view text) noexcept {
  if (text.empty()) {
    return optional<std::uint32_t>();
  }
  const auto v = read_decimal(text, 3);
  if (!v || *v < 0 || *v >= 240'000'000 || *v / 100'000 % 100 > 59 || *v / 1000 % 100 > 60) {
    return reloco::unexpected(error::bad_message);
  }
  return optional<std::uint32_t>(
      static_cast<std::uint32_t>(*v / 10'000'000 * 3'600'000 + *v / 100'000 % 100 * 60'000 + *v % 100'000));
}
} // namespace detail

/** @brief How the position was found. */
enum class quality : std::uint8_t {
  none = 0,
  gps = 1,
  differential = 2,
  precise = 3,
  rtk = 4,
  rtk_float = 5,
  estimated = 6,
  manual = 7,
  simulated = 8,
};

/** @brief Where the receiver is, and how sure of that (GGA). */
struct fix {
  optional<std::uint32_t> time;      ///< Of day in UTC, in milliseconds.
  optional<coordinates> position;    ///< Empty if it is not known.
  nmea::quality quality{};           ///< `none` if the position is not known, or not to be used.
  std::uint8_t satellites{0};        ///< In use.
  optional<std::int32_t> dilution;   ///< Horizontal, in hundredths; below 200 is good.
  optional<std::int32_t> altitude;   ///< Above the sea, in millimetres.
  optional<std::int32_t> separation; ///< What to add to the altitude for the height above the ellipsoid, in mm.

  /** @brief `invalid_argument` for another kind of sentence, `bad_message` for one that makes no sense. */
  [[nodiscard]] static result<fix> read(const sentence &s) noexcept {
    if (s.type() != "GGA") {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto time = detail::read_clock(s.field(1));
    const auto position = detail::read_position(s, 2);
    const auto how = detail::read_number(s.field(6), 0);
    const auto satellites = detail::read_number(s.field(7), 0);
    const auto dilution = detail::read_number(s.field(8), 2);
    const auto altitude = detail::read_number(s.field(9), 3);
    const auto separation = detail::read_number(s.field(11), 3);
    if (!time || !position || !how || !satellites || !dilution || !altitude || !separation || how->value_or(0) < 0 ||
        how->value_or(0) > 8 || satellites->value_or(0) < 0 || satellites->value_or(0) > 255) {
      return reloco::unexpected(error::bad_message);
    }
    fix out;
    out.time = *time;
    out.position = *position;
    out.quality = static_cast<nmea::quality>(how->value_or(0));
    out.satellites = static_cast<std::uint8_t>(satellites->value_or(0));
    out.dilution = *dilution;
    out.altitude = *altitude;
    out.separation = *separation;
    return out;
  }
};

/** @brief When, where, how fast and which way (RMC). */
struct motion {
  optional<civil_time> time;      ///< In UTC. Years are taken as 1980 to 2079.
  bool valid{false};              ///< Whether the receiver trusts it.
  optional<coordinates> position; ///< Empty if it is not known.
  optional<std::int32_t> speed;   ///< Over ground, in thousandths of a knot; times 1852 / 3600 for mm/s.
  optional<std::int32_t> course;  ///< Over ground, in hundredths of a degree from true north.

  /** @brief `invalid_argument` for another kind of sentence, `bad_message` for one that makes no sense. */
  [[nodiscard]] static result<motion> read(const sentence &s) noexcept {
    if (s.type() != "RMC") {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto clock = detail::read_clock(s.field(1));
    const auto position = detail::read_position(s, 3);
    const auto speed = detail::read_number(s.field(7), 3);
    const auto course = detail::read_number(s.field(8), 2);
    const auto date = detail::read_number(s.field(9), 0);
    if (!clock || !position || !speed || !course || !date) {
      return reloco::unexpected(error::bad_message);
    }
    motion out;
    out.valid = s.field(2) == "A";
    out.position = *position;
    out.speed = *speed;
    out.course = *course;
    if (clock->has_value() && date->has_value()) {
      const std::int32_t d = **date; // ddmmyy
      const auto day = d < 0 || d > 999'999 ? result<civil_time>(reloco::unexpected(error::bad_message))
                                            : civil_time::from_parts(d % 100 + (d % 100 < 80 ? 2000 : 1900),
                                                                     static_cast<unsigned>(d / 100 % 100),
                                                                     static_cast<unsigned>(d / 10'000));
      // Added, so that a leap second is the first one of the next day.
      const auto at = !day ? day
                           : civil_time::from_unix(day->unix_seconds() + **clock / 1000,
                                                   static_cast<std::uint32_t>(**clock % 1000 * 1'000'000));
      if (!at) {
        return reloco::unexpected(error::bad_message);
      }
      out.time = *at;
    }
    return out;
  }
};

/** @brief Writes a sentence. What does not fit, or is not allowed in one, is told by `finish`. */
class RELOCO_POINTER writer {
public:
  /** @brief @p name: with the talker, without `$`. */
  writer(span<char> out RELOCO_LIFETIMEBOUND, string_view name) noexcept : out_(out) {
    put('$');
    text(name);
  }
  writer &field(string_view value) noexcept RELOCO_LIFETIMEBOUND {
    put(',');
    text(value);
    return *this;
  }
  /** @brief @p value units of 10^-@p decimals: `field(-1234, 2)` writes -12.34. */
  writer &field(std::int64_t value, unsigned decimals = 0) noexcept RELOCO_LIFETIMEBOUND {
    put(',');
    std::uint64_t rest =
        value < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(value) : static_cast<std::uint64_t>(value);
    array<char, 24> digits{};
    std::size_t n = 0;
    wrong_ = wrong_ || decimals > 18;
    for (; !wrong_ && (rest != 0 || n <= decimals); rest /= 10U) {
      digits[n++] = static_cast<char>('0' + rest % 10U);
    }
    if (value < 0) {
      put('-');
    }
    for (; n != 0; --n) {
      if (n == decimals) {
        put('.');
      }
      put(digits[n - 1]);
    }
    return *this;
  }

  /** @brief The whole sentence, with the checksum and the end of the line. `capacity_exceeded` if there is too little
   * room, `invalid_argument` if a field has a character that means something else there. */
  [[nodiscard]] result<string_view> finish() noexcept {
    const std::size_t end = size_;
    const unsigned sum = size_ == 0 || size_ > out_.size()
                             ? 0U
                             : detail::checksum(string_view(span<const char>(out_.first(end))).substr(1));
    constexpr string_view hex = "0123456789ABCDEF";
    put('*');
    put(hex[sum / 16U]);
    put(hex[sum % 16U]);
    put('\r');
    put('\n');
    if (wrong_) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (size_ > out_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return string_view(span<const char>(out_.first(size_)));
  }

private:
  void put(char c) noexcept {
    if (size_ < out_.size()) {
      out_[size_] = c;
    }
    ++size_;
  }
  void text(string_view s) noexcept {
    for (const char c : s) {
      wrong_ = wrong_ || c < ' ' || c > '~' || c == ',' || c == '*' || c == '$' || c == '!' || c == '\\';
      put(c);
    }
  }
  span<char> out_;
  std::size_t size_{0};
  bool wrong_{false};
};

} // namespace reloco::nmea
