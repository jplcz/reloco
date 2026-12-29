// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http.hpp
 * @brief Reads and writes HTTP/1.1 messages (RFC 9112) in memory the caller provides: no allocation, and no reading or
 * writing of its own. `io/http.hpp` connects it to a reactor.
 *
 * @code
 * reloco::array<http::header, 32> storage{};
 * auto at = http::find_head(received);                       // optional<head_position>: nothing until it is all there
 * auto request = http::parse_request(head_bytes, storage.as_span());
 * if (request->method == "GET" && request->target == "/") { ... }
 * auto host = request->headers.find("host");                 // optional<string_view>, any case
 *
 * auto framing = http::framing_of(*request);                 // how long the body is
 * http::body_decoder body(*framing);
 * auto part = body.next(received_after_the_head);            // a piece of the body, without its chunk headers
 *
 * reloco::array<std::byte, 512> out{};
 * http::head_writer w(out.as_span());
 * w.response(200).header("Content-Type", "text/plain").header("Content-Length", 5);
 * auto bytes = w.finish();                                   // result<span<const std::byte>>
 * @endcode
 *
 * Everything parsed is a view into the caller's bytes.
 *
 * The parser accepts only what cannot be understood in two ways, since a proxy that reads a message differently is how
 * requests are smuggled: lines end with `\r\n`; no space before a header's `:`; no header over several lines; no
 * control characters; and no message with two lengths. Such messages are `error::bad_message`. A target is not decoded
 * or checked beyond its characters.
 */

#include "array.hpp"
#include "detail/http_parameters.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco {

namespace http {

enum class version : unsigned char { http_1_0, http_1_1 };

/** @brief One header line. The value has no spaces around it. */
struct RELOCO_POINTER header {
  string_view name;
  string_view value;
};

/** @brief The headers of a message, in their order. */
class RELOCO_POINTER header_list {
public:
  constexpr header_list() noexcept = default;
  constexpr explicit header_list(span<const header> all RELOCO_LIFETIMEBOUND) noexcept : all_(all) {}

  [[nodiscard]] constexpr span<const header> all() const noexcept { return all_; }
  [[nodiscard]] constexpr std::size_t size() const noexcept { return all_.size(); }

  /** @brief The value of the first header called @p name, in any case. */
  [[nodiscard]] RELOCO_LT_RETURN(input) RELOCO_API optional<string_view> find(string_view name) const noexcept;
  /** @brief How many headers are called @p name. */
  [[nodiscard]] RELOCO_API std::size_t count(string_view name) const noexcept;
  /** @brief Whether @p token, in any case, is an element of the comma-separated lists in the headers called @p name, as
   * `Connection: keep-alive, Upgrade` has `upgrade`. */
  [[nodiscard]] RELOCO_API bool has_token(string_view name, string_view token) const noexcept;

private:
  RELOCO_LT(input) span<const header> all_ {};
};

struct RELOCO_POINTER request_head {
  string_view method;
  string_view target;
  http::version version{version::http_1_1};
  header_list headers;
};

struct RELOCO_POINTER response_head {
  unsigned status{0};
  string_view reason;
  http::version version{version::http_1_1};
  header_list headers;
};

/** @brief Where a head is: `size` bytes from `begin` on, its empty line included. */
struct head_position {
  std::size_t begin;
  std::size_t size;
};

/**
 * @brief Finds the end of the head that begins @p bytes; nothing if it is not all there yet. Empty lines before it are
 * skipped, as a server should. @p searched is how many bytes an earlier call on the same message has seen.
 */
[[nodiscard]] RELOCO_API optional<head_position> find_head(span<const std::byte> bytes,
                                                           std::size_t searched = 0) noexcept;

/**
 * @brief Parses the head of a request: the `size` bytes that `find_head` found. The headers go to @p storage, whose
 * size is the most there may be: `capacity_exceeded` for more (answer 431). `protocol_not_supported` for another
 * version than 1.0 and 1.1 (505), otherwise `bad_message` (400). An HTTP/1.1 request has exactly one `Host`.
 */
[[nodiscard]] RELOCO_API result<request_head> parse_request(span<const std::byte> head RELOCO_LIFETIMEBOUND,
                                                            span<header> storage RELOCO_LIFETIMEBOUND) noexcept;
/** @brief Parses the head of a response, as `parse_request` does. */
[[nodiscard]] RELOCO_API result<response_head> parse_response(span<const std::byte> head RELOCO_LIFETIMEBOUND,
                                                              span<header> storage RELOCO_LIFETIMEBOUND) noexcept;

/** @brief How the end of a body is known. */
struct body_framing {
  enum class kind : unsigned char {
    sized,       ///< `size` bytes; 0 for no body.
    chunked,     ///< Chunks, the last of which says so.
    until_closed ///< The rest of the connection (responses only).
  };
  kind how{kind::sized};
  std::uint64_t size{0};
};

/** @brief How the body of @p head ends. `bad_message` for one that says it in two ways, or wrongly;
 * `unsupported_operation` for a transfer coding other than `chunked` (501). */
[[nodiscard]] RELOCO_API result<body_framing> framing_of(const request_head &head) noexcept;
/** @brief The same for the response to a request of @p method. A 101, or a 2xx to `CONNECT`, has no body: what follows
 * is another protocol. */
[[nodiscard]] RELOCO_API result<body_framing> framing_of(const response_head &head, string_view method) noexcept;

/** @brief Whether the connection may carry another message after this one. A body `until_closed` rules it out too. */
[[nodiscard]] RELOCO_API bool keeps_alive(version v, const header_list &headers) noexcept;
/** @brief Whether the client waits for a `100 Continue` before it sends the body. */
[[nodiscard]] RELOCO_API bool expects_continue(const request_head &head) noexcept;

/** @brief What `body_decoder::next` found. */
struct RELOCO_POINTER body_part {
  span<const std::byte> data; ///< A piece of the body, a view into the input.
  std::size_t consumed;       ///< The bytes of the input that are done with: `data`, and the framing before it.
  bool ended;                 ///< The body is complete, and the next byte belongs to the next message.
};

/** @brief Takes a body out of its framing, piece by piece. */
class body_decoder {
public:
  /** @brief The most bytes of chunk extensions and trailers, which are skipped, in one body. */
  static constexpr std::size_t max_ignored = std::size_t{16} * 1024;

  explicit constexpr body_decoder(body_framing framing) noexcept
      : how_(framing.how), left_(framing.how == body_framing::kind::sized ? framing.size : 0) {}

  /**
   * @brief Looks at @p in, the bytes that follow those consumed so far. `data` is empty if the body has ended, or if
   * more input is needed; then all of @p in is consumed. @p closed says that there is no more: `out_of_bounds` if the
   * body is not complete. `bad_message` for wrong framing, `message_too_large` beyond `max_ignored`; do not go on after
   * an error, since the next message cannot be found.
   */
  [[nodiscard]] RELOCO_API result<body_part> next(span<const std::byte> in RELOCO_LIFETIMEBOUND,
                                                  bool closed = false) noexcept;
  [[nodiscard]] constexpr bool ended() const noexcept {
    return at_ == state::ended || (how_ == body_framing::kind::sized && left_ == 0);
  }

private:
  enum class state : unsigned char {
    size_first,
    size,
    size_space,
    extension,
    size_line_feed,
    data,
    data_return,
    data_line_feed,
    trailer_first,
    trailer,
    trailer_line_feed,
    last_line_feed,
    ended
  };
  [[nodiscard]] RELOCO_API result<void> take_framing(unsigned char c) noexcept;
  [[nodiscard]] RELOCO_API result<void> ignore(unsigned char c) noexcept;
  [[nodiscard]] RELOCO_API result<void> expect(unsigned char c, unsigned char wanted, state next) noexcept;

  body_framing::kind how_;
  state at_{state::size_first};
  std::uint64_t left_; // of the body, or of the chunk
  std::size_t ignored_{0};
};

/** @brief The usual reason phrase of @p status; empty for a status it does not know. */
[[nodiscard]] RELOCO_API string_view reason_phrase(unsigned status) noexcept;

/**
 * @brief Writes a head into the caller's bytes: the first line, headers, `finish`. An error is kept, and `finish`
 * returns it: `capacity_exceeded` if it does not fit, `invalid_argument` for a name, value or target that is not valid,
 * so that no text from elsewhere can add a line, `invalid_state` for calls out of order.
 */
class RELOCO_POINTER head_writer {
public:
  explicit head_writer(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}

  RELOCO_API head_writer &request(string_view method, string_view target,
                                  version v = version::http_1_1) & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief The first line of a response, with the usual reason phrase. */
  RELOCO_API head_writer &response(unsigned status, version v = version::http_1_1) & noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API head_writer &response(unsigned status, string_view reason,
                                   version v = version::http_1_1) & noexcept RELOCO_LIFETIMEBOUND;
  RELOCO_API head_writer &header(string_view name, string_view value) & noexcept RELOCO_LIFETIMEBOUND;
  /** @brief A header whose value is a number, such as `Content-Length`. */
  RELOCO_API head_writer &header(string_view name, std::uint64_t value) & noexcept RELOCO_LIFETIMEBOUND;

  /** @brief Ends the head: the bytes to send. */
  [[nodiscard]] RELOCO_LT_RETURN(output) RELOCO_API result<span<const std::byte>> finish() & noexcept;

private:
  enum class stage : unsigned char { nothing, headers, finished };
  RELOCO_API void begin() noexcept;
  RELOCO_API void put(string_view text) noexcept;
  RELOCO_API void put_number(std::uint64_t value) noexcept;
  RELOCO_API void put_version(version v) noexcept;
  RELOCO_API void require(bool ok, error otherwise) noexcept;

  RELOCO_LT(output) span<std::byte> out_;
  std::size_t size_{0};
  optional<error> failure_{};
  stage at_{stage::nothing};
};

/** @brief The line before a chunk's data; after the data comes `chunk_end`. A chunk of 0 bytes would end the body. */
class chunk_header {
public:
  RELOCO_API explicit chunk_header(std::uint64_t size) noexcept;
  [[nodiscard]] string_view text() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_).first(size_));
  }

private:
  array<char, 18> text_{};
  std::size_t size_{0};
};
/** @brief What follows the data of a chunk. */
inline constexpr string_view chunk_end{"\r\n"};
/** @brief What ends a chunked body, without trailers. */
inline constexpr string_view last_chunk{"0\r\n\r\n"};

} // namespace http

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "http.ipp"
#endif

} // namespace reloco
