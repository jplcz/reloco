// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file metrics.hpp
 * @brief Counters and gauges, and a writer for the text that Prometheus and others collect: with `histogram.hpp`, what
 * a program needs to say how it is doing.
 *
 * @code
 * struct server_metrics {
 *   reloco::counter requests;                              // only grows
 *   reloco::gauge connections;                             // goes up and down
 *   reloco::histogram<> latency;                           // nanoseconds
 * };
 * static server_metrics stats;
 * stats.requests.add();                                    // any thread; one atomic addition
 *
 * reloco::prometheus_writer w(buffer);                     // span<char>
 * w.counter("http_requests_total", "Requests answered.", stats.requests);
 * w.gauge("http_connections", "Open now.", stats.connections, {{{"port", "80"}}});
 * w.histogram("http_seconds", "Time to answer.", stats.latency, bounds, 9);  // in 10^-9 of what the name says
 * auto text = w.finish();                                  // result<string_view>, or capacity_exceeded
 *
 * // and as a route of io::http_server:
 * co_await co_await c.respond(200, reloco::prometheus_writer::content_type, *text);
 * @endcode
 *
 * There is no list of all metrics that they would have to sign up to: write those you have, where you know them.
 * A name with several sets of labels has to be written in one go; what it is and its description then come only once.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "histogram.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string_view.hpp"
#include "sync_atomic.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace reloco {

/** @brief A number that only grows, and wraps around when it is full, which whoever collects it understands. */
class counter {
public:
  constexpr counter() noexcept = default;
  counter(const counter &) = delete;
  counter &operator=(const counter &) = delete;
  ~counter() = default;

  void add(std::size_t n = 1) const noexcept { value_.fetch_add(n, std::memory_order_relaxed); }
  [[nodiscard]] std::size_t value() const noexcept { return value_.load(std::memory_order_relaxed); }

private:
  mutable sync_atomic<std::size_t> value_{0};
};

/** @brief A number that goes up and down: a temperature, or how many of something there are. */
class gauge {
public:
  constexpr gauge() noexcept = default;
  gauge(const gauge &) = delete;
  gauge &operator=(const gauge &) = delete;
  ~gauge() = default;

  void set(std::ptrdiff_t v) const noexcept { value_.store(v, std::memory_order_relaxed); }
  void add(std::ptrdiff_t n = 1) const noexcept { value_.fetch_add(n, std::memory_order_relaxed); }
  void sub(std::ptrdiff_t n = 1) const noexcept { value_.fetch_sub(n, std::memory_order_relaxed); }
  [[nodiscard]] std::ptrdiff_t value() const noexcept { return value_.load(std::memory_order_relaxed); }

private:
  mutable sync_atomic<std::ptrdiff_t> value_{0};
};

/** @brief Counts one in a gauge as long as it lives. */
class RELOCO_POINTER [[nodiscard]] gauge_guard {
public:
  explicit gauge_guard(const gauge &g RELOCO_LIFETIMEBOUND) noexcept : gauge_(g) { g.add(); }
  gauge_guard(const gauge_guard &) = delete;
  gauge_guard &operator=(const gauge_guard &) = delete;
  ~gauge_guard() { gauge_.sub(); }

private:
  const gauge &gauge_;
};

/** @brief Says which of several a value belongs to. */
struct RELOCO_POINTER metric_label {
  string_view name;
  string_view value; ///< Any text.
};

/** @brief Writes metrics as text; see the file comment. The first mistake is kept: `finish` gives it. */
class RELOCO_POINTER prometheus_writer {
public:
  static constexpr string_view content_type{"text/plain; version=0.0.4; charset=utf-8"};
  using labels = span<const metric_label>;

  explicit prometheus_writer(span<char> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  /** @brief By custom, the name of a counter ends in `_total`. */
  void counter(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help, const reloco::counter &c,
               labels with = {}) noexcept {
    value(name, help, "counter", c.value(), false, with, 0);
  }
  void counter(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help, std::uint64_t v,
               labels with = {}) noexcept {
    value(name, help, "counter", v, false, with, 0);
  }
  void gauge(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help, const reloco::gauge &g,
             labels with = {}) noexcept {
    gauge(name, help, std::int64_t{g.value()}, with);
  }
  /** @brief @p v in units of 10^-@p digits: 2150 with 2 is 21.5. */
  void gauge(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help, std::int64_t v, labels with = {},
             unsigned digits = 0) noexcept {
    const auto magnitude = v < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
    value(name, help, "gauge", magnitude, v < 0, with, digits);
  }

  /**
   * @brief How many values are not above each of @p bounds, which ascend. The values and the bounds are in units of
   * 10^-@p digits of what the text shows: 9 for nanoseconds that are to be seconds.
   *
   * The buckets of a `histogram` are its own, so a value that is within its precision above a bound may count as below
   * it, or the other way round; and the sum, which it does not keep, is worked out from the middles of the buckets.
   */
  template <unsigned Precision, unsigned Bits, typename Count>
  void histogram(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help,
                 const reloco::histogram<Precision, Bits, Count> &h, span<const std::uint64_t> bounds,
                 unsigned digits = 0, labels with = {}) noexcept {
    introduce(name, help, "histogram");
    std::size_t next = 0;
    std::uint64_t count = 0;
    std::uint64_t sum = 0;
    auto each = [&](const typename reloco::histogram<Precision, Bits, Count>::bucket &b) noexcept {
      const std::uint64_t middle = saturating_sum(b.low, (b.high - b.low) / 2);
      while (next < bounds.size() && middle > bounds[next]) {
        bucket(name, with, bounds[next], digits, count);
        ++next;
      }
      count += b.count;
      sum += middle * b.count; // wraps, as counters do
    };
    h.for_each_bucket(each);
    for (; next < bounds.size(); ++next) {
      bucket(name, with, bounds[next], digits, count);
    }
    line(name, "_bucket", with, "+Inf");
    end_line(count, false, 0);
    line(name, "_sum", with, {});
    end_line(sum, false, digits);
    line(name, "_count", with, {});
    end_line(count, false, 0);
  }

  /** @brief The text, or `capacity_exceeded`, or `invalid_argument` for a name that is none. */
  [[nodiscard]] result<string_view> finish() const noexcept RELOCO_LIFETIMEBOUND {
    if (!status_) {
      return reloco::unexpected(status_.error());
    }
    return string_view(span<const char>(out_.first(at_)));
  }

private:
  [[nodiscard]] static bool is_name(string_view s, bool colon) noexcept {
    bool good = !s.empty() && !(s[0] >= '0' && s[0] <= '9');
    for (const char c : s) {
      good = good && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                      (colon && c == ':'));
    }
    return good;
  }
  void value(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help, string_view type, std::uint64_t v,
             bool negative, labels with, unsigned digits) noexcept {
    introduce(name, help, type);
    line(name, {}, with, {});
    end_line(v, negative, digits);
  }
  void introduce(string_view name RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view help, string_view type) noexcept {
    if (name == last_) {
      return;
    }
    if (!is_name(name, true)) {
      fail(error::invalid_argument);
    }
    last_ = name;
    put("# HELP ");
    put(name);
    put(" ");
    escape(help, false);
    put("\n# TYPE ");
    put(name);
    put(" ");
    put(type);
    put("\n");
  }
  void bucket(string_view name, labels with, std::uint64_t bound, unsigned digits, std::uint64_t count) noexcept {
    array<char, 32> text{};
    line(name, "_bucket", with, number(bound, digits, text.as_span()));
    end_line(count, false, 0);
  }
  /** @brief All before the value; @p le is the bound of a bucket. */
  void line(string_view name, string_view suffix, labels with, string_view le) noexcept {
    put(name);
    put(suffix);
    bool first = true;
    for (const metric_label &l : with) {
      if (!is_name(l.name, false)) {
        fail(error::invalid_argument);
      }
      label(l, first);
      first = false;
    }
    if (!le.empty()) {
      label({"le", le}, first);
      first = false;
    }
    if (!first) {
      put("}");
    }
    put(" ");
  }
  void label(const metric_label &l, bool first) noexcept {
    put(first ? "{" : ",");
    put(l.name);
    put("=\"");
    escape(l.value, true);
    put("\"");
  }
  void end_line(std::uint64_t v, bool negative, unsigned digits) noexcept {
    array<char, 32> text{};
    if (negative) {
      put("-");
    }
    put(number(v, digits, text.as_span()));
    put("\n");
  }
  /** @brief @p v / 10^@p digits, without zeros at the end. */
  [[nodiscard]] static string_view number(std::uint64_t v, unsigned digits,
                                          span<char> room RELOCO_LIFETIMEBOUND) noexcept {
    std::size_t at = room.size();
    bool wanted = false; // whether a digit behind the point has to be there
    digits = digits < 20 ? digits : 20;
    for (; digits != 0; --digits) {
      const auto d = static_cast<unsigned>(v % 10U);
      v /= 10U;
      if (d != 0 || wanted) {
        --at;
        room[at] = static_cast<char>('0' + d);
        wanted = true;
      }
    }
    if (wanted) {
      --at;
      room[at] = '.';
    }
    do {
      --at;
      room[at] = static_cast<char>('0' + static_cast<unsigned>(v % 10U));
      v /= 10U;
    } while (v != 0 && at != 0);
    return string_view(span<const char>(room.subspan(at)));
  }
  void escape(string_view text, bool quotes) noexcept {
    for (std::size_t i = 0; i < text.size(); ++i) {
      const char c = text[i];
      if (c == '\\') {
        put("\\\\");
      } else if (c == '\n') {
        put("\\n");
      } else if (quotes && c == '"') {
        put("\\\"");
      } else {
        put(text.substr(i, 1));
      }
    }
  }
  void put(string_view s) noexcept {
    if (!status_) {
      return;
    }
    if (out_.size() - at_ < s.size()) {
      fail(error::capacity_exceeded);
      return;
    }
    out_.subspan(at_, s.size()).copy_from(s.as_span());
    at_ += s.size();
  }
  void fail(error e) noexcept {
    if (status_) {
      status_ = reloco::unexpected(e);
    }
  }

  span<char> out_;
  std::size_t at_{0};
  string_view last_{};
  result<void> status_{};
};

} // namespace reloco
