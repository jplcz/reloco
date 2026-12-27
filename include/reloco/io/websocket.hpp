// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file websocket.hpp
 * @brief WebSocket messages (`reloco/websocket.hpp`) on a reactor, from a descriptor or a stream (`stream.hpp`).
 *
 * @code
 * // After the handshake, which goes through io/http.hpp; `in` may already hold the first messages.
 * websocket::message_reader messages(websocket::role::server, storage);
 * for (;;) {
 *   auto m = co_await io::async_read_message(r, peer, *in, messages);     // result<optional<websocket::message>>
 *   if (!m || !m->has_value()) break;                                     // an error, or the connection has ended
 *   const websocket::message &got = **m;
 *   if (got.kind == websocket::message_kind::ping) {
 *     (void)io::append_message(*out, websocket::message_kind::pong, got.data);
 *   } else if (got.kind == websocket::message_kind::close) {
 *     (void)io::append_message(*out, websocket::message_kind::close, got.data);
 *   } else {
 *     (void)io::append_message(*out, got.kind, got.data);                 // an echo
 *   }
 *   (void)co_await io::async_flush(r, peer, *out);
 * }                                                                       // after a close there is nothing more
 * @endcode
 *
 * One operation reads and one writes at a time. A message too long for the `write_buffer` goes out as a
 * `websocket::frame_prefix` and the data, both with `async_write_buffered`.
 *
 * What works on descriptors exists only where `RELOCO_IO_HAS_FD_OPS`.
 */

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "../websocket.hpp"
#include "async_fd.hpp"
#include "buffered.hpp"
#include "stream.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief Adds @p data to @p out as one message, or nothing with `capacity_exceeded`. A client gives a @p mask, a new
 * one each time. `invalid_argument` for a ping, pong or close of more than 125 bytes. */
[[nodiscard]] inline result<void> append_message(write_buffer &out, websocket::message_kind kind,
                                                 span<const std::byte> data,
                                                 const optional<websocket::mask_key> &mask = nullopt) noexcept;

/** @brief The same with @p data that `deflate_message` made, on a connection where compression was agreed to.
 * `invalid_argument` for control messages, which are never compressed. */
[[nodiscard]] inline result<void>
append_compressed_message(write_buffer &out, websocket::message_kind kind, span<const std::byte> data,
                          const optional<websocket::mask_key> &mask = nullopt) noexcept;

namespace detail {
[[nodiscard]] inline result<void> append_message(write_buffer &out, websocket::message_kind kind,
                                                 span<const std::byte> data, const optional<websocket::mask_key> &mask,
                                                 bool compressed) noexcept {
  using websocket::opcode;
  constexpr array<opcode, 5> codes{opcode::text, opcode::binary, opcode::close, opcode::ping, opcode::pong};
  websocket::frame_header header;
  header.op = codes[static_cast<std::size_t>(kind)];
  header.mask = mask;
  header.length = data.size();
  header.compressed = compressed;
  if (websocket::is_control(header.op) && (compressed || data.size() > 125)) {
    return reloco::unexpected(error::invalid_argument);
  }
  const websocket::frame_prefix prefix(header);
  if (out.available() < prefix.bytes().size() || out.available() - prefix.bytes().size() < data.size()) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  (void)out.append(prefix.bytes());
  if (!mask.has_value()) {
    return out.append(data);
  }
  for (std::size_t at = 0; at < data.size();) {
    array<std::byte, 64> piece{};
    const std::size_t n = std::min(piece.size(), data.size() - at);
    const span<std::byte> masked = piece.as_span().first(n);
    masked.copy_from(data.subspan(at, n));
    websocket::apply_mask(masked, *mask, at);
    (void)out.append(span<const std::byte>(masked));
    at += n;
  }
  return {};
}
} // namespace detail

inline result<void> append_message(write_buffer &out, websocket::message_kind kind, span<const std::byte> data,
                                   const optional<websocket::mask_key> &mask) noexcept {
  return detail::append_message(out, kind, data, mask, false);
}
inline result<void> append_compressed_message(write_buffer &out, websocket::message_kind kind,
                                              span<const std::byte> data,
                                              const optional<websocket::mask_key> &mask) noexcept {
  return detail::append_message(out, kind, data, mask, true);
}

namespace detail::fd {

class RELOCO_POINTER read_message_step {
public:
  using value_type = optional<websocket::message>;
  static constexpr bool reads = true;

  read_message_step(read_buffer &in RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                    websocket::message_reader &by RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : in_(std::addressof(in)), by_(std::addressof(by)) {}

  [[nodiscard]] optional<result<value_type>> check() noexcept {
    RELOCO_UNSAFE("in_ and by_ are the caller's, borrowed for the operation") {
      if (by_->closed()) {
        return result<value_type>(value_type());
      }
      const auto part = by_->next(in_->buffered());
      if (!part) {
        return result<value_type>(reloco::unexpected(part.error()));
      }
      in_->consume(part->consumed);
      if (part->message.has_value()) {
        return result<value_type>(part->message);
      }
      if (!ended_) {
        return nullopt;
      }
      return by_->idle() ? result<value_type>(value_type())
                         : result<value_type>(reloco::unexpected(error::out_of_bounds));
    }
  }
  [[nodiscard]] span<std::byte> room() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { return buffer_access::space(*in_); }
  }
  void moved(std::size_t n) noexcept {
    ended_ = n == 0;
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { buffer_access::added(*in_, n); }
  }

private:
  value_ptr<read_buffer> in_;
  value_ptr<websocket::message_reader> by_;
  bool ended_{false};
};

} // namespace detail::fd

#if RELOCO_IO_HAS_FD_OPS

/** @brief Runs `async_read_message`. */
template <typename Reactor>
using read_message_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::read_message_step>>;
/** @brief The next message, control messages included: an `optional<websocket::message>`, nothing after a close message
 * or at the end of the stream; `out_of_bounds` if it ends inside a message. */
template <typename Reactor, typename Handler>
void async_read_message(
    read_message_operation<Reactor> &op, fd_arg from RELOCO_LIFETIME_CAPTURE_BY(op),
    read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), websocket::message_reader &by RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({from, detail::fd::read_message_step(in, by)}, std::forward<Handler>(handler), cancel.as_ptr());
}

#endif // RELOCO_IO_HAS_FD_OPS

// The same on streams (stream.hpp).

/** @brief Runs `async_read_message` on a stream. */
template <typename Stream>
using stream_read_message_operation = stream_operation<Stream, detail::fd::read_message_step>;
/** @brief The next message, control messages included: an `optional<websocket::message>`, nothing after a close message
 * or at the end of the stream; `out_of_bounds` if it ends inside a message. */
template <typename Stream, typename Handler>
void async_read_message(stream_read_message_operation<Stream> &op, const Stream &from RELOCO_LIFETIME_CAPTURE_BY(op),
                        read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
                        websocket::message_reader &by RELOCO_LIFETIME_CAPTURE_BY(op),
                        Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                        optional<const typename Stream::reactor_type::cancel_signal &> cancel
                            RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({from, detail::fd::read_message_step(in, by)}, std::forward<Handler>(handler), cancel.as_ptr());
}

#if RELOCO_HAS_COROUTINES

// As awaitables: `co_await` yields the `result<T>` that the handler above gets.

#if RELOCO_IO_HAS_FD_OPS

/** @brief The next message, control messages included: an `optional<websocket::message>`, nothing after a close message
 * or at the end of the stream; `out_of_bounds` if it ends inside a message. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_message_step>>
async_read_message(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg from, read_buffer &in RELOCO_LIFETIMEBOUND,
                   websocket::message_reader &by RELOCO_LIFETIMEBOUND,
                   optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(from, detail::fd::read_message_step(in, by)), cancel.as_ptr()};
}

#endif // RELOCO_IO_HAS_FD_OPS

/** @brief The next message, control messages included: an `optional<websocket::message>`, nothing after a close message
 * or at the end of the stream; `out_of_bounds` if it ends inside a message. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_message_step> async_read_message(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &from RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND, websocket::message_reader &by RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{from, detail::fd::read_message_step(in, by)}}, cancel.as_ptr()};
}

#endif // RELOCO_HAS_COROUTINES

} // namespace reloco::io
