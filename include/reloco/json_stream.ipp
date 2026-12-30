// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file json_stream.ipp
 * @brief Out-of-line bodies for `json_stream.hpp`: the JSON writer and reader. Included from `json_stream.hpp`
 * inside `namespace reloco`, guarded on `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`).
 * Never included directly.
 */

namespace detail {

/** @brief The result of scanning a JSON number. */
struct json_number_scan {
  std::size_t end = 0;
  bool valid = false;
  bool integral = true;
  bool negative = false;
  bool overflow = false;
  std::uint64_t magnitude = 0;
};

inline bool json_digit(char c) noexcept { return c >= '0' && c <= '9'; }

/** @brief Scans the RFC 8259 number at @p p in @p t. */
inline json_number_scan json_scan_number(string_view t, std::size_t p) noexcept {
  json_number_scan s;
  const std::size_t n = t.size();
  if (p < n && t[p] == '-') {
    s.negative = true;
    ++p;
  }
  if (p >= n || !json_digit(t[p])) {
    return s;
  }
  if (t[p] == '0') {
    ++p;
  } else {
    while (p < n && json_digit(t[p])) {
      const auto d = static_cast<std::uint64_t>(t[p] - '0');
      if (s.magnitude > (UINT64_MAX - d) / 10) {
        s.overflow = true;
      } else {
        s.magnitude = s.magnitude * 10 + d;
      }
      ++p;
    }
  }
  if (p < n && t[p] == '.') {
    s.integral = false;
    ++p;
    if (p >= n || !json_digit(t[p])) {
      return s;
    }
    while (p < n && json_digit(t[p])) {
      ++p;
    }
  }
  if (p < n && (t[p] == 'e' || t[p] == 'E')) {
    s.integral = false;
    ++p;
    if (p < n && (t[p] == '+' || t[p] == '-')) {
      ++p;
    }
    if (p >= n || !json_digit(t[p])) {
      return s;
    }
    while (p < n && json_digit(t[p])) {
      ++p;
    }
  }
  s.end = p;
  s.valid = true;
  return s;
}

/** @brief The value of four hex digits at @p p, or -1. */
inline long json_hex4(string_view t, std::size_t p) noexcept {
  if (t.size() - p < 4) {
    return -1;
  }
  long v = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    const char c = t[p + i];
    long d = 0;
    if (c >= '0' && c <= '9') {
      d = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      d = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      d = c - 'A' + 10;
    } else {
      return -1;
    }
    v = v * 16 + d;
  }
  return v;
}

/**
 * @brief Reads the `\u` escape (and, for a high surrogate, the low one after it) at @p p, which points at the `u`;
 * advances @p p past it. Returns the code point, or -1 when invalid.
 */
inline long json_unicode_escape(string_view t, std::size_t &p) noexcept {
  const long hi = json_hex4(t, p + 1);
  if (hi < 0 || (hi >= 0xDC00 && hi <= 0xDFFF)) {
    return -1;
  }
  p += 5;
  if (hi < 0xD800 || hi > 0xDBFF) {
    return hi;
  }
  if (t.size() - p < 6 || t[p] != '\\' || t[p + 1] != 'u') {
    return -1;
  }
  const long lo = json_hex4(t, p + 2);
  if (lo < 0xDC00 || lo > 0xDFFF) {
    return -1;
  }
  p += 6;
  return 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
}

/** @brief The character a one-letter escape stands for, or 0. */
inline char json_simple_escape(char c) noexcept {
  switch (c) {
  case '"':
  case '\\':
  case '/':
    return c;
  case 'b':
    return '\b';
  case 'f':
    return '\f';
  case 'n':
    return '\n';
  case 'r':
    return '\r';
  case 't':
    return '\t';
  default:
    return 0;
  }
}

/** @brief Decimal digits of @p v into the end of @p buf; returns the first used index. */
inline std::size_t json_decimal(std::uint64_t v, array<char, 24> &buf) noexcept {
  std::size_t i = buf.size();
  do {
    buf[--i] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v != 0);
  return i;
}

RELOCO_API result<std::size_t> json_format_double_int(std::uint64_t bits, span<char> out) noexcept {
  if (out.size() < json_int_float_chars) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const bool negative = (bits >> 63U) != 0;
  const auto biased = static_cast<unsigned>((bits >> 52U) & 0x7FFU);
  const std::uint64_t fraction = bits & ((std::uint64_t{1} << 52U) - 1U);
  if (biased == 0x7FFU) {
    return std::size_t{0}; // NaN and infinities
  }
  std::size_t len = 0;
  if (negative) {
    out[len++] = '-';
  }
  if (biased == 0 && fraction == 0) { // +-0
    out[len++] = '0';
    out[len++] = '.';
    out[len++] = '0';
    return len;
  }
  if (biased == 0) {
    return reloco::unexpected(error::unsupported_operation); // subnormal: far below the range
  }
  // x = m * 2^e. In units of u = 2^(e-2) (a quarter ulp) x is V = 4m, and the doubles next to it are 4 units
  // above and 4 (or 2, just above a power of two) below. Any decimal strictly closer than half way to either
  // reads back to x, rounding to nearest either way: strtod, and `fixed_point` (whose step is at least an ulp).
  const std::uint64_t m = fraction | (std::uint64_t{1} << 52U);
  const int e = static_cast<int>(biased) - 1075;
  array<char, 24> digits{};
  std::size_t at = digits.size();
  array<char, 48> frac{};
  std::size_t k = 0;
  if (e >= 0) {                     // an integer: written exactly
    if (e == 12 && fraction == 0) { // 2^64, what a 64-bit fixed_point near its top rounds to
      const string_view two64("18446744073709551616");
      for (std::size_t i = two64.size(); i > 0; --i) {
        digits[--at] = two64[i - 1];
      }
    } else if (e > 11) {
      return reloco::unexpected(error::unsupported_operation); // above 2^64
    } else {
      std::uint64_t ip = m << static_cast<unsigned>(e);
      do {
        digits[--at] = static_cast<char>('0' + ip % 10);
        ip /= 10;
      } while (ip != 0);
    }
  } else {
    const auto g = static_cast<unsigned>(2 - e); // fraction bits of V
    if (g > 124) {
      return reloco::unexpected(error::unsupported_operation); // below 2^-70
    }
    using u128 = fixed_int<128, false>; // native where the compiler has it
    const std::uint64_t v = m << 2U;
    std::uint64_t ip = g >= 64 ? 0 : v >> g;
    const u128 one = u128(1U) << g;
    const u128 mask = one - u128(1U);
    u128 rest = u128(v) & mask;
    // After k digits: frac(x) * 10^k = digits + rest / 2^g. Truncating is off by rest / 10^k units, rounding up
    // by (2^g - rest) / 10^k; each must stay under its half gap (gap_lo: 2 or 1 units; gap_hi: 2), times 10^k.
    u128 gap_lo((fraction == 0 && biased > 1) ? 1U : 2U);
    u128 gap_hi(2U);
    bool lo_wide = false; // gap_lo * 10^k >= 2^g: truncating is always close enough (likewise hi_wide)
    bool hi_wide = false;
    while (true) {
      const bool down = lo_wide || rest < gap_lo;
      const bool up = hi_wide || one - rest < gap_hi;
      if (down || up) {
        if (up && (!down || one < (rest << 1U))) { // round up, carrying into the integer part
          std::size_t n = k;
          while (n > 0 && frac[n - 1] == '9') {
            --n;
          }
          k = n;
          if (n == 0) {
            ++ip;
          } else {
            ++frac[n - 1];
          }
        }
        break;
      }
      rest = rest * u128(10U); // < 2^128: rest < 2^g <= 2^124
      frac[k++] = static_cast<char>('0' + static_cast<unsigned>(rest >> g));
      rest = rest & mask;
      if (!lo_wide) {
        gap_lo = gap_lo * u128(10U);
        lo_wide = !(gap_lo < one);
      }
      if (!hi_wide) {
        gap_hi = gap_hi * u128(10U);
        hi_wide = !(gap_hi < one);
      }
    }
    do {
      digits[--at] = static_cast<char>('0' + ip % 10);
      ip /= 10;
    } while (ip != 0);
  }
  while (at < digits.size()) {
    out[len++] = digits[at++];
  }
  out[len++] = '.';
  if (k == 0) {
    out[len++] = '0';
  }
  for (std::size_t i = 0; i < k; ++i) {
    out[len++] = frac[i];
  }
  return len;
}

} // namespace detail

// ---- writer ---------------------------------------------------------------------------------------------------

RELOCO_API void json_writer::emit(span<const std::byte> bytes) noexcept {
  if (status_ && !bytes.empty()) {
    if (auto r = sink_(bytes); !r) {
      status_ = r;
    }
  }
}

RELOCO_API void json_writer::emit_text(string_view text) noexcept { emit(text.as_bytes()); }

RELOCO_API void json_writer::newline(std::size_t level) noexcept {
  emit_text("\n");
  const string_view spaces = "                                ";
  std::size_t n = static_cast<std::size_t>(indent_) * level;
  while (n > 0) {
    const std::size_t k = n < spaces.size() ? n : spaces.size();
    emit_text(spaces.substr(0, k));
    n -= k;
  }
}

RELOCO_API void json_writer::item_prefix() noexcept {
  if (!first_) {
    emit_text(",");
  }
  if (indent_ >= 0) {
    newline(depth_);
  }
  first_ = false;
}

RELOCO_API bool json_writer::before_value() noexcept {
  if (!status_) {
    return false;
  }
  if (depth_ == 0) {
    if (root_done_) {
      fail(error::invalid_state);
      return false;
    }
    return true;
  }
  if (objects_.get(depth_ - 1)) {
    if (expect_key_) {
      fail(error::invalid_state);
      return false;
    }
    return true;
  }
  item_prefix();
  return true;
}

RELOCO_API void json_writer::after_value() noexcept {
  if (depth_ == 0) {
    root_done_ = true;
  } else if (objects_.get(depth_ - 1)) {
    expect_key_ = true;
  }
}

RELOCO_API void json_writer::quoted(string_view s) noexcept {
  if (!s.is_valid_utf8()) {
    fail(error::invalid_argument);
    return;
  }
  emit_text("\"");
  std::size_t run = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const auto c = static_cast<unsigned char>(s[i]);
    if (c != '"' && c != '\\' && c >= 0x20) {
      continue;
    }
    emit_text(s.substr(run, i - run));
    run = i + 1;
    array<char, 6> esc{'\\', 'u', '0', '0', '0', '0'};
    std::size_t len = 2;
    switch (c) {
    case '"':
    case '\\':
      esc[1] = static_cast<char>(c);
      break;
    case '\b':
      esc[1] = 'b';
      break;
    case '\f':
      esc[1] = 'f';
      break;
    case '\n':
      esc[1] = 'n';
      break;
    case '\r':
      esc[1] = 'r';
      break;
    case '\t':
      esc[1] = 't';
      break;
    default:
      esc[4] = static_cast<char>('0' + (c >> 4U));
      RELOCO_UNSAFE("esc holds 6 characters; the hex literal is indexed by a 4-bit nibble") {
        esc[5] = "0123456789abcdef"[c & 0xFU];
      }
      len = 6;
      break;
    }
    emit_text(string_view(span<const char>(esc).first(len)));
  }
  emit_text(s.substr(run));
  emit_text("\"");
}

RELOCO_API void json_writer::open(bool object) noexcept {
  if (!before_value()) {
    return;
  }
  if (depth_ >= data_max_depth) {
    fail(error::capacity_exceeded);
    return;
  }
  emit_text(object ? "{" : "[");
  objects_.set(depth_, object);
  ++depth_;
  first_ = true;
  expect_key_ = object;
}

RELOCO_API void json_writer::close(bool object) noexcept {
  if (!status_) {
    return;
  }
  if (depth_ == 0 || objects_.get(depth_ - 1) != object || (object && !expect_key_)) {
    fail(error::invalid_state);
    return;
  }
  --depth_;
  if (indent_ >= 0 && !first_) {
    newline(depth_);
  }
  emit_text(object ? "}" : "]");
  first_ = false;
  expect_key_ = false;
  after_value();
}

RELOCO_API json_writer &json_writer::null() noexcept {
  if (before_value()) {
    emit_text("null");
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::boolean(bool v) noexcept {
  if (before_value()) {
    emit_text(v ? "true" : "false");
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::integer(std::int64_t v) noexcept {
  if (before_value()) {
    array<char, 24> buf{};
    const std::uint64_t magnitude = v < 0 ? 0 - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
    std::size_t i = detail::json_decimal(magnitude, buf);
    if (v < 0) {
      buf[--i] = '-';
    }
    emit_text(string_view(buf.data(), buf.size()).substr(i));
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::unsigned_integer(std::uint64_t v) noexcept {
  if (before_value()) {
    array<char, 24> buf{};
    const std::size_t i = detail::json_decimal(v, buf);
    emit_text(string_view(buf.data(), buf.size()).substr(i));
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::float_bits(std::uint64_t double_bits) noexcept {
  array<char, detail::json_int_float_chars> buf{};
  std::size_t n = 0;
  if (format_float_ == nullptr) { // no floating point: integer arithmetic, for a limited range
    const result<std::size_t> r = detail::json_format_double_int(double_bits, buf.as_span());
    if (!r) {
      fail(r.error());
      return *this;
    }
    n = *r;
  } else {
    n = format_float_(double_bits, buf.as_span());
    if (n > buf.size()) { // a custom formatter claimed more characters than it was given
      fail(error::capacity_exceeded);
      return *this;
    }
  }
  if (n == 0) {
    return null(); // NaN and infinities have no JSON form
  }
  if (before_value()) {
    emit_text(string_view(span<const char>(buf).first(n)));
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::number_text(string_view text) noexcept {
  const detail::json_number_scan s = detail::json_scan_number(text, 0);
  if (!s.valid || s.end != text.size()) {
    fail(error::invalid_argument);
    return *this;
  }
  if (before_value()) {
    emit_text(text);
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::string(string_view s) noexcept {
  if (status_ && depth_ > 0 && objects_.get(depth_ - 1) && expect_key_) {
    return key(s);
  }
  if (before_value()) {
    quoted(s);
    after_value();
  }
  return *this;
}

RELOCO_API json_writer &json_writer::bytes(span<const std::byte> b) noexcept {
  if (!before_value()) {
    return *this;
  }
  emit_text("\"");
  array<char, 64> chunk{};
  for (std::size_t at = 0; at < b.size() && status_; at += 48) {
    const std::size_t n = b.size() - at < 48 ? b.size() - at : 48;
    auto written = base64_encode(b.subspan(at, n), chunk.as_span(), base64_variant::url_unpadded);
    if (!written) {
      fail(written.error());
      return *this;
    }
    emit_text(string_view(span<const char>(chunk).first(*written)));
  }
  emit_text("\"");
  after_value();
  return *this;
}

RELOCO_API json_writer &json_writer::key(string_view k) noexcept {
  if (!status_) {
    return *this;
  }
  if (depth_ == 0 || !objects_.get(depth_ - 1) || !expect_key_) {
    fail(error::invalid_state);
    return *this;
  }
  item_prefix();
  quoted(k);
  emit_text(indent_ >= 0 ? ": " : ":");
  expect_key_ = false;
  return *this;
}

RELOCO_API json_writer &json_writer::begin_array() noexcept {
  open(false);
  return *this;
}

RELOCO_API json_writer &json_writer::end_array() noexcept {
  close(false);
  return *this;
}

RELOCO_API json_writer &json_writer::begin_object() noexcept {
  open(true);
  return *this;
}

RELOCO_API json_writer &json_writer::end_object() noexcept {
  close(true);
  return *this;
}

RELOCO_API json_writer &json_writer::simple(std::uint8_t) noexcept {
  fail(error::unsupported_operation);
  return *this;
}

// ---- reader ---------------------------------------------------------------------------------------------------

RELOCO_API void json_reader::skip_whitespace() noexcept {
  while (pos_ < text_.size()) {
    const char c = text_[pos_];
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
      return;
    }
    ++pos_;
  }
}

RELOCO_API data_event json_reader::close() noexcept {
  --depth_;
  data_event e;
  e.kind = objects_.get(depth_) ? data_kind::end_object : data_kind::end_array;
  state_ = depth_ > 0 ? state::after_value : state::done;
  return e;
}

RELOCO_API result<data_event> json_reader::next() noexcept {
  if (failed_) {
    return reloco::unexpected(error_);
  }
  auto e = read();
  if (!e) {
    // Final: some failures come after the reader has moved past input (a key read, its colon missing), so reading
    // on would resume mid-document.
    failed_ = true;
    error_ = e.error();
  }
  return e;
}

RELOCO_API result<data_event> json_reader::read() noexcept {
  for (;;) {
    skip_whitespace();
    const bool more = pos_ < text_.size();
    const char c = more ? text_[pos_] : '\0';
    switch (state_) {
    case state::done:
      if (more) {
        return reloco::unexpected(error::bad_message); // something after the value
      }
      return data_event{};
    case state::after_value: {
      const bool object = objects_.get(depth_ - 1);
      if (more && c == (object ? '}' : ']')) {
        ++pos_;
        return close();
      }
      if (!more || c != ',') {
        return reloco::unexpected(error::bad_message);
      }
      ++pos_;
      state_ = object ? state::key : state::value;
      continue;
    }
    case state::key_or_end:
      if (more && c == '}') {
        ++pos_;
        return close();
      }
      [[fallthrough]];
    case state::key: {
      if (!more || c != '"') {
        return reloco::unexpected(error::bad_message);
      }
      auto e = scan_string();
      if (!e) {
        return e;
      }
      skip_whitespace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return reloco::unexpected(error::bad_message);
      }
      ++pos_;
      state_ = state::value;
      return e;
    }
    case state::value_or_end:
      if (more && c == ']') {
        ++pos_;
        return close();
      }
      [[fallthrough]];
    case state::value:
      return scan_value();
    }
  }
}

RELOCO_API result<data_event> json_reader::scan_value() noexcept {
  if (pos_ >= text_.size()) {
    return reloco::unexpected(error::bad_message);
  }
  const char c = text_[pos_];
  data_event e;
  if (c == '{' || c == '[') {
    if (depth_ >= data_max_depth) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const bool object = c == '{';
    objects_.set(depth_, object);
    ++depth_;
    ++pos_;
    state_ = object ? state::key_or_end : state::value_or_end;
    e.kind = object ? data_kind::begin_object : data_kind::begin_array;
    return e;
  }
  if (c == '"') {
    auto s = scan_string();
    if (s) {
      state_ = depth_ > 0 ? state::after_value : state::done;
    }
    return s;
  }
  if (c == '-' || detail::json_digit(c)) {
    auto n = scan_number();
    if (n) {
      state_ = depth_ > 0 ? state::after_value : state::done;
    }
    return n;
  }
  const string_view rest = text_.substr(pos_);
  if (rest.starts_with("true")) {
    e.kind = data_kind::boolean;
    e.boolean = true;
    pos_ += 4;
  } else if (rest.starts_with("false")) {
    e.kind = data_kind::boolean;
    pos_ += 5;
  } else if (rest.starts_with("null")) {
    e.kind = data_kind::null;
    pos_ += 4;
  } else {
    return reloco::unexpected(error::bad_message);
  }
  state_ = depth_ > 0 ? state::after_value : state::done;
  return e;
}

RELOCO_API result<data_event> json_reader::scan_string() noexcept {
  const std::size_t start = pos_ + 1;
  std::size_t p = start;
  std::uint64_t decoded = 0;
  bool escaped = false;
  for (;;) {
    if (p >= text_.size()) {
      return reloco::unexpected(error::bad_message);
    }
    const auto c = static_cast<unsigned char>(text_[p]);
    if (c == '"') {
      break;
    }
    if (c == '\\') {
      escaped = true;
      if (p + 1 >= text_.size()) {
        return reloco::unexpected(error::bad_message);
      }
      const char k = text_[p + 1];
      if (k == 'u') {
        ++p;
        const long cp = detail::json_unicode_escape(text_, p);
        if (cp < 0) {
          return reloco::unexpected(error::bad_message);
        }
        decoded += encode_utf8(static_cast<char32_t>(cp)).length;
        continue;
      }
      if (detail::json_simple_escape(k) == 0) {
        return reloco::unexpected(error::bad_message);
      }
      p += 2;
      ++decoded;
      continue;
    }
    if (c < 0x20) {
      return reloco::unexpected(error::bad_message);
    }
    if (c < 0x80) {
      ++p;
      ++decoded;
      continue;
    }
    const utf_decoded d = decode_utf8(text_, p);
    if (!d.valid) {
      return reloco::unexpected(error::bad_message);
    }
    p += d.length;
    decoded += d.length;
  }
  data_event e;
  e.kind = data_kind::text;
  e.raw = text_.substr(start, p - start).as_bytes();
  e.encoded = escaped;
  e.value = decoded;
  pos_ = p + 1;
  return e;
}

RELOCO_API result<data_event> json_reader::scan_number() noexcept {
  const detail::json_number_scan s = detail::json_scan_number(text_, pos_);
  if (!s.valid) {
    return reloco::unexpected(error::bad_message);
  }
  data_event e;
  const std::uint64_t int_min_magnitude = std::uint64_t{1} << 63U;
  if (s.integral && !s.overflow && (!s.negative || s.magnitude <= int_min_magnitude)) {
    // `integer` is for negative values only: -0 is the unsigned 0, as the writer (and CBOR) would give it back.
    const bool negative = s.negative && s.magnitude != 0;
    e.kind = negative ? data_kind::integer : data_kind::unsigned_integer;
    e.value = negative ? 0 - s.magnitude : s.magnitude;
  } else {
    e.kind = data_kind::number_text;
    e.raw = text_.substr(pos_, s.end - pos_).as_bytes();
  }
  pos_ = s.end;
  return e;
}

RELOCO_API result<void> json_reader::skip() noexcept {
  if (depth_ == 0) {
    return {};
  }
  const std::size_t target = depth_ - 1;
  while (depth_ > target) {
    if (auto e = next(); !e) {
      return reloco::unexpected(e.error());
    }
  }
  return {};
}

RELOCO_API result<std::size_t> json_reader::decode_string(const data_event &e, span<char> out) noexcept {
  if (e.value > out.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  const string_view t = e.text();
  std::size_t n = 0;
  std::size_t p = 0;
  while (p < t.size()) {
    if (t[p] != '\\') {
      if (n >= out.size()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      out[n++] = t[p++];
      continue;
    }
    if (p + 1 >= t.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    if (t[p + 1] == 'u') {
      ++p;
      const long cp = detail::json_unicode_escape(t, p);
      if (cp < 0) {
        return reloco::unexpected(error::invalid_argument);
      }
      const utf8_encoded u = encode_utf8(static_cast<char32_t>(cp));
      if (u.length > out.size() - n) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      for (std::size_t i = 0; i < u.length; ++i) {
        out[n++] = u.units[i];
      }
      continue;
    }
    const char c = detail::json_simple_escape(t[p + 1]);
    if (c == 0 || n >= out.size()) {
      return reloco::unexpected(c == 0 ? error::invalid_argument : error::capacity_exceeded);
    }
    out[n++] = c;
    p += 2;
  }
  return n;
}
