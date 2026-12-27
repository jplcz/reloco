// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file websocket.hpp
 * @brief WebSocket (RFC 6455) in memory the caller provides: the handshake, on the heads of `http.hpp`, and frames and
 * messages. No allocation, and no reading or writing of its own: `io/websocket.hpp` connects it to a reactor.
 *
 * @code
 * // A server: the request came through http::parse_request.
 * auto key = websocket::check_request(*request);                 // protocol_not_supported: answer 426
 * http::head_writer w(out.as_span());
 * websocket::write_response(w, *key);                            // add Sec-WebSocket-Protocol here if you chose one
 * auto reply = w.finish();
 *
 * websocket::message_reader messages(websocket::role::server, storage);  // storage: the longest message
 * auto part = messages.next(received);
 * if (part->message.has_value() && part->message->kind == websocket::message_kind::text) { ... }
 * @endcode
 *
 * - A browser sends the page's `Origin`, and sends its cookies whatever the page: a server that trusts cookies must
 *   check it.
 * - A client masks what it sends, with a new key for every frame that its peers cannot guess: use a secure generator,
 *   such as `posix/entropy.hpp`. A server does not mask.
 * - A `ping` is answered with a `pong` of the same data, and a `close` with a `close`; the reader hands them over and
 *   answers nothing itself.
 * - Compression (`permessage-deflate`, RFC 7692) is used only if the program asks for it on both sides of this file:
 *   `accept_compression` or `offer_compression` in the handshake, a `message_reader` with a `decompressor`, and
 *   `deflate_message` for what it sends. Each message is compressed alone, so a connection keeps no window between
 * them. Do not compress secrets together with text that others choose: the length tells about the secret (CRIME,
 * BREACH).
 *
 * Errors: `protocol_error` for a peer that breaks the rules, `bad_message` for text that is not UTF-8,
 * `message_too_large` for a message longer than the storage. `close_code_for` gives the code to close with.
 */

#include "array.hpp"
#include "base64.hpp"
#include "detail/crypto/soft_hash.hpp"
#include "digest.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "http.hpp"
#include "inflate.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace reloco {

namespace websocket {

// ---- handshake --------------------------------------------------------------------------------------------------

/** @brief The `Sec-WebSocket-Key` of a client: 16 random bytes, in base64. */
[[nodiscard]] RELOCO_API array<char, 24> make_key(const array<std::byte, 16> &random) noexcept;
/** @brief The `Sec-WebSocket-Accept` that answers @p key. */
[[nodiscard]] RELOCO_API array<char, 28> accept_for(string_view key) noexcept;

/** @brief Whether @p request asks for a WebSocket: its key. `bad_message` if it does not, `protocol_not_supported` for
 * another version of the protocol than 13. */
[[nodiscard]] RELOCO_LT_RETURN(input)
    RELOCO_API result<string_view> check_request(const http::request_head &request RELOCO_LT_INNER(input)) noexcept;
/** @brief Whether @p response opens the WebSocket that the request with @p key asked for; `protocol_error` if not.
 * @p offered tells that the request had `offer_compression`; `uses_compression` then tells whether it was accepted. */
[[nodiscard]] RELOCO_API result<void> check_response(const http::response_head &response, string_view key,
                                                     bool offered = false) noexcept;

/** @brief Writes the request, except for its end: more headers and `finish` may follow. */
RELOCO_API void write_request(http::head_writer &to, string_view target, string_view host, string_view key) noexcept;
/** @brief Writes the response that accepts @p key, except for its end. */
RELOCO_API void write_response(http::head_writer &to, string_view key) noexcept;

/** @brief A client's offer of compression that a server can accept. */
struct compression_terms {
  /** @brief If the client limits the window that the server compresses with, its size in bits, to be confirmed. */
  optional<unsigned> server_window_bits{};
};
/** @brief The first offer of compression in @p request that a server can accept, which compresses with a window of
 * @p window_bits, the size of its `basic_deflate_workspace`. */
[[nodiscard]] RELOCO_API optional<compression_terms> accept_compression(const http::request_head &request,
                                                                        unsigned window_bits = 15) noexcept;
/** @brief Adds the header that accepts @p terms to a response. */
RELOCO_API void write_compression(http::head_writer &to, const compression_terms &terms) noexcept;
/** @brief Adds the header that offers compression to a request. */
RELOCO_API void offer_compression(http::head_writer &to) noexcept;
/** @brief Whether the server accepted the offer; @p response has passed `check_response`. */
[[nodiscard]] RELOCO_API bool uses_compression(const http::response_head &response) noexcept;

// ---- frames -----------------------------------------------------------------------------------------------------

using mask_key = array<std::byte, 4>;

enum class opcode : unsigned char { continuation = 0, text = 1, binary = 2, close = 8, ping = 9, pong = 10 };
/** @brief Close, ping and pong: never fragmented, with at most 125 bytes, and allowed between fragments. */
[[nodiscard]] constexpr bool is_control(opcode op) noexcept { return (static_cast<unsigned>(op) & 8U) != 0; }

struct frame_header {
  opcode op{opcode::continuation};
  bool final{true};       ///< The last frame of its message.
  bool compressed{false}; ///< In the first frame of a message: its data is compressed.
  optional<mask_key> mask{};
  std::uint64_t length{0}; ///< Of the data after the header.
  std::size_t size{0};     ///< Of the header itself, once parsed.
};

/** @brief Parses the header at the beginning of @p bytes; nothing if it is not all there. A compressed message is a
 * `protocol_error` unless @p compression was agreed to. */
[[nodiscard]] RELOCO_API result<optional<frame_header>> parse_frame_header(span<const std::byte> bytes,
                                                                           bool compression = false) noexcept;

/** @brief The bytes that go before a frame's data. */
class frame_prefix {
public:
  /** @brief `size` of @p header is ignored. */
  RELOCO_API explicit frame_prefix(const frame_header &header) noexcept;
  [[nodiscard]] span<const std::byte> bytes() const & noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_).first(size_);
  }

private:
  array<std::byte, 14> bytes_{};
  std::size_t size_{2};
};

/** @brief Masks @p data, or takes the mask off. @p offset is where it is in the frame's data. */
RELOCO_API void apply_mask(span<std::byte> data, const mask_key &key, std::uint64_t offset = 0) noexcept;

// ---- closing ----------------------------------------------------------------------------------------------------

namespace close_code {
inline constexpr std::uint16_t normal = 1000;
inline constexpr std::uint16_t going_away = 1001;
inline constexpr std::uint16_t protocol = 1002;
inline constexpr std::uint16_t unsupported_data = 1003;
inline constexpr std::uint16_t none = 1005; ///< Never sent: the peer gave no code.
inline constexpr std::uint16_t invalid_data = 1007;
inline constexpr std::uint16_t policy = 1008;
inline constexpr std::uint16_t too_large = 1009;
inline constexpr std::uint16_t internal_error = 1011;
} // namespace close_code

/** @brief The code that tells the peer about @p e, an error of a `message_reader`. */
[[nodiscard]] RELOCO_API std::uint16_t close_code_for(error e) noexcept;

struct RELOCO_POINTER close_info {
  std::uint16_t code{close_code::none};
  string_view reason;
};
/** @brief Reads the data of a close message. */
[[nodiscard]] RELOCO_API result<close_info> parse_close(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept;

/** @brief The data of a close message to send. A reason over 123 bytes is cut, between characters. */
class close_data {
public:
  RELOCO_API explicit close_data(std::uint16_t code, string_view reason = {}) noexcept;
  [[nodiscard]] span<const std::byte> bytes() const & noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_).first(size_);
  }

private:
  array<std::byte, 125> bytes_{};
  std::size_t size_{2};
};

// ---- messages ---------------------------------------------------------------------------------------------------

/** @brief Which side this program is. */
enum class role : unsigned char { server, client };

enum class message_kind : unsigned char { text, binary, close, ping, pong };

struct RELOCO_POINTER message {
  message_kind kind{message_kind::binary};
  span<const std::byte> data;
  [[nodiscard]] string_view text() const noexcept { return string_view::from_bytes(data); }
};

struct RELOCO_POINTER message_part {
  std::size_t consumed{0}; ///< The bytes of the input that are done with.
  optional<websocket::message> message{};
};

/** @brief What a `message_reader` needs for compressed messages. */
struct RELOCO_POINTER decompressor {
  span<std::byte> storage; ///< Takes one message after decompression; a longer one is `message_too_large`.
  inflate_workspace &work;
};

/** @brief Puts messages together from the bytes of a connection. */
class RELOCO_POINTER message_reader {
public:
  /** @brief @p storage takes one message; a longer one is `message_too_large`. */
  message_reader(role self, span<std::byte> storage RELOCO_LIFETIMEBOUND) noexcept : storage_(storage), self_(self) {}
  /** @brief For a connection with compression. @p storage takes one message as it is sent. */
  message_reader(role self, span<std::byte> storage RELOCO_LIFETIMEBOUND,
                 decompressor unpack RELOCO_LIFETIMEBOUND) noexcept
      : storage_(storage), unpack_(unpack), self_(self) {}

  /**
   * @brief Looks at @p in, the bytes that follow those consumed so far, up to the end of a message. Without one, all of
   * @p in is consumed. The message is a view into this reader and its storage, until the next call. After a close
   * message, everything is ignored. An error is final.
   */
  [[nodiscard]] RELOCO_API result<message_part> next(span<const std::byte> in) noexcept RELOCO_LIFETIMEBOUND;

  /** @brief A close message was received. */
  [[nodiscard]] bool closed() const noexcept { return closed_; }
  /** @brief Nothing of an incomplete message has been received: the connection could end here. */
  [[nodiscard]] bool idle() const noexcept { return header_size_ == 0 && !in_frame_ && !in_message_; }

private:
  [[nodiscard]] RELOCO_API unexpected<error> fail(error e) noexcept;
  [[nodiscard]] RELOCO_API result<void> begin_frame() noexcept;
  [[nodiscard]] RELOCO_API result<message> end_message() noexcept RELOCO_LIFETIMEBOUND;

  span<std::byte> storage_;
  optional<decompressor> unpack_{};
  std::size_t size_{0}; // of the message so far
  array<std::byte, 125> control_{};
  array<std::byte, 14> header_{};
  std::size_t header_size_{0};
  frame_header frame_{};
  std::uint64_t taken_{0}; // of the frame's data
  optional<error> failure_{};
  role self_;
  opcode message_op_{opcode::binary};
  bool message_compressed_{false};
  bool in_frame_{false};
  bool in_message_{false};
  bool closed_{false};
};

} // namespace websocket

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "websocket.ipp"
#endif

} // namespace reloco
