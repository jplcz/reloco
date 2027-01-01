// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file civil_time.hpp
 * @brief Dates and times of day in UTC: from and to seconds since 1970, and the texts of RFC 3339
 * (`2026-12-26T17:21:14Z`, also TOML's and JSON's) and HTTP (`Sat, 26 Dec 2026 17:21:14 GMT`).
 *
 * @code
 * auto now = reloco::civil_time::now();                          // result<civil_time>
 * auto text = now->to_rfc3339();                                 // civil_text, which holds the characters
 * auto when = reloco::civil_time::parse_rfc3339("2026-12-26T18:21:14.5+01:00");   // in UTC afterwards
 * auto age = now->unix_seconds() - when->unix_seconds();
 * header(w, "Last-Modified", when->to_http_date().view());
 * @endcode
 *
 * The calendar is the Gregorian one, also before it was introduced, for the years 0 to 9999, as RFC 3339 has it. As on
 * every Unix clock a day has 86,400 seconds: a leap second in a text (`23:59:60`) becomes the second after it. For
 * time zones, see `time_zone.hpp`. `now` is there on hosted systems only.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_str.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>
#if __STDC_HOSTED__ && !defined(RELOCO_KERNEL)
#include <ctime>
#endif

namespace reloco {

/** @brief A short text made by `civil_time`. */
class civil_text {
public:
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_).first(size_));
  }

private:
  friend class civil_time;
  void put(char c) noexcept { text_[size_++] = c; }
  void put(string_view text) noexcept {
    span<char>(text_).subspan(size_, text.size()).copy_from(span<const char>(text));
    size_ += text.size();
  }
  void put_number(std::uint32_t value, unsigned digits) noexcept {
    size_ += digits;
    for (unsigned i = 1; i <= digits; ++i, value /= 10U) {
      text_[size_ - i] = static_cast<char>('0' + value % 10U);
    }
  }
  array<char, 40> text_{};
  std::size_t size_{0};
};

enum class weekday : std::uint8_t { sunday, monday, tuesday, wednesday, thursday, friday, saturday };

/** @brief A date and time of day in UTC, to the nanosecond. Default: the start of 1970. */
class civil_time {
public:
  constexpr civil_time() noexcept = default;

  /** @brief `invalid_argument` for a date or time that does not exist: June 31, 24:00:00. */
  [[nodiscard]] static result<civil_time> from_parts(int year, unsigned month, unsigned day, unsigned hour = 0,
                                                     unsigned minute = 0, unsigned second = 0,
                                                     std::uint32_t nanos = 0) noexcept {
    if (year < 0 || year > 9999 || month < 1 || month > 12 || day < 1 || day > days_in_month(year, month) ||
        hour > 23 || minute > 59 || second > 59 || nanos > 999'999'999U) {
      return reloco::unexpected(error::invalid_argument);
    }
    civil_time t;
    t.seconds_ =
        days_from_civil(year, month, day) * 86'400 + static_cast<std::int64_t>(hour * 3600U + minute * 60U + second);
    t.nanos_ = nanos;
    return t;
  }
  /** @brief @p seconds after 1970 began, or before it. `out_of_range` outside the years 0 to 9999. */
  [[nodiscard]] static result<civil_time> from_unix(std::int64_t seconds, std::uint32_t nanos = 0) noexcept {
    if (seconds < min_seconds || seconds > max_seconds || nanos > 999'999'999U) {
      return reloco::unexpected(error::out_of_range);
    }
    civil_time t;
    t.seconds_ = seconds;
    t.nanos_ = nanos;
    return t;
  }
#if __STDC_HOSTED__ && !defined(RELOCO_KERNEL)
  /** @brief What the system's clock says, which may be set back or wrong; measure with `instant` instead. */
  [[nodiscard]] static result<civil_time> now() noexcept {
#if defined(TIME_UTC)
    std::timespec ts{};
    RELOCO_UNSAFE("writes ts") {
      if (std::timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        return reloco::unexpected(error::unsupported_operation);
      }
    }
    return from_unix(static_cast<std::int64_t>(ts.tv_sec), static_cast<std::uint32_t>(ts.tv_nsec));
#else // MinGW's older C library: whole seconds
    RELOCO_UNSAFE("takes a null pointer, for the result alone") {
      return from_unix(static_cast<std::int64_t>(std::time(nullptr)));
    }
#endif
  }
#endif

  /** @brief Reads `2026-12-26T17:21:14Z`: also with a fraction, an offset such as `+01:00`, and `t`, `z` or a space.
   * Digits beyond the nanosecond are dropped. */
  [[nodiscard]] RELOCO_API static result<civil_time> parse_rfc3339(string_view text) noexcept;
  /** @brief Reads an HTTP date (RFC 9110, 5.6.7), in the form in use and in the two old ones. A year of two digits
   * more than 50 years after @p current_year is taken as one of the past. */
  [[nodiscard]] RELOCO_API static result<civil_time> parse_http_date(string_view text,
                                                                     int current_year = 2026) noexcept;

  [[nodiscard]] constexpr std::int64_t unix_seconds() const noexcept { return seconds_; }
  [[nodiscard]] constexpr std::uint32_t nanosecond() const noexcept { return nanos_; }
  [[nodiscard]] constexpr int year() const noexcept { return date().year; }
  [[nodiscard]] constexpr unsigned month() const noexcept { return date().month; } ///< 1 to 12
  [[nodiscard]] constexpr unsigned day() const noexcept { return date().day; }     ///< 1 to 31
  [[nodiscard]] constexpr unsigned hour() const noexcept { return second_of_day() / 3600U; }
  [[nodiscard]] constexpr unsigned minute() const noexcept { return second_of_day() / 60U % 60U; }
  [[nodiscard]] constexpr unsigned second() const noexcept { return second_of_day() % 60U; }
  [[nodiscard]] constexpr reloco::weekday weekday() const noexcept {
    return static_cast<reloco::weekday>((days() + days_to_year_0 + 6) % 7); // 0000-01-01 was a Saturday
  }

  /** @brief `2026-12-26T17:21:14Z`, with 3, 6 or 9 digits of a fraction if there is one. */
  [[nodiscard]] RELOCO_API civil_text to_rfc3339() const noexcept;
  /** @brief The same moment as clocks show it that are @p offset_minutes before UTC: `2026-12-26T18:21:14+01:00`. In
   * UTC if that is not in the years 0 to 9999, or the offset is a day or more. */
  [[nodiscard]] RELOCO_API civil_text to_rfc3339(int offset_minutes) const noexcept;
  /** @brief `Sat, 26 Dec 2026 17:21:14 GMT`; the fraction is dropped. */
  [[nodiscard]] RELOCO_API civil_text to_http_date() const noexcept;

  [[nodiscard]] static constexpr bool is_leap_year(int year) noexcept {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  }
  /** @brief @p month from 1 to 12; 0 for another. */
  [[nodiscard]] static constexpr unsigned days_in_month(int year, unsigned month) noexcept {
    if (month < 1 || month > 12) {
      return 0;
    }
    if (month == 2) {
      return is_leap_year(year) ? 29 : 28;
    }
    return month == 4 || month == 6 || month == 9 || month == 11 ? 30 : 31;
  }

  friend constexpr bool operator==(const civil_time &a, const civil_time &b) noexcept {
    return a.seconds_ == b.seconds_ && a.nanos_ == b.nanos_;
  }
  friend constexpr bool operator!=(const civil_time &a, const civil_time &b) noexcept { return !(a == b); }
  friend constexpr bool operator<(const civil_time &a, const civil_time &b) noexcept {
    return a.seconds_ < b.seconds_ || (a.seconds_ == b.seconds_ && a.nanos_ < b.nanos_);
  }
  friend constexpr bool operator>(const civil_time &a, const civil_time &b) noexcept { return b < a; }
  friend constexpr bool operator<=(const civil_time &a, const civil_time &b) noexcept { return !(b < a); }
  friend constexpr bool operator>=(const civil_time &a, const civil_time &b) noexcept { return !(a < b); }

private:
  RELOCO_API void put_date_and_time(civil_text &out) const noexcept;
  struct calendar_date {
    int year;
    unsigned month;
    unsigned day;
  };
  static constexpr std::int64_t days_to_year_0 = 719'528; // from 0000-01-01 to 1970-01-01
  static constexpr std::int64_t min_seconds = -days_to_year_0 * 86'400;
  static constexpr std::int64_t max_seconds = 2'932'897LL * 86'400 - 1; // the end of 9999

  // Counts in years that begin in March, so that the leap day is a year's last.
  [[nodiscard]] static constexpr std::int64_t days_from_civil(int year, unsigned month, unsigned day) noexcept {
    const std::int64_t y = year + 400 - (month <= 2 ? 1 : 0); // not negative
    const std::int64_t m = month <= 2 ? month + 9 : month - 3;
    return y * 365 + y / 4 - y / 100 + y / 400 + (153 * m + 2) / 5 + day - 1 - 719'468 - 146'097;
  }
  [[nodiscard]] constexpr calendar_date date() const noexcept {
    const std::int64_t z = days() + 719'468 + 146'097; // from March 1 of the year -400
    const std::int64_t era = z / 146'097;
    const std::int64_t of_era = z % 146'097;
    const std::int64_t y = (of_era - of_era / 1460 + of_era / 36'524 - of_era / 146'096) / 365;
    const std::int64_t of_year = of_era - (365 * y + y / 4 - y / 100);
    const std::int64_t m = (5 * of_year + 2) / 153;
    const auto month = static_cast<unsigned>(m < 10 ? m + 3 : m - 9);
    return {static_cast<int>(y + (era - 1) * 400 + (month <= 2 ? 1 : 0)), month,
            static_cast<unsigned>(of_year - (153 * m + 2) / 5 + 1)};
  }
  [[nodiscard]] constexpr std::int64_t days() const noexcept {
    return (seconds_ - min_seconds) / 86'400 - days_to_year_0;
  }
  [[nodiscard]] constexpr unsigned second_of_day() const noexcept {
    return static_cast<unsigned>((seconds_ - min_seconds) % 86'400);
  }

  std::int64_t seconds_{0};
  std::uint32_t nanos_{0};
};

/** @brief `from_str<civil_time>`: RFC 3339. */
template <> struct from_str_traits<civil_time> {
  static result<civil_time> parse(string_view text) noexcept { return civil_time::parse_rfc3339(text); }
};

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "civil_time.ipp"
#endif

} // namespace reloco
