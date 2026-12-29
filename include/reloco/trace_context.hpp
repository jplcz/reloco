// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file trace_context.hpp
 * @brief Which request a piece of work belongs to, across services: the `traceparent` and `tracestate` headers of W3C
 * Trace Context, which OpenTelemetry and most tracing systems understand.
 *
 * @code
 * auto from = reloco::trace_context::parse(header("traceparent"));          // result
 * auto mine = from ? from->child(random) : reloco::trace_context::start(random);      // a new span
 * log(mine.trace_id_text().view());                                        // the same in all services
 * auto text = mine.to_text();                                              // for the requests that follow from it
 * request.header("traceparent", text.view());
 * @endcode
 *
 * - `random` is a generator as in `random.hpp`. The numbers need not be secret, but must not repeat: seed it well.
 * - If the header is missing or wrong, begin a new trace and drop `tracestate` as well.
 * - `tracestate` has notes of the tracing systems. Send it on as it is, or with your own one changed by
 *   `set_trace_state`.
 * - Who sends a request chooses these numbers. Do not use them to decide what is allowed.
 */

#include "array.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "hex.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace detail {
/** @brief Text of a fixed size. */
template <std::size_t N> class fixed_text {
public:
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_));
  }
  [[nodiscard]] span<char> room() & noexcept RELOCO_LIFETIMEBOUND { return text_.as_span(); }

private:
  array<char, N> text_{};
};
} // namespace detail

/** @brief The trace, and the piece of work (span) in it. */
class trace_context {
public:
  using trace_id_type = array<std::byte, 16>;
  using span_id_type = array<std::byte, 8>;
  static constexpr std::size_t text_size = 55;

  /** @brief A new trace. */
  template <typename Rng> [[nodiscard]] static trace_context start(Rng &random, bool sampled = true) noexcept {
    trace_context c;
    do {
      fill(random, c.trace_id_.as_span());
    } while (is_zero(c.trace_id_.as_span()));
    c.new_span(random);
    c.set_sampled(sampled);
    return c;
  }
  /** @brief From the numbers. `invalid_argument` if one of them is 0. */
  [[nodiscard]] static result<trace_context> from_parts(const trace_id_type &trace, const span_id_type &span_id,
                                                        bool sampled) noexcept {
    trace_context c;
    c.trace_id_ = trace;
    c.span_id_ = span_id;
    c.set_sampled(sampled);
    if (is_zero(c.trace_id_.as_span()) || is_zero(c.span_id_.as_span())) {
      return reloco::unexpected(error::invalid_argument);
    }
    return c;
  }
  /** @brief Reads a `traceparent` header, also of a later version. `bad_message` if it is wrong. */
  [[nodiscard]] static result<trace_context> parse(string_view text) noexcept {
    trace_context c;
    array<std::byte, 1> version{};
    array<std::byte, 1> flags{};
    if (text.size() < text_size || text[2] != '-' || text[35] != '-' || text[52] != '-' ||
        !field(text, 0, version.as_span()) || !field(text, 3, c.trace_id_.as_span()) ||
        !field(text, 36, c.span_id_.as_span()) || !field(text, 53, flags.as_span())) {
      return reloco::unexpected(error::bad_message);
    }
    const bool longer = text.size() > text_size;
    if (version[0] == std::byte{0xFF} || (longer && (version[0] == std::byte{0} || text[text_size] != '-')) ||
        is_zero(c.trace_id_.as_span()) || is_zero(c.span_id_.as_span())) {
      return reloco::unexpected(error::bad_message);
    }
    c.flags_ = flags[0] & known_flags;
    return c;
  }

  /** @brief A new piece of work in the same trace, which this one caused. */
  template <typename Rng> [[nodiscard]] trace_context child(Rng &random) const noexcept {
    trace_context c = *this;
    c.new_span(random);
    return c;
  }

  [[nodiscard]] const trace_id_type &trace_id() const noexcept RELOCO_LIFETIMEBOUND { return trace_id_; }
  [[nodiscard]] const span_id_type &span_id() const noexcept RELOCO_LIFETIMEBOUND { return span_id_; }
  /** @brief Whether the caller records this trace, which is a hint to do so as well. */
  [[nodiscard]] bool sampled() const noexcept { return (flags_ & sampled_flag) != std::byte{0}; }
  void set_sampled(bool sampled) noexcept { flags_ = sampled ? flags_ | sampled_flag : flags_ & ~sampled_flag; }

  /** @brief The `traceparent` header. */
  [[nodiscard]] detail::fixed_text<text_size> to_text() const noexcept {
    detail::fixed_text<text_size> out;
    const span<char> to = out.room();
    to.fill('-');
    to[0] = '0';
    to[1] = '0';
    (void)hex_encode(trace_id_.as_span(), to.subspan(3, 32));
    (void)hex_encode(span_id_.as_span(), to.subspan(36, 16));
    const array<std::byte, 1> flags{flags_};
    (void)hex_encode(flags.as_span(), to.subspan(53, 2));
    return out;
  }
  [[nodiscard]] detail::fixed_text<32> trace_id_text() const noexcept {
    detail::fixed_text<32> out;
    (void)hex_encode(trace_id_.as_span(), out.room());
    return out;
  }
  [[nodiscard]] detail::fixed_text<16> span_id_text() const noexcept {
    detail::fixed_text<16> out;
    (void)hex_encode(span_id_.as_span(), out.room());
    return out;
  }

  [[nodiscard]] friend bool operator==(const trace_context &a, const trace_context &b) noexcept {
    return a.trace_id_ == b.trace_id_ && a.span_id_ == b.span_id_ && a.flags_ == b.flags_;
  }
  [[nodiscard]] friend bool operator!=(const trace_context &a, const trace_context &b) noexcept { return !(a == b); }

private:
  static constexpr std::byte sampled_flag{1};
  static constexpr std::byte known_flags{3}; // the second: the trace id is random

  trace_context() noexcept = default;

  template <typename Rng> static void fill(Rng &random, span<std::byte> out) noexcept {
    for (std::size_t i = 0; i < out.size();) {
      std::uint64_t v = next_u64(random);
      for (std::size_t k = 0; k < 8 && i < out.size(); ++k, ++i, v >>= 8U) {
        out[i] = static_cast<std::byte>(v & 0xFFU);
      }
    }
  }
  template <typename Rng> void new_span(Rng &random) noexcept {
    do {
      fill(random, span_id_.as_span());
    } while (is_zero(span_id_.as_span()));
  }
  [[nodiscard]] static bool is_zero(span<const std::byte> s) noexcept {
    std::byte any{0};
    for (const std::byte b : s) {
      any |= b;
    }
    return any == std::byte{0};
  }
  /** @brief Reads hexadecimal digits, of which the large letters are not allowed here. */
  [[nodiscard]] static bool field(string_view text, std::size_t at, span<std::byte> out) noexcept {
    const string_view digits = text.substr(at, out.size() * 2);
    for (const char c : digits) {
      if (c >= 'A' && c <= 'F') {
        return false;
      }
    }
    return hex_decode(digits, out).has_value();
  }

  trace_id_type trace_id_{};
  span_id_type span_id_{};
  std::byte flags_{0};
};

namespace detail {
/** @brief Takes the next `key=value` of a `tracestate` header; without spaces around it, and never an empty one. */
[[nodiscard]] constexpr string_view next_trace_state(string_view &rest RELOCO_LIFETIMEBOUND) noexcept {
  string_view one;
  while (one.empty() && !rest.empty()) {
    const std::size_t end = rest.find(',');
    one = rest.substr(0, end).trim_ascii();
    rest = end == string_view::npos ? string_view() : rest.substr(end + 1);
  }
  return one;
}
[[nodiscard]] constexpr bool is_trace_state_key(string_view key) noexcept {
  std::size_t at = 0;
  for (const char c : key) {
    const bool first = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (!first && (at == 0 || (c != '_' && c != '-' && c != '*' && c != '/' && c != '@'))) {
      return false;
    }
    ++at;
  }
  return at != 0 && at <= 256;
}
[[nodiscard]] constexpr bool is_trace_state_value(string_view value) noexcept {
  for (const char c : value) {
    if (c < ' ' || c > '~' || c == ',' || c == '=') {
      return false;
    }
  }
  return !value.empty() && value.size() <= 256 && value[value.size() - 1] != ' ';
}
} // namespace detail

/** @brief The value of @p key in a `tracestate` header. */
[[nodiscard]] constexpr optional<string_view> find_trace_state(string_view state RELOCO_LIFETIMEBOUND,
                                                               string_view key) noexcept {
  while (!state.empty()) {
    const string_view one = detail::next_trace_state(state);
    const std::size_t equals = one.find('=');
    if (equals != string_view::npos && one.substr(0, equals) == key) {
      return one.substr(equals + 1);
    }
  }
  return nullopt;
}

/**
 * @brief Writes the `tracestate` header @p state to @p out, with @p key at the front and any older value of it gone.
 * What does not fit is left out from the end, as the standard has it, and so is what comes after the 32nd entry.
 * 512 characters are what every system passes on.
 *
 * `invalid_argument` for a key or a value that is not allowed, `capacity_exceeded` if not even they fit.
 */
[[nodiscard]] inline result<string_view> set_trace_state(string_view state, string_view key, string_view value,
                                                         span<char> out RELOCO_LIFETIMEBOUND) noexcept {
  if (!detail::is_trace_state_key(key) || !detail::is_trace_state_value(value)) {
    return reloco::unexpected(error::invalid_argument);
  }
  if (key.size() + value.size() + 1U > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  std::size_t n = 0;
  const auto put = [&out, &n](string_view text) noexcept {
    for (const char c : text) {
      out[n++] = c;
    }
  };
  put(key);
  put("=");
  put(value);
  for (unsigned entries = 1; !state.empty() && entries < 32; ++entries) {
    const string_view one = detail::next_trace_state(state);
    const std::size_t equals = one.find('=');
    if (equals == string_view::npos || one.substr(0, equals) == key) {
      --entries;
      continue;
    }
    if (one.size() + 1U > out.size() - n) {
      break;
    }
    put(",");
    put(one);
  }
  return string_view(span<const char>(out.first(n)));
}

} // namespace reloco
