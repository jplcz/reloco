// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file civil_time.ipp
 * @brief Out-of-line bodies for `civil_time.hpp`. Included from `civil_time.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace detail {

inline constexpr string_view month_names("JanFebMarAprMayJunJulAugSepOctNovDec");
inline constexpr string_view day_names("Sunday   Monday   Tuesday  WednesdayThursday Friday   Saturday ");

/** @brief Takes a text apart from its start. After the first piece that is not there, nothing is. */
class RELOCO_POINTER date_reader {
public:
  explicit date_reader(string_view text RELOCO_LIFETIMEBOUND) noexcept : left_(text) {}

  /** @brief Exactly @p digits digits. */
  unsigned number(unsigned digits) noexcept {
    unsigned value = 0;
    for (unsigned i = 0; i < digits; ++i) {
      const char c = next();
      ok_ = ok_ && c >= '0' && c <= '9';
      value = ok_ ? value * 10U + static_cast<unsigned>(c - '0') : 0U;
    }
    return value;
  }
  void expect(string_view text) noexcept {
    ok_ = ok_ && left_.starts_with(text);
    left_ = ok_ ? left_.substr(text.size()) : left_;
  }
  [[nodiscard]] bool take(char c) noexcept {
    if (!ok_ || !left_.starts_with(c)) {
      return false;
    }
    left_ = left_.substr(1);
    return true;
  }
  /** @brief The number of the month whose short name comes next. */
  unsigned month() noexcept {
    for (unsigned m = 0; ok_ && m < 12; ++m) {
      if (left_.starts_with(month_names.substr(m * 3U, 3))) {
        left_ = left_.substr(3);
        return m + 1;
      }
    }
    ok_ = false;
    return 0;
  }
  [[nodiscard]] string_view left() const noexcept { return left_; }
  [[nodiscard]] bool ended() const noexcept { return ok_ && left_.empty(); }
  void fail() noexcept { ok_ = false; }

private:
  char next() noexcept {
    if (left_.empty()) {
      ok_ = false;
      return '\0';
    }
    const char c = left_[0];
    left_ = left_.substr(1);
    return c;
  }
  string_view left_;
  bool ok_{true};
};

} // namespace detail

RELOCO_API result<civil_time> civil_time::parse_rfc3339(string_view text) noexcept {
  detail::date_reader in(text);
  const unsigned year = in.number(4);
  in.expect(string_view("-"));
  const unsigned month = in.number(2);
  in.expect(string_view("-"));
  const unsigned day = in.number(2);
  if (!in.take('T') && !in.take('t')) {
    in.expect(string_view(" "));
  }
  const unsigned hour = in.number(2);
  in.expect(string_view(":"));
  const unsigned minute = in.number(2);
  in.expect(string_view(":"));
  const unsigned second = in.number(2);
  std::uint32_t nanos = 0;
  if (in.take('.')) {
    std::uint32_t unit = 100'000'000U;
    nanos = in.number(1) * unit;
    while (!in.left().empty() && in.left()[0] >= '0' && in.left()[0] <= '9') {
      unit /= 10U;
      nanos += in.number(1) * unit;
    }
  }
  std::int64_t offset = 0;
  if (!in.take('Z') && !in.take('z')) {
    const bool behind = in.take('-');
    if (!behind) {
      in.expect(string_view("+"));
    }
    const unsigned hours = in.number(2);
    in.expect(string_view(":"));
    const unsigned minutes = in.number(2);
    if (hours > 23 || minutes > 59) {
      in.fail();
    }
    offset = static_cast<std::int64_t>(hours * 3600U + minutes * 60U) * (behind ? -1 : 1);
  }
  if (!in.ended() || second > 60) {
    return reloco::unexpected(error::invalid_argument);
  }
  const bool leap = second == 60;
  const result<civil_time> local =
      from_parts(static_cast<int>(year), month, day, hour, minute, leap ? 59U : second, leap ? 0U : nanos);
  if (!local) {
    return reloco::unexpected(local.error());
  }
  const std::int64_t utc = local->seconds_ - offset;
  if (leap && (utc - min_seconds + 1) % 86'400 != 0) {
    return reloco::unexpected(error::invalid_argument); // leap seconds end a day in UTC
  }
  return from_unix(utc + (leap ? 1 : 0), local->nanos_);
}

RELOCO_API result<civil_time> civil_time::parse_http_date(string_view text, int current_year) noexcept {
  // "Sun, 06 Nov 1994 08:49:37 GMT", "Sunday, 06-Nov-94 08:49:37 GMT" or "Sun Nov  6 08:49:37 1994"
  std::size_t named = 7;
  bool whole = false;
  for (std::size_t d = 0; d < 7 && named == 7; ++d) {
    const string_view name = detail::day_names.substr(d * 9U, 9).trim_ascii();
    whole = text.starts_with(name);
    if (whole || text.starts_with(name.substr(0, 3))) {
      named = d;
      text = text.substr(whole ? name.size() : 3U);
    }
  }
  if (named == 7) {
    return reloco::unexpected(error::invalid_argument);
  }
  detail::date_reader in(text);
  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  const bool comma = in.take(',');
  in.expect(string_view(" "));
  if (comma) {
    day = in.number(2);
    in.expect(whole ? string_view("-") : string_view(" "));
    month = in.month();
    in.expect(whole ? string_view("-") : string_view(" "));
    year = static_cast<int>(in.number(whole ? 2 : 4));
    if (whole) {
      year += current_year / 100 * 100;
      year -= year > current_year + 50 ? 100 : 0;
    }
  } else {
    month = in.month();
    in.expect(string_view(" "));
    day = in.take(' ') ? in.number(1) : in.number(2);
  }
  in.expect(string_view(" "));
  const unsigned hour = in.number(2);
  in.expect(string_view(":"));
  const unsigned minute = in.number(2);
  in.expect(string_view(":"));
  const unsigned second = in.number(2);
  in.expect(string_view(" "));
  if (comma) {
    in.expect(string_view("GMT"));
  } else {
    year = static_cast<int>(in.number(4));
  }
  if (!in.ended() || second > 60) {
    return reloco::unexpected(error::invalid_argument);
  }
  const result<civil_time> t = from_parts(year, month, day, hour, minute, second == 60 ? 59U : second);
  if (!t || static_cast<std::size_t>(t->weekday()) != named) {
    return reloco::unexpected(error::invalid_argument);
  }
  return second == 60 ? from_unix(t->seconds_ + 1) : t;
}

RELOCO_API void civil_time::put_date_and_time(civil_text &out) const noexcept {
  const calendar_date d = date();
  out.put_number(static_cast<std::uint32_t>(d.year), 4);
  out.put('-');
  out.put_number(d.month, 2);
  out.put('-');
  out.put_number(d.day, 2);
  out.put('T');
  out.put_number(hour(), 2);
  out.put(':');
  out.put_number(minute(), 2);
  out.put(':');
  out.put_number(second(), 2);
  if (nanos_ != 0) {
    const bool micros = nanos_ % 1'000U == 0;
    const bool millis = nanos_ % 1'000'000U == 0;
    out.put('.');
    out.put_number(millis ? nanos_ / 1'000'000U : micros ? nanos_ / 1'000U : nanos_, millis ? 3 : micros ? 6 : 9);
  }
}

RELOCO_API civil_text civil_time::to_rfc3339() const noexcept {
  civil_text out;
  put_date_and_time(out);
  out.put('Z');
  return out;
}

RELOCO_API civil_text civil_time::to_rfc3339(int offset_minutes) const noexcept {
  const auto shown = from_unix(seconds_ + std::int64_t{offset_minutes} * 60, nanos_);
  if (!shown || offset_minutes <= -1440 || offset_minutes >= 1440) {
    return to_rfc3339();
  }
  civil_text out;
  shown->put_date_and_time(out);
  const auto minutes = static_cast<std::uint32_t>(offset_minutes < 0 ? -offset_minutes : offset_minutes);
  out.put(offset_minutes < 0 ? '-' : '+');
  out.put_number(minutes / 60, 2);
  out.put(':');
  out.put_number(minutes % 60, 2);
  return out;
}

RELOCO_API civil_text civil_time::to_http_date() const noexcept {
  const calendar_date d = date();
  civil_text out;
  out.put(detail::day_names.substr(static_cast<std::size_t>(weekday()) * 9U, 3));
  out.put(string_view(", "));
  out.put_number(d.day, 2);
  out.put(' ');
  out.put(detail::month_names.substr((d.month - 1U) * std::size_t{3}, 3));
  out.put(' ');
  out.put_number(static_cast<std::uint32_t>(d.year), 4);
  out.put(' ');
  out.put_number(hour(), 2);
  out.put(':');
  out.put_number(minute(), 2);
  out.put(':');
  out.put_number(second(), 2);
  out.put(string_view(" GMT"));
  return out;
}
