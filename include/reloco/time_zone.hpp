// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file time_zone.hpp
 * @brief What the clocks of a place show, now, in the past and in the future: the rules of POSIX, in one line of text,
 * and the files of the time zone database (TZif, RFC 9636).
 *
 * @code
 * auto home = reloco::time_zone::parse("CET-1CEST,M3.5.0,M10.5.0/3");        // result<time_zone>
 * auto paris = reloco::time_zone::from_tzif(bytes);                          // /usr/share/zoneinfo/Europe/Paris
 *
 * auto local = home->to_local(now);                                          // result<local_time>
 * local->wall.hour(), local->offset.name                                     // 18, "CET"
 * local->to_rfc3339()                                                        // 2026-12-26T18:21:14+01:00
 *
 * auto wall = reloco::civil_time::from_parts(2027, 3, 28, 2, 30);            // what a person has typed
 * auto when = home->find(*wall);                                             // result<local_match>
 * when->kind                                                                 // skipped: clocks go from 2 to 3
 * when->first                                                                // 2027-03-28T01:30:00Z, 3:30 there
 * @endcode
 *
 * - **A rule** says how it is now, and is good for a device that stays where it is: no file is needed, and it is right
 *   until a government changes it. `parse` takes what POSIX has in the variable `TZ`, with hours up to 167 as
 *   in RFC 9636. A name of summer time must have its dates; some systems guess them.
 * - **A file** has all changes of the past, and a rule for the future. `from_tzif` checks it once and copies nothing:
 *   the bytes have to stay. Damaged ones fail with `bad_message`, and files that count leap seconds (`right/`) with
 *   `unsupported_operation`.
 *
 * A wall time is a `civil_time` too, one whose hour is that of the place; only the names tell them apart, so keep it
 * in a `local_time` where you can. Nothing allocates. Names of zones such as `Europe/Paris` mean nothing here: finding
 * the file is up to you. `cron_schedule` can follow a time zone.
 */

#include "array.hpp"
#include "byte_cursor.hpp"
#include "civil_time.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_str.hpp"
#include "inline_string.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "saturating.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief How far the clocks of a place are from UTC, and how that is called. */
struct zone_offset {
  std::int32_t seconds{0}; ///< East of UTC is positive.
  bool is_daylight{false};
  inline_string<15> name{}; ///< `CEST`; or `+0530` where nobody has a name for it.

  friend bool operator==(const zone_offset &a, const zone_offset &b) noexcept {
    return a.seconds == b.seconds && a.is_daylight == b.is_daylight && a.name.view() == b.name.view();
  }
  friend bool operator!=(const zone_offset &a, const zone_offset &b) noexcept { return !(a == b); }
};

/** @brief What clocks show at a place. */
struct local_time {
  civil_time wall{}; ///< The date and the time of day there.
  zone_offset offset{};

  /** @brief The same moment in UTC. */
  [[nodiscard]] result<civil_time> utc() const noexcept {
    return civil_time::from_unix(wall.unix_seconds() - offset.seconds, wall.nanosecond());
  }
  /** @brief `2026-12-26T18:21:14+01:00`. An offset with seconds, as before 1972, is given in whole minutes, as there is
   * no other way; the moment stays right. */
  [[nodiscard]] civil_text to_rfc3339() const noexcept {
    const auto t = utc();
    return (t ? *t : wall).to_rfc3339(offset.seconds / 60);
  }
};

/** @brief From when until when clocks have the same offset and name. */
struct zone_period {
  optional<civil_time> begin{}; ///< None: always, before the end.
  optional<civil_time> end{};   ///< The moment of the next change. None: for ever.
  zone_offset offset{};
};

/** @brief How often clocks show a time. */
enum class local_match_kind : std::uint8_t {
  once,
  twice,   ///< Clocks were set back: `first` is before that, and `last` after it.
  skipped, ///< Clocks were set forward over it. Both are as if they had not been: 2:30 is 3:30 then.
};

/** @brief The moments at which clocks show some time. */
struct local_match {
  local_match_kind kind{local_match_kind::once};
  civil_time first{}; ///< In UTC. The one to take if it does not matter.
  civil_time last{};
};

/** @brief See the file comment. One that `from_tzif` made borrows the bytes. */
class RELOCO_POINTER time_zone {
public:
  /** @brief UTC. */
  time_zone() noexcept { standard_.name = literal("UTC"); }

  /** @brief A rule such as `CET-1CEST,M3.5.0,M10.5.0/3` or `<+0530>-5:30`. `invalid_argument`. */
  [[nodiscard]] static result<time_zone> parse(string_view rule) noexcept {
    time_zone z;
    if (!z.read_rule(rule)) {
      return reloco::unexpected(error::invalid_argument);
    }
    return z;
  }

  /** @brief A file of the time zone database; see the file comment. */
  [[nodiscard]] static result<time_zone> from_tzif(span<const std::byte> file RELOCO_LIFETIMEBOUND) noexcept {
    time_zone z;
    RELOCO_ASSIGN_OR_RETURN(const header first, read_header(file));
    header h = first;
    span<const std::byte> body = file.subspan(header_size);
    std::size_t width = 4;
    if (first.version != 0) { // the first part is there for old programs, and the second has all
      const std::size_t skip = first.size(width);
      if (skip > body.size()) {
        return reloco::unexpected(error::bad_message);
      }
      body = body.subspan(skip);
      RELOCO_ASSIGN_OR_RETURN(h, read_header(body));
      body = body.subspan(header_size);
      width = 8;
    }
    if (h.leaps != 0) {
      return reloco::unexpected(error::unsupported_operation);
    }
    if (h.types == 0 || h.types > 256 || h.letters == 0 || h.size(width) > body.size()) {
      return reloco::unexpected(error::bad_message);
    }
    z.width_ = width;
    auto rest = body;
    auto take = [&rest](std::size_t n) {
      const auto some = rest.first(n);
      rest = rest.subspan(n);
      return some;
    };
    z.times_ = take(saturating_mul(h.times, width));
    z.indexes_ = take(h.times);
    z.types_ = take(saturating_mul(h.types, type_size));
    z.letters_ = take(h.letters);
    if (!z.is_sound()) {
      return reloco::unexpected(error::bad_message);
    }
    z.has_rule_ = false;
    if (width == 8 && !z.read_footer(body.subspan(h.size(width)))) {
      return reloco::unexpected(error::bad_message);
    }
    return z;
  }

  /** @brief The offset at @p t, which is in UTC. */
  [[nodiscard]] zone_offset at(const civil_time &t) const noexcept {
    return offset_of(piece_at(t.unix_seconds()).type);
  }

  /** @brief The time around @p t in which the offset does not change. */
  [[nodiscard]] zone_period period_at(const civil_time &t) const noexcept {
    piece p = piece_at(t.unix_seconds());
    // Files have changes that change nothing.
    while (p.end.has_value()) {
      const piece next = piece_at(*p.end);
      if (!is_same(next.type, p.type)) {
        break;
      }
      p.end = next.end;
    }
    while (p.begin.has_value()) {
      const piece before = piece_at(*p.begin - 1);
      if (!is_same(before.type, p.type)) {
        break;
      }
      p.begin = before.begin;
    }
    return {moment(p.begin), moment(p.end), offset_of(p.type)};
  }
  /** @brief When the offset or its name changes next after @p t. */
  [[nodiscard]] optional<civil_time> next_change(const civil_time &t) const noexcept { return period_at(t).end; }

  /** @brief What clocks show at @p t. `out_of_range` if that is not in the years 0 to 9999. */
  [[nodiscard]] result<local_time> to_local(const civil_time &t) const noexcept {
    local_time local;
    local.offset = at(t);
    RELOCO_ASSIGN_OR_RETURN(local.wall, civil_time::from_unix(t.unix_seconds() + local.offset.seconds, t.nanosecond()));
    return local;
  }

  /** @brief When clocks show @p wall. `out_of_range` if that is not in the years 0 to 9999. */
  [[nodiscard]] result<local_match> find(const civil_time &wall) const noexcept {
    const std::int64_t shown = wall.unix_seconds();
    optional<std::int64_t> first;
    optional<std::int64_t> last;
    optional<std::int64_t> skipped;
    piece p = piece_at(shown - most_offset);
    for (;;) {
      const std::int64_t t = shown - p.offset;
      if ((!p.begin.has_value() || t >= *p.begin) && (!p.end.has_value() || t < *p.end)) {
        first = first.has_value() ? first : optional<std::int64_t>(t);
        last = t;
      }
      if (!p.end.has_value() || *p.end > shown + most_offset) {
        break;
      }
      const piece next = piece_at(*p.end);
      if (t >= *p.end && shown - next.offset < *p.end) {
        skipped = t;
      }
      p = next;
    }
    local_match m;
    if (!first.has_value()) { // then clocks went over it
      first = skipped.has_value() ? skipped : optional<std::int64_t>(shown - p.offset);
      last = first;
      m.kind = local_match_kind::skipped;
    } else if (*first != *last) {
      m.kind = local_match_kind::twice;
    }
    RELOCO_ASSIGN_OR_RETURN(m.first, civil_time::from_unix(*first, wall.nanosecond()));
    RELOCO_ASSIGN_OR_RETURN(m.last, civil_time::from_unix(*last, wall.nanosecond()));
    return m;
  }

private:
  using name_type = inline_string<15>;
  static constexpr std::int64_t most_offset = 26 * 3600; // no offset is that large
  static constexpr std::size_t header_size = 44;
  static constexpr std::size_t type_size = 6;

  /** @brief From when until when something holds, in seconds since 1970. */
  struct piece {
    optional<std::int64_t> begin{};
    optional<std::int64_t> end{};
    std::int32_t offset{0};
    std::uint16_t type{0}; ///< One of the file, or `by_standard` or `by_daylight`.
  };
  static constexpr std::uint16_t by_standard = 256;
  static constexpr std::uint16_t by_daylight = 257;
  struct header {
    std::uint8_t version{0};
    std::size_t is_utc{0};
    std::size_t is_standard{0};
    std::size_t leaps{0};
    std::size_t times{0};
    std::size_t types{0};
    std::size_t letters{0};

    /** @brief The bytes after it, for numbers of @p width bytes. Each count is below 2^24, so this cannot wrap. */
    [[nodiscard]] std::size_t size(std::size_t width) const noexcept {
      return times * (width + 1) + types * type_size + letters + leaps * (width + 4) + is_standard + is_utc;
    }
  };
  /** @brief A day of each year, and a time on it. */
  struct yearly {
    enum class kind : std::uint8_t { no_leap_day, leap_day, weekday };
    kind what{kind::weekday};
    std::uint8_t month{0};
    std::uint8_t week{0};
    std::uint16_t day{0}; ///< Of the week, or of the year: from 1 on (`no_leap_day`) or from 0 on.
    std::int32_t time{2 * 3600};
  };
  struct change {
    std::int64_t at{0};
    bool to_daylight{false};
  };
  static constexpr std::size_t changes_kept = 6; // of three years

  [[nodiscard]] static name_type literal(string_view text) noexcept {
    auto name = name_type::try_create(text);
    return name ? *name : name_type();
  }
  [[nodiscard]] static optional<civil_time> moment(const optional<std::int64_t> &seconds) noexcept {
    if (!seconds.has_value()) {
      return nullopt;
    }
    const auto t = civil_time::from_unix(*seconds);
    return t ? optional<civil_time>(*t) : nullopt;
  }

  // ---- files

  [[nodiscard]] static result<header> read_header(span<const std::byte> bytes) noexcept {
    constexpr std::uint32_t magic = 0x545A'6966U; // TZif
    constexpr std::uint32_t most = 1U << 24U;
    byte_reader in(bytes);
    header h;
    RELOCO_ASSIGN_OR_RETURN(const std::uint32_t first, in.try_read_be<std::uint32_t>());
    RELOCO_ASSIGN_OR_RETURN(h.version, in.try_read_be<std::uint8_t>());
    RELOCO_RETURN_IF_ERROR(in.try_skip(15));
    array<std::uint32_t, 6> counts{};
    for (std::uint32_t &n : counts) {
      RELOCO_ASSIGN_OR_RETURN(n, in.try_read_be<std::uint32_t>());
      if (n >= most) {
        return reloco::unexpected(error::bad_message);
      }
    }
    if (first != magic) {
      return reloco::unexpected(error::bad_message);
    }
    h.is_utc = counts[0];
    h.is_standard = counts[1];
    h.leaps = counts[2];
    h.times = counts[3];
    h.types = counts[4];
    h.letters = counts[5];
    return h;
  }
  /** @brief The number of @p bytes, of which there are 4 or 8, the highest first. */
  [[nodiscard]] static std::int64_t number(span<const std::byte> bytes) noexcept {
    std::uint64_t n = !bytes.empty() && (std::to_integer<unsigned>(bytes[0]) & 0x80U) != 0 ? ~std::uint64_t{0} : 0;
    for (const std::byte b : bytes) {
      n = (n << 8U) | std::to_integer<std::uint64_t>(b);
    }
    return static_cast<std::int64_t>(n);
  }
  [[nodiscard]] std::size_t times() const noexcept { return indexes_.size(); }
  [[nodiscard]] std::int64_t time(std::size_t i) const noexcept {
    return number(times_.subspan(saturating_mul(i, width_), width_));
  }
  [[nodiscard]] span<const std::byte> type(std::size_t i) const noexcept RELOCO_LIFETIMEBOUND {
    return types_.subspan(saturating_mul(i, type_size), type_size);
  }
  /** @brief The name that begins at letter @p at; nothing if it does not end, or is too long. */
  [[nodiscard]] optional<name_type> name_at(std::size_t at) const noexcept {
    name_type name;
    for (std::size_t i = at; i < letters_.size(); ++i) {
      const auto c = std::to_integer<unsigned char>(letters_[i]);
      if (c == 0) {
        return name;
      }
      if (c < 0x20 || c > 0x7E || !name.try_push_back(static_cast<char>(c))) {
        return nullopt;
      }
    }
    return nullopt;
  }
  [[nodiscard]] bool is_sound() const noexcept {
    for (std::size_t i = 0; i < times(); ++i) {
      if ((i != 0 && time(i) <= time(i - 1)) ||
          std::to_integer<std::size_t>(indexes_[i]) * type_size >= types_.size()) {
        return false;
      }
    }
    for (std::size_t i = 0; i < types_.size() / type_size; ++i) {
      const auto t = type(i);
      const std::int64_t seconds = number(t.first(4));
      if (seconds <= -most_offset || seconds >= most_offset || std::to_integer<unsigned>(t[4]) > 1 ||
          !name_at(std::to_integer<std::size_t>(t[5])).has_value()) {
        return false;
      }
    }
    return true;
  }
  /** @brief The rule for the time after the last change: a line between two line ends, perhaps an empty one. */
  [[nodiscard]] bool read_footer(span<const std::byte> bytes) noexcept {
    inline_string<128> line;
    if (bytes.empty() || bytes[0] != std::byte{'\n'}) {
      return false;
    }
    for (std::size_t i = 1; i < bytes.size(); ++i) {
      if (bytes[i] == std::byte{'\n'}) {
        has_rule_ = !line.view().empty();
        return !has_rule_ || read_rule(line.view());
      }
      if (!line.try_push_back(static_cast<char>(std::to_integer<unsigned char>(bytes[i])))) {
        return false;
      }
    }
    return false;
  }
  /** @brief What a `piece::type` is. */
  [[nodiscard]] zone_offset offset_of(std::size_t i) const noexcept {
    if (i >= by_standard) {
      return i == by_standard ? standard_ : daylight_;
    }
    const auto t = type(i);
    const auto name = name_at(std::to_integer<std::size_t>(t[5]));
    zone_offset o;
    o.seconds = static_cast<std::int32_t>(number(t.first(4)));
    o.is_daylight = t[4] != std::byte{0};
    o.name = name.has_value() ? *name : name_type();
    return o;
  }
  [[nodiscard]] bool is_same(std::uint16_t a, std::uint16_t b) const noexcept {
    return a == b || offset_of(a) == offset_of(b);
  }

  // ---- finding

  /** @brief What holds at @p t, between two changes, even if they change nothing. */
  [[nodiscard]] piece piece_at(std::int64_t t) const noexcept {
    std::size_t low = 0; // how many changes are not after t
    for (std::size_t high = times(); low < high;) {
      const std::size_t middle = low + (high - low) / 2;
      if (time(middle) <= t) {
        low = middle + 1;
      } else {
        high = middle;
      }
    }
    piece p;
    if (low == times() && has_rule_) {
      p = by_rule(t);
      if (low != 0 && (!p.begin.has_value() || *p.begin < time(low - 1))) {
        p.begin = time(low - 1);
      }
      return p;
    }
    p.type = low == 0 ? std::uint16_t{0} : std::to_integer<std::uint16_t>(indexes_[low - 1]);
    p.offset = static_cast<std::int32_t>(number(type(p.type).first(4)));
    if (low != 0) {
      p.begin = time(low - 1);
    }
    if (low < times()) {
      p.end = time(low);
    }
    return p;
  }

  /** @brief The changes of a year and its neighbours, in order, without those that change nothing. */
  [[nodiscard]] std::size_t changes_around(int year, array<change, changes_kept> &out) const noexcept {
    std::size_t n = 0;
    for (int y = std::max(year - 1, 0); y <= std::min(year + 1, 9999); ++y) {
      const change start{in_year(starts_, y) - standard_.seconds, true};
      const change end{in_year(ends_, y) - daylight_.seconds, false};
      const bool start_is_first = start.at <= end.at;
      for (const change &c : {start_is_first ? start : end, start_is_first ? end : start}) {
        // Dates with times such as 167:00 can come in another order, or together.
        if (n != 0 && out[n - 1].at >= c.at) {
          if (!c.to_daylight) {
            continue;
          }
          --n;
        }
        if (n == 0 || out[n - 1].to_daylight != c.to_daylight) {
          out[n++] = c;
        }
      }
    }
    return n;
  }
  [[nodiscard]] piece by_rule(std::int64_t t) const noexcept {
    piece p;
    p.type = by_standard;
    p.offset = standard_.seconds;
    if (!has_daylight_) {
      return p;
    }
    const auto local = civil_time::from_unix(t + standard_.seconds);
    const int year = local ? local->year() : t < 0 ? 0 : 9999;
    array<change, changes_kept> all{};
    const std::size_t n = changes_around(year, all);
    bool is_daylight = n == 0 || !all[0].to_daylight;
    for (std::size_t i = 0; i < n; ++i) {
      if (all[i].at > t) {
        p.end = all[i].at;
        break;
      }
      is_daylight = all[i].to_daylight;
      p.begin = all[i].at;
    }
    if (is_daylight) {
      p.type = by_daylight;
      p.offset = daylight_.seconds;
    }
    return p;
  }
  /** @brief @p d in @p year, in seconds since 1970 as clocks show it. */
  [[nodiscard]] static std::int64_t in_year(const yearly &d, int year) noexcept {
    const auto from = civil_time::from_parts(year, d.what == yearly::kind::weekday ? d.month : 1, 1);
    if (!from) {
      return 0;
    }
    std::int64_t day = d.day;
    if (d.what == yearly::kind::no_leap_day) {
      day -= day >= 60 && civil_time::is_leap_year(year) ? 0 : 1; // day 60 is March 1
    } else if (d.what == yearly::kind::weekday) {
      day = (std::int64_t{d.day} + 7 - static_cast<std::int64_t>(from->weekday())) % 7 + (std::int64_t{d.week} - 1) * 7;
      if (day >= civil_time::days_in_month(year, d.month)) {
        day -= 7;
      }
    }
    return from->unix_seconds() + day * 86'400 + d.time;
  }

  /** @brief Whether summer ends when the next one begins, which is how files say that it is always. */
  [[nodiscard]] bool is_daylight_all_year() const noexcept {
    for (int year = 2000; year < 2028; ++year) { // all calendars that there are
      if (in_year(ends_, year) - daylight_.seconds != in_year(starts_, year + 1) - standard_.seconds) {
        return false;
      }
    }
    return true;
  }

  // ---- reading rules

  /** @brief A number of up to @p digits digits, which is not above @p most. */
  [[nodiscard]] static optional<unsigned> take_number(string_view &text, unsigned digits, unsigned most) noexcept {
    unsigned n = 0;
    std::size_t used = 0;
    while (used < text.size() && used < digits && text[used] >= '0' && text[used] <= '9') {
      n = n * 10 + static_cast<unsigned>(text[used] - '0');
      ++used;
    }
    if (used == 0 || n > most) {
      return nullopt;
    }
    text = text.substr(used);
    return n;
  }
  [[nodiscard]] static bool take(string_view &text, char c) noexcept {
    if (!text.starts_with(c)) {
      return false;
    }
    text = text.substr(1);
    return true;
  }
  [[nodiscard]] static bool is_letter(char c) noexcept { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
  /** @brief Three letters or more, or anything of letters, digits and signs in angle brackets. */
  [[nodiscard]] static optional<name_type> take_name(string_view &text) noexcept {
    const bool is_quoted = take(text, '<');
    std::size_t n = 0;
    while (n < text.size() && (is_letter(text[n]) || (is_quoted && ((text[n] >= '0' && text[n] <= '9') ||
                                                                    text[n] == '+' || text[n] == '-')))) {
      ++n;
    }
    auto name = name_type::try_create(text.substr(0, n));
    text = text.substr(n);
    if (n < 3 || !name || (is_quoted && !take(text, '>'))) {
      return nullopt;
    }
    return *name;
  }
  /** @brief `h`, `hh:mm` or `hh:mm:ss`, perhaps with a sign, in seconds. */
  [[nodiscard]] static optional<std::int32_t> take_time(string_view &text, unsigned most_hours) noexcept {
    const bool is_negative = take(text, '-');
    if (!is_negative) {
      (void)take(text, '+');
    }
    const auto hours = take_number(text, 3, most_hours);
    auto minutes = optional<unsigned>(0U);
    auto seconds = optional<unsigned>(0U);
    if (hours.has_value() && take(text, ':')) {
      minutes = take_number(text, 2, 59);
      if (minutes.has_value() && take(text, ':')) {
        seconds = take_number(text, 2, 59);
      }
    }
    if (!hours.has_value() || !minutes.has_value() || !seconds.has_value()) {
      return nullopt;
    }
    const auto n = static_cast<std::int32_t>(*hours * 3600 + *minutes * 60 + *seconds);
    return is_negative ? -n : n;
  }
  /** @brief `,M3.5.0/2`, `,J60` or `,59`. */
  [[nodiscard]] static optional<yearly> take_date(string_view &text) noexcept {
    yearly d;
    if (!take(text, ',')) {
      return nullopt;
    }
    if (take(text, 'M')) {
      const auto month = take_number(text, 2, 12);
      const auto week = take(text, '.') ? take_number(text, 1, 5) : nullopt;
      const auto day = take(text, '.') ? take_number(text, 1, 6) : nullopt;
      if (!month.has_value() || *month == 0 || !week.has_value() || *week == 0 || !day.has_value()) {
        return nullopt;
      }
      d.month = static_cast<std::uint8_t>(*month);
      d.week = static_cast<std::uint8_t>(*week);
      d.day = static_cast<std::uint16_t>(*day);
    } else {
      d.what = take(text, 'J') ? yearly::kind::no_leap_day : yearly::kind::leap_day;
      const auto day = take_number(text, 3, 365);
      if (!day.has_value() || (*day == 0 && d.what == yearly::kind::no_leap_day)) {
        return nullopt;
      }
      d.day = static_cast<std::uint16_t>(*day);
    }
    if (take(text, '/')) {
      const auto time = take_time(text, 167);
      if (!time.has_value()) {
        return nullopt;
      }
      d.time = *time;
    }
    return d;
  }
  [[nodiscard]] bool read_rule(string_view text) noexcept {
    const auto name = take_name(text);
    const auto west = name.has_value() ? take_time(text, 24) : nullopt;
    if (!west.has_value()) {
      return false;
    }
    standard_ = {-*west, false, *name};
    has_daylight_ = !text.empty();
    has_rule_ = true;
    if (!has_daylight_) {
      return true;
    }
    const auto summer = take_name(text);
    if (!summer.has_value()) {
      return false;
    }
    daylight_ = {standard_.seconds + 3600, true, *summer};
    if (!text.starts_with(',')) {
      const auto offset = take_time(text, 24);
      if (!offset.has_value()) {
        return false;
      }
      daylight_.seconds = -*offset;
    }
    const auto start = take_date(text);
    const auto end = start.has_value() ? take_date(text) : nullopt;
    if (!end.has_value() || !text.empty()) {
      return false;
    }
    starts_ = *start;
    ends_ = *end;
    if (is_daylight_all_year()) {
      standard_ = daylight_;
      has_daylight_ = false;
    }
    return true;
  }

  span<const std::byte> times_{};   // when changes are
  span<const std::byte> indexes_{}; // which type each one brings
  span<const std::byte> types_{};
  span<const std::byte> letters_{};
  std::size_t width_{8};
  zone_offset standard_{};
  zone_offset daylight_{};
  yearly starts_{};
  yearly ends_{};
  bool has_daylight_{false};
  bool has_rule_{true};
};

/** @brief `from_str<time_zone>`: a rule. */
template <> struct from_str_traits<time_zone> {
  static result<time_zone> parse(string_view text) noexcept { return time_zone::parse(text); }
};

} // namespace reloco
