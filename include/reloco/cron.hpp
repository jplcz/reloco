// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file cron.hpp
 * @brief Work at times of the calendar, as in a crontab: `30 2 * * mon-fri` is half past two on working days.
 *
 * @code
 * auto nightly = reloco::cron_schedule::parse("30 2 * * *");           // result<cron_schedule>
 * auto when = nightly->next_after(reloco::civil_time::now().value());  // optional<civil_time>
 *
 * // in a task, with a timer_queue whose ticks are milliseconds:
 * reloco::calendar_clock calendar(1000);
 * calendar.set(timers.now(), time_from_the_network);            // and again whenever it is known better
 * reloco::cron_timer job(*nightly, calendar.at(timers.now()).value());
 * for (;;) {
 *   const auto wait = calendar.ticks(job.wait(calendar.at(timers.now()).value()));
 *   (void)co_await reloco::sleep_until(timers, timers.now() + wait);
 *   if (job.take(calendar.at(timers.now()).value())) back_up();
 * }
 * @endcode
 *
 * A schedule has five fields: minute, hour, day of the month, month and day of the week; or six, with the second
 * before them. A field is `*`, a number, a range `1-5`, one of these with a step (`10-50/20`: 10, 30 and 50; a star and
 * `/15`: 0, 15, 30 and 45), or a list of them with commas. Months and days of the week have names, too (`jan`, `mon`);
 * Sunday is 0 and 7. `@yearly`, `@monthly`, `@weekly`, `@daily` and `@hourly` stand for whole schedules.
 *
 * As in cron, if both days are given, one of them is enough: `0 0 13 * fri` is every 13th and every Friday. A field
 * that begins with `*` does not count as given.
 *
 * Times are in UTC, at a fixed offset from it, or those of a `time_zone`:
 *
 * @code
 * const auto zone = reloco::time_zone::parse("CET-1CEST,M3.5.0,M10.5.0/3");  // must live as long as the timer
 * reloco::cron_timer job(*nightly, now, *zone);
 * @endcode
 *
 * Where clocks are set forward, what would have been in the hour that is left out is done at that moment. Where they
 * are set back, what was done in the hour that comes twice is not done again. But if the field of the hours begins with
 * `*`, the work is done all the time, as if clocks had not been set. Nothing here allocates or reads a clock.
 */

#include "bit_ops.hpp"
#include "cell.hpp"
#include "civil_time.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "from_str.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "string_view.hpp"
#include "time_zone.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace reloco {

/** @brief Which times of the calendar are meant; see the file comment. */
class cron_schedule {
public:
  /** @brief `invalid_argument` for what is not a schedule, and for one that never comes, such as February 30. */
  [[nodiscard]] static result<cron_schedule> parse(string_view text) noexcept {
    text = trimmed(text);
    if (text.starts_with('@')) {
      text = meaning_of(text.substr(1));
    }
    const std::size_t count = count_fields(text);
    if (count != 5 && count != 6) {
      return reloco::unexpected(error::invalid_argument);
    }
    cron_schedule s;
    for (std::size_t i = 6 - count; i < 6; ++i) {
      const string_view field = take_field(text);
      const auto bits = read_field(field, static_cast<kind>(i));
      if (!bits) {
        return reloco::unexpected(bits.error());
      }
      s.set(static_cast<kind>(i), *bits, field.starts_with('*'));
    }
    if (!s.can_come()) {
      return reloco::unexpected(error::invalid_argument);
    }
    return s;
  }

  /** @brief Whether the second that @p t is in is one of the times, @p utc_offset_minutes east of UTC. */
  [[nodiscard]] bool matches(const civil_time &t, int utc_offset_minutes = 0) const noexcept {
    const auto local = shifted(t.unix_seconds(), std::int64_t{utc_offset_minutes} * 60);
    return local.has_value() && has(seconds_, local->second()) && has(minutes_, local->minute()) &&
           has(hours_, local->hour()) && has(months_, local->month()) &&
           has(days_of(local->year(), local->month()), local->day());
  }

  /** @brief The first of the times that is after @p t, in UTC; nothing after the year 9999. */
  [[nodiscard]] optional<civil_time> next_after(const civil_time &t, int utc_offset_minutes = 0) const noexcept {
    return next_at(t.unix_seconds(), std::int64_t{utc_offset_minutes} * 60);
  }

  /** @brief Whether the second that @p t is in, in UTC, is one of the times in @p zone. */
  [[nodiscard]] bool matches(const civil_time &t, const time_zone &zone) const noexcept {
    const auto before = civil_time::from_unix(t.unix_seconds() - 1);
    const auto next = before ? next_after(*before, zone) : nullopt;
    return next.has_value() && next->unix_seconds() == t.unix_seconds();
  }

  /** @brief The first of the times in @p zone that is after @p t, both in UTC; see the file comment for what happens
   * when clocks are set. */
  [[nodiscard]] optional<civil_time> next_after(const civil_time &t, const time_zone &zone) const noexcept {
    auto from = civil_time::from_unix(t.unix_seconds() + 1);
    while (from) {
      const zone_period p = zone.period_at(*from);
      const std::int64_t offset = p.offset.seconds;
      std::int64_t first = from->unix_seconds();
      if (!is_any_hour_ && p.begin.has_value()) {
        const std::int64_t begin = p.begin->unix_seconds();
        const auto before = civil_time::from_unix(begin - 1);
        const std::int64_t old = before ? std::int64_t{zone.at(*before).seconds} : offset;
        if (first == begin && old < offset) {
          const auto left_out = next_at(first - 1, old);
          if (left_out.has_value() && left_out->unix_seconds() - begin < offset - old) {
            return p.begin;
          }
        }
        first = std::max(first, begin + old - offset); // after what comes twice
      }
      const auto next = next_at(first - 1, offset);
      if (!p.end.has_value() || (next.has_value() && *next < *p.end)) {
        return next;
      }
      from = *p.end;
    }
    return nullopt;
  }

  friend bool operator==(const cron_schedule &a, const cron_schedule &b) noexcept {
    return a.seconds_ == b.seconds_ && a.minutes_ == b.minutes_ && a.hours_ == b.hours_ && a.days_ == b.days_ &&
           a.months_ == b.months_ && a.weekdays_ == b.weekdays_ && a.either_day_ == b.either_day_ &&
           a.is_any_hour_ == b.is_any_hour_;
  }
  friend bool operator!=(const cron_schedule &a, const cron_schedule &b) noexcept { return !(a == b); }

private:
  /** @brief The first of the times after @p t, with clocks that are @p offset seconds before UTC. */
  [[nodiscard]] optional<civil_time> next_at(std::int64_t t, std::int64_t offset) const noexcept {
    const auto first = civil_time::from_parts(0, 1, 1); // clocks may show the year before, in which nothing is planned
    const auto from = civil_time::from_unix(std::max(t + offset + 1, first ? first->unix_seconds() : t));
    if (!from) {
      return nullopt;
    }
    int year = from->year();
    unsigned month = from->month();
    unsigned day = from->day();
    if (has(months_, month) && has(days_of(year, month), day)) {
      const unsigned time = time_from(from->hour(), from->minute(), from->second());
      if (time != not_today) {
        return at(year, month, day, time, offset);
      }
    }
    for (++day; year <= 9999; day = 1) {
      if (has(months_, month)) {
        day = next(days_of(year, month), day);
        if (day != none) {
          return at(year, month, day, time_from(0, 0, 0), offset);
        }
      }
      if (++month > 12) {
        month = 1;
        ++year;
      }
    }
    return nullopt;
  }

  enum class kind : std::uint8_t { second, minute, hour, day, month, weekday };
  struct limits {
    unsigned low;
    unsigned high;
  };
  static constexpr unsigned none = 64;
  static constexpr unsigned not_today = 86'400;

  cron_schedule() noexcept = default;

  // ---- sets of numbers below 64, one bit each

  [[nodiscard]] static bool has(std::uint64_t set, unsigned i) noexcept { return ((set >> i) & 1U) != 0; }
  /** @brief The first number in @p set from @p i on, or `none`. */
  [[nodiscard]] static unsigned next(std::uint64_t set, unsigned i) noexcept {
    const std::uint64_t rest = i >= 64 ? 0 : (set >> i) << i;
    return rest == 0 ? none : trailing_zeros(rest);
  }

  // ---- reading

  [[nodiscard]] static bool is_space(char c) noexcept { return c == ' ' || c == '\t'; }
  [[nodiscard]] static string_view trimmed(string_view text RELOCO_LIFETIMEBOUND) noexcept {
    while (!text.empty() && is_space(text[0])) {
      text = text.substr(1);
    }
    while (!text.empty() && is_space(text[text.size() - 1])) {
      text = text.substr(0, text.size() - 1);
    }
    return text;
  }
  [[nodiscard]] static string_view meaning_of(string_view name) noexcept {
    if (name == "yearly" || name == "annually") {
      return "0 0 1 1 *";
    }
    if (name == "monthly") {
      return "0 0 1 * *";
    }
    if (name == "weekly") {
      return "0 0 * * 0";
    }
    if (name == "daily" || name == "midnight") {
      return "0 0 * * *";
    }
    return name == "hourly" ? string_view("0 * * * *") : string_view();
  }
  [[nodiscard]] static std::size_t count_fields(string_view text) noexcept {
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
      n += !is_space(text[i]) && (i == 0 || is_space(text[i - 1])) ? 1U : 0U;
    }
    return n;
  }
  /** @brief The part of @p text up to the first character that @p ends says, which is dropped, too. */
  [[nodiscard]] static string_view take_until(string_view &text, char end) noexcept {
    std::size_t n = 0;
    while (n < text.size() && text[n] != end) {
      ++n;
    }
    const string_view part = text.substr(0, n);
    text = text.substr(std::min(n + 1, text.size()));
    return part;
  }
  [[nodiscard]] static string_view take_field(string_view &text) noexcept {
    std::size_t n = 0;
    while (n < text.size() && !is_space(text[n])) {
      ++n;
    }
    const string_view field = text.substr(0, n);
    text = trimmed(text.substr(n));
    return field;
  }

  [[nodiscard]] static limits limits_of(kind k) noexcept {
    switch (k) {
    case kind::hour:
      return {0, 23};
    case kind::day:
      return {1, 31};
    case kind::month:
      return {1, 12};
    case kind::weekday:
      return {0, 6};
    default:
      return {0, 59};
    }
  }
  /** @brief A number of up to three digits. */
  [[nodiscard]] static optional<unsigned> read_number(string_view text) noexcept {
    if (text.empty() || text.size() > 3) {
      return nullopt;
    }
    unsigned n = 0;
    for (const char c : text) {
      if (c < '0' || c > '9') {
        return nullopt;
      }
      n = n * 10 + static_cast<unsigned>(c - '0');
    }
    return n;
  }
  /** @brief A number, or a name of a month or a day of the week. */
  [[nodiscard]] static optional<unsigned> read_value(string_view text, kind k) noexcept {
    const string_view names = k == kind::month     ? string_view("janfebmaraprmayjunjulaugsepoctnovdec")
                              : k == kind::weekday ? string_view("sunmontuewedthufrisat")
                                                   : string_view();
    if (text.size() == 3) {
      for (std::size_t i = 0; i < names.size(); i += 3) {
        if (names.substr(i, 3).eq_ignore_ascii_case(text)) {
          return static_cast<unsigned>(i / 3) + limits_of(k).low;
        }
      }
    }
    return read_number(text);
  }
  [[nodiscard]] static result<std::uint64_t> read_field(string_view field, kind k) noexcept {
    std::uint64_t all = 0;
    const std::size_t commas = static_cast<std::size_t>(std::count(field.begin(), field.end(), ','));
    for (std::size_t i = 0; i <= commas; ++i) {
      const std::uint64_t some = read_item(take_until(field, ','), k);
      if (some == 0) {
        return reloco::unexpected(error::invalid_argument);
      }
      all |= some;
    }
    return all;
  }
  /** @brief One item of a list; an empty set if it is wrong. */
  [[nodiscard]] static std::uint64_t read_item(string_view item, kind k) noexcept {
    const limits range = limits_of(k);
    const unsigned highest = k == kind::weekday ? 7 : range.high; // 7 is Sunday again
    const bool has_step = item.find('/') != string_view::npos;
    string_view rest = item;
    string_view values = take_until(rest, '/');
    const auto step = has_step ? read_number(rest) : optional<unsigned>(1U);
    if (!step.has_value() || *step == 0) {
      return 0;
    }
    unsigned low = range.low;
    unsigned high = range.high;
    if (values != "*") {
      const bool is_range = values.find('-') != string_view::npos;
      const auto first = read_value(take_until(values, '-'), k);
      const auto last = is_range ? read_value(values, k) : first;
      if (!first.has_value() || !last.has_value()) {
        return 0;
      }
      low = *first;
      // `5/10` goes on to the end, and `fri-sun` ends with the Sunday after it.
      high = is_range ? *last : has_step ? std::max(low, range.high) : low;
      if (k == kind::weekday && is_range && high == 0 && low != 0) {
        high = 7;
      }
      if (low < range.low || high > highest || low > high) {
        return 0;
      }
    }
    std::uint64_t set = 0;
    for (unsigned i = low; i <= high; i += *step) {
      set |= std::uint64_t{1} << (k == kind::weekday ? i % 7 : i);
    }
    return set;
  }
  void set(kind k, std::uint64_t bits, bool is_any) noexcept {
    switch (k) {
    case kind::second:
      seconds_ = bits;
      break;
    case kind::minute:
      minutes_ = bits;
      break;
    case kind::hour:
      hours_ = static_cast<std::uint32_t>(bits);
      is_any_hour_ = is_any;
      break;
    case kind::day:
      days_ = static_cast<std::uint32_t>(bits);
      either_day_ = !is_any;
      break;
    case kind::month:
      months_ = static_cast<std::uint16_t>(bits);
      break;
    case kind::weekday:
      weekdays_ = static_cast<std::uint8_t>(bits);
      either_day_ = either_day_ && !is_any;
      break;
    }
  }
  [[nodiscard]] bool can_come() const noexcept {
    if (either_day_) {
      return true;
    }
    for (unsigned month = 1; month <= 12; ++month) {
      if (has(months_, month) && next(days_, 1) <= civil_time::days_in_month(2000, month)) {
        return true; // on each day of the week, in some year
      }
    }
    return false;
  }

  // ---- finding

  /** @brief The days of a month. */
  [[nodiscard]] std::uint32_t days_of(int year, unsigned month) const noexcept {
    const auto first = civil_time::from_parts(year, month, 1);
    unsigned weekday = first ? static_cast<unsigned>(first->weekday()) : 0;
    std::uint32_t set = 0;
    for (unsigned day = 1; day <= civil_time::days_in_month(year, month); ++day) {
      const bool by_day = has(days_, day);
      const bool by_weekday = has(weekdays_, weekday);
      if (either_day_ ? by_day || by_weekday : by_day && by_weekday) {
        set |= std::uint32_t{1} << day;
      }
      weekday = weekday == 6 ? 0 : weekday + 1;
    }
    return set;
  }
  /** @brief The first time of day from this one on, in seconds, or `not_today`. */
  [[nodiscard]] unsigned time_from(unsigned hour, unsigned minute, unsigned second) const noexcept {
    const unsigned h = next(hours_, hour);
    if (h == hour) {
      unsigned m = next(minutes_, minute);
      if (m == minute) {
        const unsigned s = next(seconds_, second);
        if (s != none) {
          return compose(h, m, s);
        }
        m = next(minutes_, minute + 1);
      }
      if (m != none) {
        return compose(h, m, next(seconds_, 0));
      }
    }
    const unsigned later = h == hour ? next(hours_, hour + 1) : h;
    return later == none ? not_today : compose(later, next(minutes_, 0), next(seconds_, 0));
  }
  [[nodiscard]] static unsigned compose(unsigned h, unsigned m, unsigned s) noexcept { return h * 3600 + m * 60 + s; }

  [[nodiscard]] static optional<civil_time> shifted(std::int64_t seconds, std::int64_t offset,
                                                    std::int64_t more = 0) noexcept {
    const auto t = civil_time::from_unix(seconds + offset + more);
    return t ? optional<civil_time>(*t) : nullopt;
  }
  [[nodiscard]] static optional<civil_time> at(int year, unsigned month, unsigned day, unsigned time,
                                               std::int64_t offset) noexcept {
    const auto midnight = civil_time::from_parts(year, month, day);
    return midnight ? shifted(midnight->unix_seconds(), -offset, time) : nullopt;
  }

  std::uint64_t seconds_{1};
  std::uint64_t minutes_{0};
  std::uint32_t hours_{0};
  std::uint32_t days_{0};
  std::uint16_t months_{0};
  std::uint8_t weekdays_{0};
  bool either_day_{false};
  bool is_any_hour_{false};
};

template <> struct from_str_traits<cron_schedule> {
  static result<cron_schedule> parse(string_view text) noexcept { return cron_schedule::parse(text); }
};

/** @brief Says when the work of a schedule is due, from a clock that is asked again and again and may be set meanwhile.
 *
 * Work that is late is done once, however often it was missed. If it is later than `catch_up`, or the clock was set
 * back by more than that, the clock was set rather than the work late: then only the times since `catch_up` ago count.
 */
class cron_timer {
public:
  /** @brief The first time is the one after @p now. */
  cron_timer(const cron_schedule &schedule, const civil_time &now, int utc_offset_minutes = 0,
             duration catch_up = duration::from_hours(1)) noexcept
      : schedule_(schedule), next_(schedule.next_after(now, utc_offset_minutes)), latest_(now), catch_up_(catch_up),
        offset_(utc_offset_minutes) {}
  /** @brief With the clocks of @p zone. */
  cron_timer(const cron_schedule &schedule, const civil_time &now, const time_zone &zone RELOCO_LIFETIMEBOUND,
             duration catch_up = duration::from_hours(1)) noexcept
      : schedule_(schedule), next_(schedule.next_after(now, zone)), latest_(now), catch_up_(catch_up), zone_(zone) {}

  /** @brief When the work is due next. */
  [[nodiscard]] optional<civil_time> next() const noexcept { return next_; }

  /** @brief How long to wait before `take`: at most @p longest, so that a clock that was set is noticed. */
  [[nodiscard]] duration wait(const civil_time &now, duration longest = duration::from_mins(1)) const noexcept {
    return next_.has_value() ? std::min(between(now, *next_), longest) : longest;
  }

  /** @brief If the work is due at @p now, the time that it was planned for; plans the next. */
  [[nodiscard]] optional<civil_time> take(const civil_time &now) noexcept {
    if (between(now, latest_) > catch_up_) {
      restart(now);
      return nullopt;
    }
    if (latest_ < now) {
      latest_ = now;
    }
    if (!next_.has_value() || now < *next_) {
      return nullopt;
    }
    optional<civil_time> due = next_;
    if (between(*due, now) > catch_up_) {
      due = next_after(before(now, catch_up_));
    }
    next_ = next_after(now);
    return due.has_value() && *due <= now ? due : nullopt;
  }

  /** @brief Forgets what was planned: the next time is the one after @p now. */
  void restart(const civil_time &now) noexcept {
    next_ = next_after(now);
    latest_ = now;
  }
  /** @brief When the clocks of a place change, if there is no `time_zone`: @p minutes east of UTC from now on. */
  void set_utc_offset(int minutes, const civil_time &now) noexcept {
    zone_ = nullopt;
    offset_ = minutes;
    restart(now);
  }

private:
  [[nodiscard]] optional<civil_time> next_after(const civil_time &t) const noexcept {
    return zone_.has_value() ? schedule_.next_after(t, *zone_) : schedule_.next_after(t, offset_);
  }
  /** @brief From @p a to @p b; 0 if that is not later. */
  [[nodiscard]] static duration between(const civil_time &a, const civil_time &b) noexcept {
    if (b <= a) {
      return {};
    }
    const auto seconds = static_cast<std::uint64_t>(b.unix_seconds()) - static_cast<std::uint64_t>(a.unix_seconds());
    return (duration::from_secs(seconds) + duration::from_nanos(b.nanosecond()))
        .saturating_sub(duration::from_nanos(a.nanosecond()));
  }
  /** @brief The time @p d before @p t, or @p t if there is none. */
  [[nodiscard]] static civil_time before(const civil_time &t, duration d) noexcept {
    const std::uint64_t seconds = d.as_secs() + (d.subsec_nanos() != 0 ? 1U : 0U);
    const auto earlier = civil_time::from_unix(t.unix_seconds() - static_cast<std::int64_t>(seconds), t.nanosecond());
    return earlier ? *earlier : t;
  }

  cron_schedule schedule_;
  optional<civil_time> next_;
  civil_time latest_;
  duration catch_up_;
  int offset_{0};
  optional<const time_zone &> zone_{};
};

/** @brief Tells the time of the calendar from a count of ticks, such as that of a `timer_queue`, once it was set.
 *
 * It is shared by who sets it and who reads it, so all is `const`; not by threads. */
class calendar_clock {
public:
  /** @brief @p ticks_per_second is 1 to 1,000,000,000. */
  explicit calendar_clock(std::uint32_t ticks_per_second) noexcept : rate_(ticks_per_second) {
    RELOCO_ASSERT(ticks_per_second != 0 && ticks_per_second <= 1'000'000'000U, "calendar_clock: wrong rate");
  }

  /** @brief It is @p t at @p tick. */
  void set(std::uint64_t tick, const civil_time &t) const noexcept { known_.set(known{tick, t, true}); }
  [[nodiscard]] bool is_set() const noexcept { return known_.get().is_set; }

  /** @brief The time at @p tick. `not_initialized` before `set`. */
  [[nodiscard]] result<civil_time> at(std::uint64_t tick) const noexcept {
    const known k = known_.get();
    if (!k.is_set) {
      return reloco::unexpected(error::not_initialized);
    }
    const bool is_later = tick >= k.tick;
    const std::uint64_t ticks = is_later ? tick - k.tick : k.tick - tick;
    const std::uint64_t seconds = ticks / rate_;
    if (seconds > std::uint64_t{1} << 40) {
      return reloco::unexpected(error::out_of_range);
    }
    const auto whole = static_cast<std::int64_t>(seconds);
    const auto part = static_cast<std::int64_t>(ticks % rate_ * second / rate_);
    std::int64_t nanos = std::int64_t{k.time.nanosecond()} + (is_later ? part : -part);
    std::int64_t carry = 0;
    if (nanos < 0) {
      nanos += second;
      carry = -1;
    } else if (nanos >= std::int64_t{second}) {
      nanos -= second;
      carry = 1;
    }
    return civil_time::from_unix(k.time.unix_seconds() + (is_later ? whole : -whole) + carry,
                                 static_cast<std::uint32_t>(nanos));
  }
  /** @brief The ticks in @p d, rounded up; the most that there can be if it is too long. */
  [[nodiscard]] std::uint64_t ticks(duration d) const noexcept {
    const std::uint64_t part = (std::uint64_t{d.subsec_nanos()} * rate_ + second - 1) / second;
    constexpr std::uint64_t most = (std::numeric_limits<std::uint64_t>::max)();
    return d.as_secs() > (most - part) / rate_ ? most : d.as_secs() * rate_ + part;
  }

private:
  static constexpr std::uint32_t second = 1'000'000'000U;
  struct known {
    std::uint64_t tick{0};
    civil_time time{};
    bool is_set{false};
  };
  cell<known> known_{};
  std::uint32_t rate_;
};

} // namespace reloco
