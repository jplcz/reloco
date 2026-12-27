// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file websocket.ipp
 * @brief Out-of-line bodies for `websocket.hpp`. Included from `websocket.hpp` inside `namespace reloco`, guarded on
 * `RELOCO_SHARED_PROVIDE_DEFINITIONS` (see `reloco/detail/compat.hpp`). Never included directly.
 */

namespace websocket {

RELOCO_API array<char, 24> make_key(const array<std::byte, 16> &random) noexcept {
  array<char, 24> out{};
  (void)base64_encode(random.as_span(), out.as_span());
  return out;
}

RELOCO_API array<char, 28> accept_for(string_view key) noexcept {
  constexpr string_view suffix("258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
  array<std::byte, 24 + suffix.size()> text{}; // a valid key has 24 characters
  const string_view used = key.substr(0, 24);
  const span<std::byte> all = text.as_span();
  all.first(used.size()).copy_from(used.as_bytes());
  all.subspan(used.size(), suffix.size()).copy_from(suffix.as_bytes());
  const span<const std::byte> input = span<const std::byte>(all).first(used.size() + suffix.size());
  sha1_digest hash{};
  if (const result<sha1_digest> made = sha1(input)) {
    hash = *made;
  } else { // a library may refuse SHA-1, but the handshake is no secret and asks for nothing else
    reloco::detail::soft_hash own;
    own.begin(reloco::detail::hash_kind::sha1);
    own.update(input);
    own.finish(hash.as_span());
  }
  array<char, 28> out{};
  (void)base64_encode(hash.as_span(), out.as_span());
  return out;
}

RELOCO_API result<string_view> check_request(const http::request_head &request) noexcept {
  const http::header_list &headers = request.headers;
  if (request.method != string_view("GET") || request.version != http::version::http_1_1 ||
      !headers.has_token(string_view("upgrade"), string_view("websocket")) ||
      !headers.has_token(string_view("connection"), string_view("upgrade"))) {
    return reloco::unexpected(error::bad_message);
  }
  if (headers.count(string_view("sec-websocket-version")) != 1 ||
      headers.find(string_view("sec-websocket-version")) != string_view("13")) {
    return reloco::unexpected(error::protocol_not_supported);
  }
  const string_view key = headers.find(string_view("sec-websocket-key")).value_or(string_view());
  array<std::byte, 18> bytes{};
  const auto size = base64_decode(key, bytes.as_span());
  if (headers.count(string_view("sec-websocket-key")) != 1 || !size || *size != 16) {
    return reloco::unexpected(error::bad_message);
  }
  return key;
}

/** @brief Calls @p f(name, value) for the parameters of one element of Sec-WebSocket-Extensions, until it returns
 * false; whether it never did, and the element is `permessage-deflate`. */
template <typename F> [[nodiscard]] bool each_deflate_parameter(string_view element, F &&f) noexcept {
  bool named = false;
  for (;;) {
    const std::size_t end = std::min(element.find(';'), element.size());
    const string_view part = element.substr(0, end).trim(http::detail::is_blank);
    if (!named) {
      if (!part.eq_ignore_ascii_case(string_view("permessage-deflate"))) {
        return false;
      }
      named = true;
    } else {
      const std::size_t equals = std::min(part.find('='), part.size());
      string_view value = equals == part.size() ? string_view() : part.substr(equals + 1U).trim(http::detail::is_blank);
      if (value.size() >= 2 && value[0] == '"' && value[value.size() - 1U] == '"') {
        value = value.substr(1, value.size() - 2U);
      }
      if ((equals != part.size() && value.empty()) || !f(part.substr(0, equals).trim(), value)) {
        return false;
      }
    }
    if (end == element.size()) {
      return true;
    }
    element = element.substr(end + 1U);
  }
}

/** @brief The parameters of `permessage-deflate`, each allowed once. */
struct deflate_parameters {
  bool server_alone{false};
  bool client_alone{false};
  bool client_window{false};
  optional<unsigned> server_window{};

  [[nodiscard]] static optional<unsigned> window_bits(string_view value) noexcept {
    const auto bits = value.try_parse<unsigned>();
    return bits && value[0] != '0' && value[0] != '+' && *bits >= 8 && *bits <= 15 ? optional<unsigned>(*bits)
                                                                                 : optional<unsigned>();
  }
  [[nodiscard]] bool take(string_view name, string_view value) noexcept {
    if (name == string_view("server_no_context_takeover")) {
      return value.empty() && !std::exchange(server_alone, true);
    }
    if (name == string_view("client_no_context_takeover")) {
      return value.empty() && !std::exchange(client_alone, true);
    }
    if (name == string_view("client_max_window_bits")) {
      return (value.empty() || window_bits(value).has_value()) && !std::exchange(client_window, true);
    }
    if (name == string_view("server_max_window_bits") && !server_window.has_value() && !value.empty()) {
      server_window = window_bits(value);
      return server_window.has_value();
    }
    return false;
  }
};

RELOCO_API optional<compression_terms> accept_compression(const http::request_head &request,
                                                          unsigned window_bits) noexcept {
  optional<compression_terms> out;
  http::detail::each_token(
      request.headers, string_view("sec-websocket-extensions"), [&](string_view element) noexcept {
        deflate_parameters p;
        if (each_deflate_parameter(element,
                                   [&p](string_view name, string_view value) noexcept { return p.take(name, value); }) &&
            (!p.server_window.has_value() || *p.server_window >= window_bits)) {
          out = compression_terms{p.server_window};
        }
        return !out.has_value();
      });
  return out;
}

RELOCO_API void write_compression(http::head_writer &to, const compression_terms &terms) noexcept {
  constexpr string_view name("Sec-WebSocket-Extensions");
  constexpr string_view text(
      "permessage-deflate; server_no_context_takeover; client_no_context_takeover; server_max_window_bits=");
  constexpr std::size_t without = text.size() - string_view("; server_max_window_bits=").size();
  if (!terms.server_window_bits.has_value()) {
    to.header(name, text.substr(0, without));
    return;
  }
  const unsigned bits = *terms.server_window_bits;
  RELOCO_ASSERT(bits >= 8 && bits <= 15, "websocket: a window has 8 to 15 bits");
  array<char, text.size() + 2U> value{};
  value.as_span().first(text.size()).copy_from(span<const char>(text));
  std::size_t size = text.size();
  if (bits >= 10) {
    value[size] = '1';
    ++size;
  }
  value[size] = static_cast<char>('0' + bits % 10U);
  to.header(name, string_view(value.as_span().first(size + 1U)));
}

RELOCO_API void offer_compression(http::head_writer &to) noexcept {
  to.header(string_view("Sec-WebSocket-Extensions"),
            string_view("permessage-deflate; server_no_context_takeover; client_no_context_takeover"));
}

RELOCO_API bool uses_compression(const http::response_head &response) noexcept {
  return response.headers.count(string_view("sec-websocket-extensions")) != 0;
}

/** @brief Whether the only extension in @p response is the compression that `offer_compression` asked for. */
[[nodiscard]] inline bool compression_as_offered(const http::response_head &response) noexcept {
  std::size_t extensions = 0;
  bool good = true;
  http::detail::each_token(
      response.headers, string_view("sec-websocket-extensions"), [&](string_view element) noexcept {
        ++extensions;
        deflate_parameters p;
        good = each_deflate_parameter(
                   element, [&p](string_view name, string_view value) noexcept { return p.take(name, value); }) &&
               p.server_alone && !p.client_window;
        return good;
      });
  return good && extensions == 1;
}

RELOCO_API result<void> check_response(const http::response_head &response, string_view key, bool offered) noexcept {
  const http::header_list &headers = response.headers;
  const array<char, 28> accept = accept_for(key);
  if (response.status != 101 || !headers.has_token(string_view("upgrade"), string_view("websocket")) ||
      !headers.has_token(string_view("connection"), string_view("upgrade")) ||
      headers.count(string_view("sec-websocket-accept")) != 1 ||
      headers.find(string_view("sec-websocket-accept")) != string_view(accept.as_span()) ||
      (uses_compression(response) && !(offered && compression_as_offered(response)))) {
    return reloco::unexpected(error::protocol_error);
  }
  return {};
}

RELOCO_API void write_request(http::head_writer &to, string_view target, string_view host, string_view key) noexcept {
  to.request(string_view("GET"), target)
      .header(string_view("Host"), host)
      .header(string_view("Upgrade"), string_view("websocket"))
      .header(string_view("Connection"), string_view("Upgrade"))
      .header(string_view("Sec-WebSocket-Version"), string_view("13"))
      .header(string_view("Sec-WebSocket-Key"), key);
}

RELOCO_API void write_response(http::head_writer &to, string_view key) noexcept {
  const array<char, 28> accept = accept_for(key);
  to.response(101)
      .header(string_view("Upgrade"), string_view("websocket"))
      .header(string_view("Connection"), string_view("Upgrade"))
      .header(string_view("Sec-WebSocket-Accept"), string_view(accept.as_span()));
}

RELOCO_API result<optional<frame_header>> parse_frame_header(span<const std::byte> bytes, bool compression) noexcept {
  const auto at = [bytes](std::size_t i) noexcept { return std::to_integer<unsigned>(bytes[i]); };
  if (bytes.empty()) {
    return optional<frame_header>();
  }
  const unsigned op = at(0) & 0x0FU;
  frame_header out;
  out.op = static_cast<opcode>(op);
  out.final = (at(0) & 0x80U) != 0;
  out.compressed = (at(0) & 0x40U) != 0;
  if ((at(0) & 0x30U) != 0 || (out.compressed && (!compression || (op != 1 && op != 2))) || (op > 2 && op < 8) || op > 10 || (is_control(out.op) && !out.final)) {
    return reloco::unexpected(error::protocol_error);
  }
  if (bytes.size() < 2) {
    return optional<frame_header>();
  }
  const unsigned length = at(1) & 0x7FU;
  const bool masked = (at(1) & 0x80U) != 0;
  if (is_control(out.op) && length > 125) {
    return reloco::unexpected(error::protocol_error);
  }
  const std::size_t extended = length == 126 ? 2U : length == 127 ? 8U : 0U;
  out.size = 2U + extended + (masked ? 4U : 0U);
  if (bytes.size() < out.size) {
    return optional<frame_header>();
  }
  out.length = extended == 0 ? length : 0U;
  for (std::size_t i = 0; i < extended; ++i) {
    out.length = out.length << 8U | at(2 + i);
  }
  // The shortest form is the only one, and the top bit is not used.
  if ((extended == 2 && out.length < 126) || (extended == 8 && (out.length < 0x10000U || (out.length >> 63U) != 0))) {
    return reloco::unexpected(error::protocol_error);
  }
  if (masked) {
    mask_key key{};
    key.as_span().copy_from(bytes.subspan(2U + extended, 4));
    out.mask = key;
  }
  return optional<frame_header>(out);
}

RELOCO_API frame_prefix::frame_prefix(const frame_header &header) noexcept {
  RELOCO_ASSERT(!is_control(header.op) || (header.final && header.length <= 125),
                "websocket: a control frame is final and has at most 125 bytes");
  RELOCO_ASSERT(!header.compressed || header.op == opcode::text || header.op == opcode::binary,
                "websocket: only the first frame of a message says that it is compressed");
  const std::size_t extended = header.length < 126 ? 0U : header.length < 0x10000U ? 2U : 8U;
  const auto short_length = extended == 0 ? static_cast<unsigned>(header.length) : extended == 2 ? 126U : 127U;
  bytes_[0] = static_cast<std::byte>(static_cast<unsigned>(header.op) | (header.final ? 0x80U : 0U) |
                                     (header.compressed ? 0x40U : 0U));
  bytes_[1] = static_cast<std::byte>(short_length | (header.mask.has_value() ? 0x80U : 0U));
  for (std::size_t i = 0; i < extended; ++i) {
    bytes_[2U + i] = static_cast<std::byte>((header.length >> (8U * (extended - 1U - i))) & 0xFFU);
  }
  size_ = 2U + extended;
  if (header.mask.has_value()) {
    bytes_.as_span().subspan(size_, 4).copy_from(header.mask->as_span());
    size_ += 4U;
  }
}

RELOCO_API void apply_mask(span<std::byte> data, const mask_key &key, std::uint64_t offset) noexcept {
  // Eight bytes at a time, with the key turned to where the data begins.
  array<std::byte, 8> turned{};
  for (std::size_t i = 0; i < turned.size(); ++i) {
    turned[i] = key[static_cast<std::size_t>((offset + i) % 4U)];
  }
  std::uint64_t wide = 0;
  RELOCO_UNSAFE("copies the 8 bytes of turned") { std::memcpy(&wide, turned.data(), sizeof(wide)); }
  while (data.size() >= sizeof(wide)) {
    std::uint64_t word = 0;
    RELOCO_UNSAFE("data has at least 8 bytes, as the loop checks") { std::memcpy(&word, data.data(), sizeof(word)); }
    word ^= wide;
    RELOCO_UNSAFE("data has at least 8 bytes, as the loop checks") { std::memcpy(data.data(), &word, sizeof(word)); }
    data = data.subspan(sizeof(word));
  }
  for (std::size_t i = 0; i < data.size(); ++i) {
    data[i] ^= turned[i];
  }
}

RELOCO_API std::uint16_t close_code_for(error e) noexcept {
  switch (e) {
  case error::protocol_error:
    return close_code::protocol;
  case error::bad_message:
    return close_code::invalid_data;
  case error::message_too_large:
    return close_code::too_large;
  default:
    return close_code::internal_error;
  }
}

RELOCO_API result<close_info> parse_close(span<const std::byte> data) noexcept {
  if (data.empty()) {
    return close_info{};
  }
  if (data.size() == 1) {
    return reloco::unexpected(error::protocol_error);
  }
  close_info out;
  out.code = static_cast<std::uint16_t>(std::to_integer<unsigned>(data[0]) << 8U | std::to_integer<unsigned>(data[1]));
  // Registered codes that may be sent, and those for libraries and applications.
  const bool known =
      (out.code >= 1000 && out.code <= 1014 && out.code != 1004 && out.code != 1005 && out.code != 1006) ||
      (out.code >= 3000 && out.code <= 4999);
  if (!known) {
    return reloco::unexpected(error::protocol_error);
  }
  out.reason = string_view::from_bytes(data.subspan(2));
  if (!out.reason.is_valid_utf8()) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}

RELOCO_API close_data::close_data(std::uint16_t code, string_view reason) noexcept {
  bytes_[0] = static_cast<std::byte>(code >> 8U);
  bytes_[1] = static_cast<std::byte>(code & 0xFFU);
  std::size_t size = std::min(reason.size(), bytes_.size() - 2U);
  while (size != 0 && size < reason.size() && (static_cast<unsigned char>(reason[size]) & 0xC0U) == 0x80U) {
    --size;
  }
  bytes_.as_span().subspan(2, size).copy_from(reason.substr(0, size).as_bytes());
  size_ += size;
}

RELOCO_API unexpected<error> message_reader::fail(error e) noexcept {
  failure_ = e;
  return reloco::unexpected(e);
}

/** @brief `frame_` has just been read. */
RELOCO_API result<void> message_reader::begin_frame() noexcept {
  if (frame_.mask.has_value() != (self_ == role::server)) {
    return reloco::unexpected(error::protocol_error);
  }
  if (!is_control(frame_.op)) {
    if ((frame_.op == opcode::continuation) != in_message_) {
      return reloco::unexpected(error::protocol_error);
    }
    if (!in_message_) {
      message_op_ = frame_.op;
      message_compressed_ = frame_.compressed;
      size_ = 0;
      in_message_ = true;
    }
    if (frame_.length > storage_.size() - size_) {
      return reloco::unexpected(error::message_too_large);
    }
  }
  taken_ = 0;
  in_frame_ = true;
  return {};
}

/** @brief The last frame of a message is complete. */
RELOCO_API result<message> message_reader::end_message() noexcept {
  if (is_control(frame_.op)) {
    const auto data = span<const std::byte>(control_).first(static_cast<std::size_t>(frame_.length));
    if (frame_.op == opcode::close) {
      if (auto info = parse_close(data); !info) {
        return reloco::unexpected(info.error());
      }
      closed_ = true;
      return message{message_kind::close, data};
    }
    return message{frame_.op == opcode::ping ? message_kind::ping : message_kind::pong, data};
  }
  in_message_ = false;
  span<const std::byte> data = span<const std::byte>(storage_).first(size_);
  if (message_compressed_) {
    const auto size = inflate_message(data, unpack_->storage, unpack_->work);
    if (!size) {
      return reloco::unexpected(size.error() == error::capacity_exceeded ? error::message_too_large : size.error());
    }
    data = span<const std::byte>(unpack_->storage).first(*size);
  }
  const message out{message_op_ == opcode::text ? message_kind::text : message_kind::binary, data};
  if (out.kind == message_kind::text && !out.text().is_valid_utf8()) {
    return reloco::unexpected(error::bad_message);
  }
  return out;
}

RELOCO_API result<message_part> message_reader::next(span<const std::byte> in) noexcept {
  if (failure_.has_value()) {
    return reloco::unexpected(*failure_);
  }
  if (closed_) {
    return message_part{in.size(), nullopt};
  }
  std::size_t at = 0;
  for (;;) {
    while (!in_frame_) {
      if (at == in.size()) {
        return message_part{at, nullopt};
      }
      header_[header_size_] = in[at];
      ++header_size_;
      ++at;
      const auto header = parse_frame_header(span<const std::byte>(header_).first(header_size_), unpack_.has_value());
      if (!header) {
        return fail(header.error());
      }
      if (header->has_value()) {
        frame_ = **header;
        header_size_ = 0;
        if (auto r = begin_frame(); !r) {
          return fail(r.error());
        }
      }
    }
    const std::uint64_t left = frame_.length - taken_;
    const std::size_t n = left < in.size() - at ? static_cast<std::size_t>(left) : in.size() - at;
    const bool control = is_control(frame_.op);
    const span<std::byte> to =
        control ? control_.as_span().subspan(static_cast<std::size_t>(taken_), n) : storage_.subspan(size_, n);
    to.copy_from(in.subspan(at, n));
    if (frame_.mask.has_value()) {
      apply_mask(to, *frame_.mask, taken_);
    }
    at += n;
    taken_ += n;
    size_ += control ? 0U : n;
    if (taken_ != frame_.length) {
      return message_part{at, nullopt};
    }
    in_frame_ = false;
    if (frame_.final) {
      const auto done = end_message();
      if (!done) {
        return fail(done.error());
      }
      return message_part{at, *done};
    }
  }
}

} // namespace websocket
