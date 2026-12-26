// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http.hpp
 * @brief HTTP/1.1 messages (`reloco/http.hpp`) on a reactor: reading heads and bodies from a descriptor or a stream
 * (`stream.hpp`), through a `read_buffer` whose size is the longest head.
 *
 * @code
 * template <typename Reactor, typename Stream>
 * reloco::task<void> serve(const Reactor &r, const Stream &peer) {
 *   auto in = io::read_buffer::try_create(8192);
 *   auto out = io::write_buffer::try_create(8192);
 *   for (bool more = true; more;) {
 *     auto head = co_await io::async_read_head(r, peer, *in);      // result<optional<span<const std::byte>>>
 *     if (!head || !head->has_value()) co_return;                  // capacity_exceeded: too long, answer 431
 *     reloco::array<http::header, 32> storage{};
 *     auto request = http::parse_request(**head, storage.as_span());
 *     ...                                                          // take what you need: the next read moves the head
 *     auto framing = http::framing_of(*request);                   // an error: answer 400, or 501, and close
 *     http::body_decoder body(*framing);
 *     more = http::keeps_alive(request->version, request->headers);
 *     for (;;) {
 *       auto part = co_await io::async_read_body(r, peer, *in, body);
 *       if (!part || part->empty()) break;                         // an error, or the end of the body
 *     }
 *     ...                                                          // http::head_writer, async_write_buffered
 *   }
 * }
 * @endcode
 *
 * The body must be read to its end before the next head. After a `101 Switching Protocols`, what the peer has already
 * sent of the new protocol is in the `read_buffer`.
 *
 * What works on descriptors exists only where `RELOCO_IO_HAS_FD_OPS`.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../http.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "async_fd.hpp"
#include "buffered.hpp"
#include "stream.hpp"

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief The format of `async_read_head`: up to and with the empty line that ends a head. */
class http_head_format {
public:
  using value_type = span<const std::byte>;

  [[nodiscard]] result<optional<frame_position>> parse(const frame_input &in) const noexcept {
    const auto at = http::find_head(in.bytes, in.searched);
    return at.has_value() ? optional<frame_position>(frame_position{at->begin, at->size, at->begin + at->size})
                          : optional<frame_position>();
  }
  [[nodiscard]] static value_type view(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept { return bytes; }
};

/** @brief Adds @p data to @p out as one chunk of a chunked body, or nothing with `capacity_exceeded`. No data adds
 * nothing; `http::last_chunk` ends the body. */
[[nodiscard]] inline result<void> append_chunk(write_buffer &out, span<const std::byte> data) noexcept {
  if (data.empty()) {
    return {};
  }
  const http::chunk_header head(data.size());
  const std::size_t framing = head.text().size() + http::chunk_end.size();
  if (out.available() < framing || out.available() - framing < data.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  (void)out.append(head.text());
  (void)out.append(data);
  return out.append(http::chunk_end);
}

namespace detail::fd {

class RELOCO_POINTER read_body_step {
public:
  using value_type = span<const std::byte>;
  static constexpr bool reads = true;

  read_body_step(read_buffer &in RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                 http::body_decoder &body RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : in_(std::addressof(in)), body_(std::addressof(body)) {}

  [[nodiscard]] optional<result<value_type>> check() noexcept {
    RELOCO_UNSAFE("in_ and body_ are the caller's, borrowed for the operation") {
      const auto part = body_->next(in_->buffered(), closed_);
      if (!part) {
        return result<value_type>(reloco::unexpected(part.error()));
      }
      in_->consume(part->consumed);
      if (part->ended || !part->data.empty()) {
        return result<value_type>(part->data);
      }
      return nullopt;
    }
  }
  [[nodiscard]] span<std::byte> room() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { return buffer_access::space(*in_); }
  }
  void moved(std::size_t n) noexcept {
    closed_ = n == 0;
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { buffer_access::added(*in_, n); }
  }

private:
  value_ptr<read_buffer> in_;
  value_ptr<http::body_decoder> body_;
  bool closed_{false};
};

} // namespace detail::fd

#if RELOCO_IO_HAS_FD_OPS

/** @brief Runs `async_read_head`. */
template <typename Reactor>
using read_head_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<http_head_format>>>;
/** @brief The next head, for `http::parse_request` or `http::parse_response`: an `optional<span<const std::byte>>`,
 * nothing at the end of the stream. `capacity_exceeded` if it does not fit in @p in. */
template <typename Reactor, typename Handler>
void async_read_head(
    read_head_operation<Reactor> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
    read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({from, detail::fd::read_frame_step<http_head_format>(in, http_head_format())},
           std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Runs `async_read_body`. */
template <typename Reactor>
using read_body_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::read_body_step>>;
/** @brief The next piece of a body, a view into @p in; empty at its end. `out_of_bounds` if the stream ends before. */
template <typename Reactor, typename Handler>
void async_read_body(
    read_body_operation<Reactor> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
    read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), http::body_decoder &body RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({from, detail::fd::read_body_step(in, body)}, std::forward<Handler>(handler), cancel.as_ptr());
}

#endif // RELOCO_IO_HAS_FD_OPS

// The same on streams (stream.hpp).

/** @brief Runs `async_read_head` on a stream. */
template <typename Stream>
using stream_read_head_operation = stream_operation<Stream, detail::fd::read_frame_step<http_head_format>>;
/** @brief The next head, for `http::parse_request` or `http::parse_response`: an `optional<span<const std::byte>>`,
 * nothing at the end of the stream. `capacity_exceeded` if it does not fit in @p in. */
template <typename Stream, typename Handler>
void async_read_head(stream_read_head_operation<Stream> &op, const Stream &from RELOCO_LIFETIME_CAPTURE_BY(op),
                     read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                     optional<const typename Stream::reactor_type::cancel_signal &> cancel
                         RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({from, detail::fd::read_frame_step<http_head_format>(in, http_head_format())},
           std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Runs `async_read_body` on a stream. */
template <typename Stream> using stream_read_body_operation = stream_operation<Stream, detail::fd::read_body_step>;
/** @brief The next piece of a body, a view into @p in; empty at its end. `out_of_bounds` if the stream ends before. */
template <typename Stream, typename Handler>
void async_read_body(stream_read_body_operation<Stream> &op, const Stream &from RELOCO_LIFETIME_CAPTURE_BY(op),
                     read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
                     http::body_decoder &body RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                     optional<const typename Stream::reactor_type::cancel_signal &> cancel
                         RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({from, detail::fd::read_body_step(in, body)}, std::forward<Handler>(handler), cancel.as_ptr());
}

#if RELOCO_HAS_COROUTINES

// As awaitables: `co_await` yields the `result<T>` that the handler above gets.

#if RELOCO_IO_HAS_FD_OPS

/** @brief The next head, for `http::parse_request` or `http::parse_response`: an `optional<span<const std::byte>>`,
 * nothing at the end of the stream. `capacity_exceeded` if it does not fit in @p in. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<http_head_format>>>
async_read_head(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from, read_buffer &in RELOCO_LIFETIMEBOUND,
                optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(from, detail::fd::read_frame_step<http_head_format>(in, http_head_format())),
          cancel.as_ptr()};
}

/** @brief The next piece of a body, a view into @p in; empty at its end. `out_of_bounds` if the stream ends before. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_body_step>>
async_read_body(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from, read_buffer &in RELOCO_LIFETIMEBOUND,
                http::body_decoder &body RELOCO_LIFETIMEBOUND,
                optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(from, detail::fd::read_body_step(in, body)), cancel.as_ptr()};
}

#endif // RELOCO_IO_HAS_FD_OPS

/** @brief The next head, for `http::parse_request` or `http::parse_response`: an `optional<span<const std::byte>>`,
 * nothing at the end of the stream. `capacity_exceeded` if it does not fit in @p in. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_frame_step<http_head_format>> async_read_head(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &from RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{from, detail::fd::read_frame_step<http_head_format>(in, http_head_format())}}, cancel.as_ptr()};
}

/** @brief The next piece of a body, a view into @p in; empty at its end. `out_of_bounds` if the stream ends before. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_body_step> async_read_body(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &from RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND, http::body_decoder &body RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{from, detail::fd::read_body_step(in, body)}}, cancel.as_ptr()};
}

#endif // RELOCO_HAS_COROUTINES

} // namespace reloco::io
