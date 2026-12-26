// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file stream.hpp
 * @brief Streams that are not descriptors: what the operations of `fd_ops.hpp`, `async_fd.hpp`, `buffered.hpp` and
 * `copy.hpp` need from anything else that is read and written, such as an encrypted connection, a stream that
 * compresses, or memory (`memory_stream.hpp`). tokio's `AsyncRead` and `AsyncWrite`.
 *
 * All those operations take a stream where they take a descriptor, so a function template works with both:
 *
 * @code
 * template <typename Reactor, typename Stream>
 * reloco::task<void> greet(const Reactor &r, const Stream &peer) {        // a net::tcp_stream, or a stream
 *   auto in = io::read_buffer::try_create(4096);
 *   auto name = co_await io::async_read_line(r, peer, *in);
 *   ...
 * }
 * @endcode
 *
 * In C++17 the operation object of `async_read_line`, for one, is `read_line_operation<Reactor>` for a descriptor and
 * `stream_read_line_operation<Stream>` for a stream.
 *
 * A stream is a class with
 *
 * @code
 * using reactor_type = ...;
 *
 * // To be read:
 * using read_operation = ...;
 * template <typename Handler>
 * void start_read(read_operation &op, span<std::byte> buf, Handler &&handler,
 *                 optional<const typename reactor_type::cancel_signal &> cancel) const noexcept;
 *
 * // To be written, with the same Handler and cancel:
 * using write_operation = ...;
 * start_write(write_operation &op, span<const std::byte> data, handler, cancel)
 *
 * using finish_operation = ...;
 * start_finish(finish_operation &op, handler, cancel)
 * @endcode
 *
 * - `start_read` hands the handler a `result<std::size_t>`: at least 1 and at most `buf.size()` bytes, or 0 at the end.
 *   It is not called with an empty buffer.
 * - `start_write` hands it how many bytes were taken, at least 1.
 * - `start_finish` hands it a `result<void>` once the other side will see the end. What was written goes first.
 * - The handler, of up to one pointer of captures, runs exactly once per start, on the reactor and never inside the
 *   `start_` function. Buffer and stream are borrowed until then.
 * - An operation object is made from the reactor, or from it and a `strand` for the handler; it does not move, may be
 *   started again from its handler, and drops the handler when destroyed. `cancel` ends it with `operation_canceled`,
 *   unless it has moved bytes: then those are its outcome, and none are lost.
 * - One read and one write may run at the same time.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "detail/post_operation.hpp"
#include "detail/stepped_operation.hpp"
#include "detail/stream_step.hpp"
#include "fd_ops.hpp"
#include "reactor.hpp"

#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {

struct any_handler {
  template <typename T> void operator()(T &&) const noexcept {}
};
template <typename S> using cancel_of = const typename S::reactor_type::cancel_signal &;

template <typename S, typename = void> struct is_reader : std::false_type {};
template <typename S>
struct is_reader<S, std::void_t<decltype(std::declval<const S &>().start_read(
                        std::declval<typename S::read_operation &>(), std::declval<span<std::byte>>(),
                        std::declval<any_handler>(), std::declval<cancel_of<S>>()))>> : std::true_type {};
template <typename S, typename = void> struct is_writer : std::false_type {};
template <typename S>
struct is_writer<S,
                 std::void_t<decltype(std::declval<const S &>().start_write(
                                 std::declval<typename S::write_operation &>(), std::declval<span<const std::byte>>(),
                                 std::declval<any_handler>(), std::declval<cancel_of<S>>())),
                             decltype(std::declval<const S &>().start_finish(
                                 std::declval<typename S::finish_operation &>(), std::declval<any_handler>(),
                                 std::declval<cancel_of<S>>()))>> : std::true_type {};

} // namespace detail

/** @brief Whether @p S is a stream that can be read (see the file comment). */
template <typename S> inline constexpr bool is_async_reader_v = detail::is_reader<S>::value;
/** @brief Whether @p S is a stream that can be written and finished. */
template <typename S> inline constexpr bool is_async_writer_v = detail::is_writer<S>::value;

namespace detail {

/** @brief A step on a stream, for `stepped_operation`. */
template <typename Stream, typename Step> class RELOCO_POINTER on_stream : public fd::stepper<Step> {
public:
  on_stream(const Stream &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
            Step step RELOCO_LIFETIMEBOUND) noexcept
      : fd::stepper<Step>(std::move(step)), stream_(std::addressof(s)) {}

  template <typename Part, typename Handler, typename Cancel>
  void begin(Part &part RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler handler, const Cancel &cancel) noexcept {
    RELOCO_UNSAFE("stream_ is the caller's stream, borrowed for the operation") {
      if constexpr (Step::reads) {
        stream_->start_read(part, this->bytes(), handler, cancel);
      } else {
        stream_->start_write(part, this->bytes(), handler, cancel);
      }
    }
  }

private:
  value_ptr<const Stream> stream_;
};

template <typename Stream, bool Reads> struct part_for {
  using type = typename Stream::read_operation;
};
template <typename Stream> struct part_for<Stream, false> {
  using type = typename Stream::write_operation;
};

} // namespace detail

/** @brief Runs a kind of operation on a @p Stream, as `fd_operation` does on a descriptor. Use the aliases. */
template <typename Stream, typename Step>
using stream_operation = detail::stepped_operation<typename Stream::reactor_type, detail::on_stream<Stream, Step>,
                                                   typename detail::part_for<Stream, Step::reads>::type>;

/** @brief Runs `async_read_some` on a stream. */
template <typename Stream> using stream_read_some_operation = stream_operation<Stream, detail::fd::read_some_step>;
/** @brief Runs `async_read` on a stream. */
template <typename Stream> using stream_read_operation = stream_operation<Stream, detail::fd::read_all_step>;
/** @brief Runs `async_write_some` on a stream. */
template <typename Stream> using stream_write_some_operation = stream_operation<Stream, detail::fd::write_some_step>;
/** @brief Runs `async_write` on a stream. */
template <typename Stream> using stream_write_operation = stream_operation<Stream, detail::fd::write_all_step>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`.

/** @brief Reads what is available, at most `buf.size()` bytes: the count, 0 at the end. */
template <typename Stream, typename Handler>
void async_read_some(stream_read_some_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                     span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                     optional<const typename Stream::reactor_type::cancel_signal &> cancel
                         RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({s, detail::fd::read_some_step(buf)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Reads until @p buf is full or the stream ends: the count. */
template <typename Stream, typename Handler>
void async_read(stream_read_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) =
                    nullopt) noexcept {
  op.start({s, detail::fd::read_all_step(buf)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Writes as much of @p data as fits: the count. */
template <typename Stream, typename Handler>
void async_write_some(stream_write_some_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                      span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                      optional<const typename Stream::reactor_type::cancel_signal &> cancel
                          RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({s, detail::fd::write_some_step(data)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Writes all of @p data: its size. */
template <typename Stream, typename Handler>
void async_write(stream_write_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                 span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                 optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) =
                     nullopt) noexcept {
  op.start({s, detail::fd::write_all_step(data)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Tells the other side that nothing more will be written, after what was. The operation object is the stream's
 * own `finish_operation`. */
template <typename Stream, typename Handler, std::enable_if_t<is_async_writer_v<Stream>, int> = 0>
void async_finish(typename Stream::finish_operation &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                  optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) =
                      nullopt) noexcept {
  s.start_finish(op, std::forward<Handler>(handler), cancel);
}

#if RELOCO_IO_HAS_FD_OPS

/**
 * @brief A connected socket as a stream, for code that takes only streams, such as a stream that wraps another one.
 * @p Socket has `borrow()` and `shutdown(net::shutdown_mode)`, as those of `net/socket.hpp`; it is borrowed, and must
 * not block.
 */
template <typename Reactor, typename Socket> class RELOCO_POINTER socket_stream {
public:
  using reactor_type = Reactor;
  using read_operation = read_some_operation<Reactor>;
  using write_operation = write_some_operation<Reactor>;
  using finish_operation = detail::post_operation<Reactor>;
  using cancel_ref = optional<const typename Reactor::cancel_signal &>;

  explicit socket_stream(const Socket &s RELOCO_LIFETIMEBOUND) noexcept : socket_(std::addressof(s)) {}

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("socket_ is the constructor's socket, which outlives this stream") {
      op.start(detail::fd::stream_op(fd_arg(*socket_), detail::fd::read_some_step(buf)), std::forward<Handler>(handler),
               cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    RELOCO_UNSAFE("socket_ is the constructor's socket, which outlives this stream") {
      op.start(detail::fd::stream_op(fd_arg(*socket_), detail::fd::write_some_step(data)),
               std::forward<Handler>(handler), cancel.as_ptr());
    }
  }
  template <typename Handler>
  void start_finish(finish_operation &op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                    cancel_ref) const noexcept {
    RELOCO_UNSAFE("socket_ is the constructor's socket, which outlives this stream") {
      op.start(socket_->shutdown(reloco::net::shutdown_mode::write), std::forward<Handler>(handler));
    }
  }

private:
  value_ptr<const Socket> socket_;
};

#endif // RELOCO_IO_HAS_FD_OPS

} // namespace reloco::io

#if RELOCO_IO_HAS_FD_OPS
namespace reloco {
template <typename Reactor, typename Socket>
struct RELOCO_UNSAFE("a borrow of the socket") is_send<io::socket_stream<Reactor, Socket>> : is_sync<Socket> {};
template <typename Reactor, typename Socket>
struct RELOCO_UNSAFE("a borrow of the socket; reading and writing go through its const functions")
    is_sync<io::socket_stream<Reactor, Socket>> : is_sync<Socket> {};
} // namespace reloco
#endif

#include "detail/operation_awaiter.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Stream, typename Step> struct RELOCO_POINTER start_on_stream {
  on_stream<Stream, Step> what;
  template <typename Operation, typename Handler, typename Cancel>
  void operator()(Operation &op, Handler handler, Cancel cancel) noexcept {
    op.start(std::move(what), handler, cancel);
  }
};
template <typename Stream> struct RELOCO_POINTER start_finish {
  value_ptr<const Stream> stream;
  template <typename Handler>
  void operator()(typename Stream::finish_operation &op, Handler handler,
                  value_ptr<const typename Stream::reactor_type::cancel_signal> cancel) const noexcept {
    using cancel_ref = optional<const typename Stream::reactor_type::cancel_signal &>;
    RELOCO_UNSAFE("the stream and the signal async_finish() took by lifetimebound reference, which outlive the "
                  "awaiter") {
      stream->start_finish(op, handler, cancel ? cancel_ref(*cancel) : cancel_ref());
    }
  }
};
} // namespace detail

/** @brief The awaitable of an operation on a stream. */
template <typename Stream, typename Step>
using stream_awaiter = detail::operation_awaiter<typename Stream::reactor_type, stream_operation<Stream, Step>,
                                                 detail::start_on_stream<Stream, Step>>;

// The same as awaitables: `co_await` yields the `result<T>` that the handler above gets.

/** @brief Reads what is available, at most `buf.size()` bytes: the count, 0 at the end. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_some_step> async_read_some(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    span<std::byte> buf RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::read_some_step(buf)}}, cancel.as_ptr()};
}

/** @brief Reads until @p buf is full or the stream ends: the count. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_all_step> async_read(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    span<std::byte> buf RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::read_all_step(buf)}}, cancel.as_ptr()};
}

/** @brief Writes as much of @p data as fits: the count. */
template <typename Stream, std::enable_if_t<is_async_writer_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::write_some_step> async_write_some(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    span<const std::byte> data RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::write_some_step(data)}}, cancel.as_ptr()};
}

/** @brief Writes all of @p data: its size. */
template <typename Stream, std::enable_if_t<is_async_writer_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::write_all_step> async_write(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    span<const std::byte> data RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::write_all_step(data)}}, cancel.as_ptr()};
}

/** @brief Tells the other side that nothing more will be written, after what was. */
template <typename Stream, std::enable_if_t<is_async_writer_v<Stream>, int> = 0>
detail::operation_awaiter<typename Stream::reactor_type, typename Stream::finish_operation,
                          detail::start_finish<Stream>>
async_finish(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {std::addressof(s)}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
