// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file http.ipp
 * @brief Out-of-line bodies for `http.hpp`. Included from `http.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace http {

namespace detail {

constexpr bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

/** @brief RFC 9110 `tchar`: what methods and header names are made of. */
constexpr bool is_token_char(char c) noexcept {
  if (is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
    return true;
  }
  switch (c) {
  case '!':
  case '#':
  case '$':
  case '%':
  case '&':
  case '\'':
  case '*':
  case '+':
  case '-':
  case '.':
  case '^':
  case '_':
  case '`':
  case '|':
  case '~':
    return true;
  default:
    return false;
  }
}
constexpr bool is_blank(char c) noexcept { return c == ' ' || c == '\t'; }
/** @brief Allowed in a header's value or a reason: no control characters but the tab. */
constexpr bool is_text_char(char c) noexcept {
  const auto u = static_cast<unsigned char>(c);
  return u == '\t' || (u >= 0x20 && u != 0x7F);
}
/** @brief Allowed in a target: visible ASCII. */
constexpr bool is_target_char(char c) noexcept {
  const auto u = static_cast<unsigned char>(c);
  return u > 0x20 && u < 0x7F;
}

template <typename Pred> constexpr bool all_of(string_view text, Pred pred) noexcept {
  for (const char c : text) {
    if (!pred(c)) {
      return false;
    }
  }
  return true;
}
constexpr bool is_token(string_view text) noexcept { return !text.empty() && all_of(text, is_token_char); }

constexpr string_view trim_blanks(string_view text RELOCO_LIFETIMEBOUND) noexcept {
  return text.trim([](char c) noexcept { return is_blank(c); });
}

/** @brief Cuts the first line off @p rest, without its `\r\n`. The lines of a head all have one. */
inline result<string_view> take_line(string_view &rest) noexcept {
  const std::size_t end = rest.find('\n');
  if (end == string_view::npos || end == 0 || rest[end - 1] != '\r') {
    return reloco::unexpected(error::bad_message);
  }
  const string_view line = rest.substr(0, end - 1);
  rest = rest.substr(end + 1);
  return line;
}

inline result<version> parse_version(string_view text) noexcept {
  if (text == string_view("HTTP/1.1")) {
    return version::http_1_1;
  }
  if (text == string_view("HTTP/1.0")) {
    return version::http_1_0;
  }
  const bool other = text.size() == 8 && text.starts_with(string_view("HTTP/")) && is_digit(text[5]) &&
                     text[6] == '.' && is_digit(text[7]);
  return reloco::unexpected(other ? error::protocol_not_supported : error::bad_message);
}

/** @brief The lines after the first one, up to and with the empty one, which must be the end. */
inline result<header_list> parse_headers(string_view rest, span<header> storage RELOCO_LIFETIMEBOUND) noexcept {
  std::size_t count = 0;
  for (;;) {
    const auto line = take_line(rest);
    if (!line) {
      return reloco::unexpected(line.error());
    }
    if (line->empty()) {
      break;
    }
    const std::size_t colon = line->find(':');
    if (colon == string_view::npos) {
      return reloco::unexpected(error::bad_message);
    }
    const string_view name = line->substr(0, colon);
    const string_view value = line->substr(colon + 1);
    if (!is_token(name) || !all_of(value, is_text_char)) { // a continuation line begins with a blank: not a name
      return reloco::unexpected(error::bad_message);
    }
    if (count == storage.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    storage[count] = header{name, trim_blanks(value)};
    ++count;
  }
  if (!rest.empty()) {
    return reloco::unexpected(error::bad_message);
  }
  return header_list(span<const header>(storage).first(count));
}

/** @brief Calls @p fn with each element of the comma-separated lists in the headers called @p name, until it returns
 * false. */
template <typename Fn> void each_token(const header_list &headers, string_view name, Fn fn) noexcept {
  for (const header &h : headers.all()) {
    if (!h.name.eq_ignore_ascii_case(name)) {
      continue;
    }
    string_view rest = h.value;
    for (;;) {
      const std::size_t comma = rest.find(',');
      const string_view element = trim_blanks(rest.substr(0, comma));
      if (!element.empty() && !fn(element)) {
        return;
      }
      if (comma == string_view::npos) {
        break;
      }
      rest = rest.substr(comma + 1);
    }
  }
}

/** @brief What the headers say; nothing if they do not say. */
inline result<optional<body_framing>> framing_in(version v, const header_list &headers) noexcept {
  const std::size_t codings = headers.count(string_view("transfer-encoding"));
  const std::size_t lengths = headers.count(string_view("content-length"));
  if (codings != 0) {
    // Together with a length, or from 1.0, someone on the way may have read the message differently.
    if (lengths != 0 || v == version::http_1_0) {
      return reloco::unexpected(error::bad_message);
    }
    std::size_t elements = 0;
    bool chunked = false;
    each_token(headers, string_view("transfer-encoding"), [&](string_view coding) noexcept {
      ++elements;
      chunked = coding.eq_ignore_ascii_case(string_view("chunked"));
      return true;
    });
    if (!chunked) {
      return reloco::unexpected(elements == 0 ? error::bad_message : error::unsupported_operation);
    }
    if (elements != 1) {
      return reloco::unexpected(error::unsupported_operation);
    }
    return optional<body_framing>(body_framing{body_framing::kind::chunked, 0});
  }
  if (lengths == 0) {
    return optional<body_framing>();
  }
  const string_view digits = headers.find(string_view("content-length")).value_or(string_view());
  if (lengths != 1 || digits.empty() || !all_of(digits, is_digit)) {
    return reloco::unexpected(error::bad_message);
  }
  std::uint64_t size = 0;
  for (const char c : digits) {
    const auto digit = static_cast<std::uint64_t>(c - '0');
    if (size > (~std::uint64_t{0} - digit) / 10U) {
      return reloco::unexpected(error::bad_message);
    }
    size = size * 10U + digit;
  }
  return optional<body_framing>(body_framing{body_framing::kind::sized, size});
}

/** @brief The data at @p at of @p in, @p most bytes or what there is. */
inline body_part take_data(span<const std::byte> in RELOCO_LIFETIMEBOUND, std::size_t at, std::size_t most) noexcept {
  const auto data = in.subspan(at, in.size() - at < most ? in.size() - at : most);
  return body_part{data, at + data.size(), false};
}

} // namespace detail

RELOCO_API optional<string_view> header_list::find(string_view name) const noexcept {
  for (const header &h : all_) {
    if (h.name.eq_ignore_ascii_case(name)) {
      return h.value;
    }
  }
  return nullopt;
}

RELOCO_API std::size_t header_list::count(string_view name) const noexcept {
  std::size_t n = 0;
  for (const header &h : all_) {
    n += h.name.eq_ignore_ascii_case(name) ? 1U : 0U;
  }
  return n;
}

RELOCO_API bool header_list::has_token(string_view name, string_view token) const noexcept {
  bool found = false;
  detail::each_token(*this, name, [&](string_view element) noexcept {
    found = element.eq_ignore_ascii_case(token);
    return !found;
  });
  return found;
}

RELOCO_API optional<head_position> find_head(span<const std::byte> bytes, std::size_t searched) noexcept {
  const string_view text = string_view::from_bytes(bytes);
  std::size_t begin = 0;
  while (text.size() - begin >= 2 && text[begin] == '\r' && text[begin + 1] == '\n') {
    begin += 2;
  }
  // The end may have begun in what was searched before: up to three of its four bytes.
  std::size_t at = searched > begin + 3 ? searched - 3 : begin;
  for (;;) {
    at = text.find('\n', at);
    if (at == string_view::npos) {
      return nullopt;
    }
    ++at;
    if (at - begin >= 4 && text[at - 2] == '\r' && text[at - 3] == '\n' && text[at - 4] == '\r') {
      return head_position{begin, at - begin};
    }
  }
}

RELOCO_API result<request_head> parse_request(span<const std::byte> head, span<header> storage) noexcept {
  string_view rest = string_view::from_bytes(head);
  const auto line = detail::take_line(rest);
  if (!line) {
    return reloco::unexpected(line.error());
  }
  const std::size_t first = line->find(' ');
  const std::size_t second = first == string_view::npos ? first : line->find(' ', first + 1);
  if (second == string_view::npos) {
    return reloco::unexpected(error::bad_message);
  }
  request_head out;
  out.method = line->substr(0, first);
  out.target = line->substr(first + 1, second - first - 1);
  if (!detail::is_token(out.method) || out.target.empty() || !detail::all_of(out.target, detail::is_target_char)) {
    return reloco::unexpected(error::bad_message);
  }
  const auto v = detail::parse_version(line->substr(second + 1));
  if (!v) {
    return reloco::unexpected(v.error());
  }
  out.version = *v;
  const auto headers = detail::parse_headers(rest, storage);
  if (!headers) {
    return reloco::unexpected(headers.error());
  }
  out.headers = *headers;
  const std::size_t hosts = out.headers.count(string_view("host"));
  if (hosts > 1 || (hosts == 0 && out.version == version::http_1_1)) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}

RELOCO_API result<response_head> parse_response(span<const std::byte> head, span<header> storage) noexcept {
  string_view rest = string_view::from_bytes(head);
  const auto line = detail::take_line(rest);
  if (!line) {
    return reloco::unexpected(line.error());
  }
  const auto v = detail::parse_version(line->substr(0, 8));
  if (!v) {
    return reloco::unexpected(v.error());
  }
  // "HTTP/1.1 200 OK"; many servers leave out the space before an empty reason.
  const string_view status = line->substr(8, 4);
  if (status.size() != 4 || status[0] != ' ' || !detail::all_of(status.substr(1), detail::is_digit) ||
      status[1] == '0' || (line->size() > 12 && (*line)[12] != ' ')) {
    return reloco::unexpected(error::bad_message);
  }
  response_head out;
  out.version = *v;
  for (const char c : status.substr(1)) {
    out.status = out.status * 10U + static_cast<unsigned>(c - '0');
  }
  out.reason = line->size() > 13 ? line->substr(13) : string_view();
  if (!detail::all_of(out.reason, detail::is_text_char)) {
    return reloco::unexpected(error::bad_message);
  }
  const auto headers = detail::parse_headers(rest, storage);
  if (!headers) {
    return reloco::unexpected(headers.error());
  }
  out.headers = *headers;
  return out;
}

RELOCO_API result<body_framing> framing_of(const request_head &head) noexcept {
  const auto said = detail::framing_in(head.version, head.headers);
  if (!said) {
    return reloco::unexpected(said.error());
  }
  return said->value_or(body_framing{});
}

RELOCO_API result<body_framing> framing_of(const response_head &head, string_view method) noexcept {
  const bool success = head.status >= 200 && head.status < 300;
  if (head.status < 200 || head.status == 204 || head.status == 304 || method == string_view("HEAD") ||
      (success && method == string_view("CONNECT"))) {
    return body_framing{};
  }
  const auto said = detail::framing_in(head.version, head.headers);
  if (!said) {
    return reloco::unexpected(said.error());
  }
  return said->value_or(body_framing{body_framing::kind::until_closed, 0});
}

RELOCO_API bool keeps_alive(version v, const header_list &headers) noexcept {
  if (headers.has_token(string_view("connection"), string_view("close"))) {
    return false;
  }
  return v == version::http_1_1 || headers.has_token(string_view("connection"), string_view("keep-alive"));
}

RELOCO_API bool expects_continue(const request_head &head) noexcept {
  return head.version == version::http_1_1 &&
         head.headers.has_token(string_view("expect"), string_view("100-continue"));
}

RELOCO_API result<void> body_decoder::ignore(unsigned char c) noexcept {
  if (!detail::is_text_char(static_cast<char>(c))) {
    return reloco::unexpected(error::bad_message);
  }
  if (++ignored_ > max_ignored) {
    return reloco::unexpected(error::message_too_large);
  }
  return {};
}

RELOCO_API result<void> body_decoder::expect(unsigned char c, unsigned char wanted, state next) noexcept {
  if (c != wanted) {
    return reloco::unexpected(error::bad_message);
  }
  at_ = next;
  return {};
}

/** @brief One byte of a chunked body that is not data. */
RELOCO_API result<void> body_decoder::take_framing(unsigned char c) noexcept {
  switch (at_) {
  case state::size_first:
  case state::size: {
    unsigned digit = 16;
    if (c >= '0' && c <= '9') {
      digit = c - unsigned{'0'};
    } else if (const unsigned lower = c | 0x20U; lower >= 'a' && lower <= 'f') {
      digit = lower - unsigned{'a'} + 10U;
    }
    if (digit < 16) {
      if ((left_ >> 60U) != 0) {
        return reloco::unexpected(error::bad_message);
      }
      // Zeros could go on for ever without changing the size.
      if (at_ == state::size && left_ == 0) {
        if (auto r = ignore(c); !r) {
          return r;
        }
      }
      left_ = left_ << 4U | digit;
      at_ = state::size;
      return {};
    }
    if (at_ == state::size_first) {
      return reloco::unexpected(error::bad_message);
    }
    [[fallthrough]];
  }
  case state::size_space:
    if (c == ' ' || c == '\t') {
      at_ = state::size_space;
      return ignore(c);
    }
    if (c == ';') {
      at_ = state::extension;
      return ignore(c);
    }
    return expect(c, '\r', state::size_line_feed);
  case state::extension:
    return c == '\r' ? expect(c, '\r', state::size_line_feed) : ignore(c);
  case state::size_line_feed:
    return expect(c, '\n', left_ == 0 ? state::trailer_first : state::data);
  case state::data_return:
    return expect(c, '\r', state::data_line_feed);
  case state::data_line_feed:
    return expect(c, '\n', state::size_first);
  case state::trailer_first:
    if (c == '\r') {
      return expect(c, '\r', state::last_line_feed);
    }
    at_ = state::trailer;
    return ignore(c);
  case state::trailer:
    return c == '\r' ? expect(c, '\r', state::trailer_line_feed) : ignore(c);
  case state::trailer_line_feed:
    return expect(c, '\n', state::trailer_first);
  case state::last_line_feed:
    return expect(c, '\n', state::ended);
  case state::data:
  case state::ended:
    break;
  }
  return reloco::unexpected(error::invalid_state);
}

RELOCO_API result<body_part> body_decoder::next(span<const std::byte> in, bool closed) noexcept {
  std::size_t at = 0;
  if (how_ == body_framing::kind::until_closed) {
    body_part part = detail::take_data(in, at, in.size());
    if (part.data.empty() && closed) {
      at_ = state::ended;
      part.ended = true;
    }
    return part;
  }
  if (how_ == body_framing::kind::chunked) {
    while (at < in.size() && at_ != state::data && at_ != state::ended) {
      if (auto r = take_framing(static_cast<unsigned char>(in[at])); !r) {
        return reloco::unexpected(r.error());
      }
      ++at;
    }
  }
  if (ended()) {
    return body_part{{}, at, true};
  }
  if (how_ == body_framing::kind::sized || at_ == state::data) {
    const auto most = left_ < in.size() ? static_cast<std::size_t>(left_) : in.size();
    const body_part part = detail::take_data(in, at, most);
    left_ -= part.data.size();
    if (left_ == 0 && at_ == state::data) {
      at_ = state::data_return;
    }
    if (!part.data.empty()) {
      return part;
    }
  }
  if (closed) {
    return reloco::unexpected(error::out_of_bounds);
  }
  return body_part{{}, at, false};
}

RELOCO_API string_view reason_phrase(unsigned status) noexcept {
  switch (status) {
  case 100:
    return string_view("Continue");
  case 101:
    return string_view("Switching Protocols");
  case 200:
    return string_view("OK");
  case 201:
    return string_view("Created");
  case 202:
    return string_view("Accepted");
  case 204:
    return string_view("No Content");
  case 206:
    return string_view("Partial Content");
  case 301:
    return string_view("Moved Permanently");
  case 302:
    return string_view("Found");
  case 303:
    return string_view("See Other");
  case 304:
    return string_view("Not Modified");
  case 307:
    return string_view("Temporary Redirect");
  case 308:
    return string_view("Permanent Redirect");
  case 400:
    return string_view("Bad Request");
  case 401:
    return string_view("Unauthorized");
  case 403:
    return string_view("Forbidden");
  case 404:
    return string_view("Not Found");
  case 405:
    return string_view("Method Not Allowed");
  case 406:
    return string_view("Not Acceptable");
  case 408:
    return string_view("Request Timeout");
  case 409:
    return string_view("Conflict");
  case 410:
    return string_view("Gone");
  case 411:
    return string_view("Length Required");
  case 412:
    return string_view("Precondition Failed");
  case 413:
    return string_view("Content Too Large");
  case 414:
    return string_view("URI Too Long");
  case 415:
    return string_view("Unsupported Media Type");
  case 416:
    return string_view("Range Not Satisfiable");
  case 417:
    return string_view("Expectation Failed");
  case 422:
    return string_view("Unprocessable Content");
  case 426:
    return string_view("Upgrade Required");
  case 429:
    return string_view("Too Many Requests");
  case 431:
    return string_view("Request Header Fields Too Large");
  case 500:
    return string_view("Internal Server Error");
  case 501:
    return string_view("Not Implemented");
  case 502:
    return string_view("Bad Gateway");
  case 503:
    return string_view("Service Unavailable");
  case 504:
    return string_view("Gateway Timeout");
  case 505:
    return string_view("HTTP Version Not Supported");
  default:
    return {};
  }
}

RELOCO_API void head_writer::require(bool ok, error otherwise) noexcept {
  if (!ok && !failure_.has_value()) {
    failure_ = otherwise;
  }
}
RELOCO_API void head_writer::put(string_view text) noexcept {
  require(text.size() <= out_.size() - size_, error::capacity_exceeded);
  if (!failure_.has_value()) {
    out_.subspan(size_, text.size()).copy_from(text.as_bytes());
    size_ += text.size();
  }
}
RELOCO_API void head_writer::put_number(std::uint64_t value) noexcept {
  array<char, 20> digits{};
  std::size_t at = digits.size();
  do {
    digits[--at] = static_cast<char>('0' + static_cast<char>(value % 10U));
    value /= 10U;
  } while (value != 0);
  put(string_view(span<const char>(digits).subspan(at)));
}
RELOCO_API void head_writer::put_version(version v) noexcept {
  put(v == version::http_1_0 ? string_view("HTTP/1.0") : string_view("HTTP/1.1"));
}
RELOCO_API void head_writer::begin() noexcept {
  require(at_ == stage::nothing, error::invalid_state);
  at_ = stage::headers;
}

RELOCO_API head_writer &head_writer::request(string_view method, string_view target, version v) & noexcept {
  begin();
  require(detail::is_token(method) && !target.empty() && detail::all_of(target, detail::is_target_char),
          error::invalid_argument);
  put(method);
  put(string_view(" "));
  put(target);
  put(string_view(" "));
  put_version(v);
  put(string_view("\r\n"));
  return *this;
}
RELOCO_API head_writer &head_writer::response(unsigned status, version v) & noexcept {
  return response(status, reason_phrase(status), v);
}
RELOCO_API head_writer &head_writer::response(unsigned status, string_view reason, version v) & noexcept {
  begin();
  require(status >= 100 && status <= 999 && detail::all_of(reason, detail::is_text_char), error::invalid_argument);
  put_version(v);
  put(string_view(" "));
  put_number(status);
  put(string_view(" "));
  put(reason);
  put(string_view("\r\n"));
  return *this;
}
RELOCO_API head_writer &head_writer::header(string_view name, string_view value) & noexcept {
  require(at_ == stage::headers, error::invalid_state);
  require(detail::is_token(name) && detail::all_of(value, detail::is_text_char), error::invalid_argument);
  put(name);
  put(string_view(": "));
  put(value);
  put(string_view("\r\n"));
  return *this;
}
RELOCO_API head_writer &head_writer::header(string_view name, std::uint64_t value) & noexcept {
  require(at_ == stage::headers, error::invalid_state);
  require(detail::is_token(name), error::invalid_argument);
  put(name);
  put(string_view(": "));
  put_number(value);
  put(string_view("\r\n"));
  return *this;
}
RELOCO_API result<span<const std::byte>> head_writer::finish() & noexcept {
  require(at_ == stage::headers, error::invalid_state);
  at_ = stage::finished;
  put(string_view("\r\n"));
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  return span<const std::byte>(out_).first(size_);
}

RELOCO_API chunk_header::chunk_header(std::uint64_t size) noexcept {
  unsigned digits = 1;
  while (digits < 16 && (size >> (4U * digits)) != 0) {
    ++digits;
  }
  for (unsigned i = 0; i < digits; ++i) {
    const auto digit = static_cast<unsigned>((size >> (4U * (digits - 1U - i))) & 0xFU);
    text_[i] = static_cast<char>(digit < 10 ? '0' + static_cast<int>(digit) : 'a' + static_cast<int>(digit) - 10);
  }
  text_[digits] = '\r';
  text_[digits + 1U] = '\n';
  size_ = digits + 2U;
}

} // namespace http
