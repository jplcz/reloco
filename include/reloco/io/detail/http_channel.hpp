// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// What http_server.hpp and http_client.hpp share: http_channel does one thing at a time on a stream, with a time limit,
// and http_message_io reads and writes the parts of messages with it.

#include "../../array.hpp"
#include "../../duration.hpp"
#include "../../error.hpp"
#include "../../expected.hpp"
#include "../../http.hpp"
#include "../../inplace_function.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../optional_ref.hpp"
#include "../../send_sync.hpp"
#include "../../span.hpp"
#include "../../string_view.hpp"
#include "../../value_ptr.hpp"
#include "../../vector.hpp"
#include "../buffered.hpp"
#include "../http.hpp"
#include "../stream.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io::detail {

/** @brief What an action of an `http_channel` gave: a head or a piece of a body, or nothing at the end. */
using http_progress = optional<span<const std::byte>>;

/**
 * @brief Does one thing at a time on a stream, and calls the handler on the reactor when it is done, failed, was
 * cancelled (`operation_canceled`) or took too long (`timed_out`). The handler may destroy the channel.
 *
 * Everything between `begin` and `deliver` runs on a strand, so the timer, the signals and the stream's operations
 * never meet; between two actions, nothing of them runs.
 */
template <typename Stream> class http_channel {
public:
  using reactor_type = typename Stream::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using cancel_ptr = value_ptr<const cancel_signal>;
  using handler_type = inplace_function<void(result<http_progress>), RELOCO_IO_HANDLER_CAPACITY>;
  using limit = optional<duration>;

  http_channel(const reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
               read_buffer &in RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), stream_(std::addressof(s)), in_(std::addressof(in)), stop_(r), strand_(r),
        read_(r, strand_), write_(r, strand_), finish_(r, strand_), kick_(r, strand_), done_(r) {
    // The handlers reach this channel through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE(
        "a channel does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const pinned_self<http_channel> self(this);
      kick_.on_run([self]() noexcept { self->begin(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept {
        self->late_ = true;
        (void)self->stop_.emit();
      });
      slot_.set_strand(strand_);
      slot_.on_cancel([self]() noexcept { (void)self->stop_.emit(); });
    }
  }
  http_channel(const http_channel &) = delete;
  http_channel &operator=(const http_channel &) = delete;
  ~http_channel() = default;

  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

  /** @brief Reads up to the end of a head; nothing at the end of the stream. */
  template <typename Handler>
  void read_head(limit most, cancel_ptr cancel RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    RELOCO_UNSAFE("in_ is the constructor's buffer, which outlives this") { head_.emplace(*in_, http_head_format()); }
    start(action::head, most, cancel, std::forward<Handler>(handler));
  }
  /** @brief Reads a piece of a body; nothing at its end. */
  template <typename Handler>
  void read_body(http::body_decoder &body RELOCO_LIFETIME_CAPTURE_BY_THIS, limit most,
                 cancel_ptr cancel RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    RELOCO_UNSAFE("in_ is the constructor's buffer, which outlives this") { body_.emplace(*in_, body); }
    start(action::body, most, cancel, std::forward<Handler>(handler));
  }
  /** @brief Writes all of @p first, then all of @p second. */
  template <typename Handler>
  void write(span<const std::byte> first RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<const std::byte> second RELOCO_LIFETIME_CAPTURE_BY_THIS, limit most,
             cancel_ptr cancel RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    first_ = first;
    second_ = second;
    start(action::write, most, cancel, std::forward<Handler>(handler));
  }
  /** @brief Ends the stream's output. With @p unread also reads what still comes, up to a limit, so that closing the
   * connection does not take back what was written last. */
  template <typename Handler>
  void finish(bool unread, limit most, cancel_ptr cancel RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    discard_left_ = unread ? most_discarded : 0;
    start(action::finish, most, cancel, std::forward<Handler>(handler));
  }
  /** @brief Only calls @p handler with @p outcome. */
  template <typename Handler>
  void report(result<http_progress> outcome RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    outcome_ = std::move(outcome);
    start(action::report, nullopt, nullptr, std::forward<Handler>(handler));
  }

private:
  enum class action : unsigned char { report, head, body, write, finish, discard };
  static constexpr std::size_t most_discarded = std::size_t{64} * 1024;

  template <typename Handler>
  void start(action what, limit most, cancel_ptr cancel RELOCO_LIFETIME_CAPTURE_BY_THIS, Handler &&handler) noexcept {
    RELOCO_ASSERT(!busy(), "io: an HTTP connection does one thing at a time");
    what_ = what;
    limit_ = most;
    cancel_ = cancel;
    handler_ = std::forward<Handler>(handler);
    busy_.store(true, std::memory_order_release);
    (void)kick_.post(); // hands the fields to the strand
  }

  // Everything from here to end() runs on the strand.

  void begin() noexcept {
    if (what_ == action::report) {
      (void)done_.post();
      return;
    }
    stop_.reset();
    late_ = false;
    if (cancel_) {
      RELOCO_UNSAFE(
          "cancel_ is not null (checked above) and is the signal the caller passed, which outlives the action; "
          "the slot disconnects when it ends or dies") {
        if (cancel_->emitted()) {
          end(reloco::unexpected(error::operation_canceled));
          return;
        }
        slot_.connect(*cancel_);
      }
    }
    if (limit_.has_value()) {
      RELOCO_UNSAFE("reactor_ is the constructor's reactor, which outlives this") {
        timer_.start_after(*reactor_, *limit_);
      }
    }
    step();
  }

  void step() noexcept {
    RELOCO_UNSAFE("as in the constructor; stream_ and in_ are what it was given, which outlive this") {
      const pinned_self<http_channel> self(this);
      const auto moved = [self](result<std::size_t> n) noexcept { self->moved(n); };
      switch (what_) {
      case action::head:
        if (auto got = head_->check(); got.has_value()) {
          end(std::move(*got));
          return;
        }
        stream_->start_read(read_, head_->room(), moved, stop_);
        return;
      case action::body:
        if (auto got = body_->check(); got.has_value()) {
          if (!*got) {
            end(reloco::unexpected(got->error()));
          } else {
            end((*got)->empty() ? http_progress() : http_progress(**got));
          }
          return;
        }
        stream_->start_read(read_, body_->room(), moved, stop_);
        return;
      case action::write:
        if (first_.empty()) {
          first_ = std::exchange(second_, span<const std::byte>());
        }
        if (first_.empty()) {
          end(http_progress());
          return;
        }
        stream_->start_write(write_, first_, moved, stop_);
        return;
      case action::finish:
        stream_->start_finish(finish_, [self](result<void> r) noexcept { self->finished(r); }, stop_);
        return;
      case action::discard:
        in_->consume(in_->buffered().size());
        stream_->start_read(read_, fd::buffer_access::space(*in_), moved, stop_);
        return;
      case action::report:
        return;
      }
    }
  }

  void moved(result<std::size_t> n) noexcept {
    if (!n) {
      end(reloco::unexpected(n.error()));
      return;
    }
    switch (what_) {
    case action::head:
      head_->moved(*n);
      break;
    case action::body:
      body_->moved(*n);
      break;
    case action::write:
      first_ = first_.subspan(*n);
      break;
    default: // discard: it goes at the next step
      if (*n == 0 || *n >= discard_left_) {
        end(http_progress());
        return;
      }
      discard_left_ -= *n;
    }
    step();
  }

  void finished(result<void> r) noexcept {
    if (!r) {
      end(reloco::unexpected(r.error()));
    } else if (discard_left_ == 0) {
      end(http_progress());
    } else {
      what_ = action::discard;
      step();
    }
  }

  void end(result<http_progress> outcome RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    (void)timer_.cancel();
    (void)slot_.disconnect();
    outcome_ = !outcome && outcome.error() == error::operation_canceled && late_
                   ? result<http_progress>(reloco::unexpected(error::timed_out))
                   : std::move(outcome);
    (void)done_.post(); // nothing of *this after this line
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    const result<http_progress> outcome = outcome_;
    busy_.store(false, std::memory_order_release);
    handler(outcome);
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const Stream> stream_;
  value_ptr<read_buffer> in_;
  cancel_ptr cancel_{};
  handler_type handler_{};
  result<http_progress> outcome_{http_progress()};
  optional<fd::read_frame_step<http_head_format>> head_{};
  optional<fd::read_body_step> body_{};
  span<const std::byte> first_{};
  span<const std::byte> second_{};
  std::size_t discard_left_{0};
  limit limit_{};
  action what_{action::report};
  bool late_{false};
  std::atomic<bool> busy_{false};
  cancel_signal stop_;                   // destroyed after what waits for it
  typename reactor_type::strand strand_; // destroyed after everything that runs on it
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename Stream::finish_operation finish_;
  typename reactor_type::completion kick_;
  typename reactor_type::completion done_;
  typename reactor_type::timer timer_{};
  typename reactor_type::cancel_slot slot_{};
  typename reactor_type::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io::detail

namespace reloco {
template <typename Stream>
struct RELOCO_UNSAFE(
    "under a multi-threaded reactor its callbacks run one at a time, on its strand, which kick_ and "
    "done_ order with its owner; the handler is Send, the reactor is Sync, and a stream's const functions work "
    "from any thread of its reactor")
    is_send<io::detail::http_channel<Stream>> : is_sync<typename Stream::reactor_type> {};
} // namespace reloco

namespace reloco::io::detail {

/** @brief The parts of messages, for the connection classes: heads, bodies in and bodies out. */
template <typename Stream, std::size_t MaxHeaders> class http_message_io {
public:
  using reactor_type = typename Stream::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using void_handler = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;
  using part_handler = inplace_function<void(result<span<const std::byte>>), RELOCO_IO_HANDLER_CAPACITY>;

  http_message_io(const http_message_io &) = delete;
  http_message_io &operator=(const http_message_io &) = delete;

  /** @brief Something was started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return channel_.has_value() && channel_->busy(); }

  /** @brief Reads the next piece of the body: a view that is valid until the next call, empty at the end.
   * `message_too_large` beyond the limit. */
  template <typename Handler>
  void start_read_body(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    on_part_ = std::forward<Handler>(handler);
    next_part();
  }
  /** @brief Appends the rest of the body to @p into. */
  template <typename Handler>
  void start_read_all(vector<std::byte> &into RELOCO_LIFETIME_CAPTURE_BY_THIS,
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    into_ = std::addressof(into);
    on_void_ = std::forward<Handler>(handler);
    next_part();
  }

  /** @brief Sends a piece of a body that was begun without giving it whole. @p data is borrowed until then. */
  template <typename Handler>
  void start_write(span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY_THIS,
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    on_void_ = std::forward<Handler>(handler);
    if (sending_ == sending::nothing || (sending_ == sending::sized && data.size() > left_)) {
      fail_void(sending_ == sending::nothing ? error::invalid_state : error::invalid_argument);
      return;
    }
    std::size_t size = 0;
    if (sending_ == sending::sized) {
      left_ -= data.size();
    } else if (sending_ == sending::chunked && !data.empty() && !mute_) {
      size = put_chunk_end();
      size += put(size, http::chunk_header(data.size()).text().as_bytes());
      owes_chunk_end_ = true;
    }
    send(size, mute_ ? span<const std::byte>() : data);
  }
  /** @brief Ends such a body. `invalid_state` if it is not as long as was said. */
  template <typename Handler>
  void start_finish(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    on_void_ = std::forward<Handler>(handler);
    if (sending_ == sending::nothing || (sending_ == sending::sized && left_ != 0 && !mute_)) { // HEAD has no body
      fail_void(error::invalid_state);
      return;
    }
    std::size_t size = 0;
    if (sending_ == sending::chunked && !mute_) {
      size = put_chunk_end();
      size += put(size, http::last_chunk.as_bytes());
    }
    sending_ = sending::nothing;
    send(size, {});
  }

  /** @brief The most bytes of the body to take in, from here on; at first what the options say. */
  void set_max_body(std::uint64_t bytes) noexcept { max_body_ = bytes; }
  /** @brief The bytes that have come after the last message, for the protocol that was switched to. After `open`. */
  [[nodiscard]] read_buffer &buffer() noexcept RELOCO_LIFETIMEBOUND { return *in_; }

  /** @brief Stops everything; its handlers do not run any more. Only for the destructor of what waits for them. */
  void abandon() noexcept { channel_ = nullopt; }

protected:
  enum class sending : unsigned char { nothing, sized, chunked, until_closed };
  using channel = http_channel<Stream>;
  using cancel_ptr = value_ptr<const cancel_signal>;

  explicit http_message_io(cancel_ptr cancel RELOCO_LIFETIMEBOUND) noexcept : cancel_(cancel) {}
  ~http_message_io() = default;

  [[nodiscard]] result<void> open_io(const reactor_type &r RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                     const Stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t in, std::size_t out,
                                     allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    auto buffer = read_buffer::try_create(in, alloc);
    if (!buffer) {
      return reloco::unexpected(buffer.error());
    }
    auto bytes = vector<std::byte>::try_allocate_sized(alloc, std::max(out, least_out));
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    channel_ = nullopt;
    head_ = vector<std::byte>(alloc);
    in_.emplace(std::move(*buffer));
    out_ = std::move(*bytes);
    channel_.emplace(r, s, *in_);
    return {};
  }

  /** @brief Keeps a copy of a head, so that it stays while the body is read. */
  [[nodiscard]] result<span<const std::byte>> keep_head(span<const std::byte> head) noexcept RELOCO_LIFETIMEBOUND {
    head_.clear();
    if (auto r = head_.try_append(head); !r) {
      return reloco::unexpected(r.error());
    }
    return span<const std::byte>(head_);
  }

  void expect_body(http::body_framing framing) noexcept {
    decoder_ = http::body_decoder(framing);
    declared_ = framing.how == http::body_framing::kind::sized ? framing.size : 0;
    received_ = 0;
  }

  /** @brief Gets ready to send a body: chunked, unless its length is known or the peer knows no chunks. */
  [[nodiscard]] static sending way_to_send(const optional<std::uint64_t> &length, http::version v) noexcept {
    return length.has_value()             ? sending::sized
           : v == http::version::http_1_1 ? sending::chunked
                                          : sending::until_closed;
  }

  /** @brief Copies @p bytes into the output at @p at. */
  std::size_t put(std::size_t at, span<const std::byte> bytes) noexcept {
    std::copy(bytes.begin(), bytes.end(), span<std::byte>(out_).subspan(at).begin());
    return bytes.size();
  }

  /** @brief Writes the first @p size bytes of `out_`, then @p data, and calls `on_void_`. */
  void send(std::size_t size, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (data.size() <= out_.size() - size) { // one packet rather than two
      size += put(size, data);
      data = {};
    }
    RELOCO_UNSAFE("a connection does not move, and channel_ dies with it, so its handler never runs on a dead one") {
      const pinned_self<http_message_io> self(this);
      channel_->write(span<const std::byte>(out_).first(size), data, progress_limit_, cancel_,
                      [self](result<http_progress> r) noexcept { self->sent(r); });
    }
  }
  void fail_void(error e) noexcept {
    RELOCO_UNSAFE("as in send()") {
      const pinned_self<http_message_io> self(this);
      channel_->report(reloco::unexpected(e), [self](result<http_progress> r) noexcept { self->end_void(r); });
    }
  }

  void sent(const result<http_progress> &r) noexcept {
    write_failed_ = write_failed_ || !r;
    end_void(r);
  }
  /** @brief Nothing of *this is touched after the handler is called. */
  void end_void(const result<http_progress> &r) noexcept {
    end_void_with(r ? optional<error>() : optional<error>(r.error()));
  }
  void end_void_with(optional<error> failed) noexcept {
    void_handler handler = std::exchange(on_void_, void_handler{});
    handler(failed ? result<void>(reloco::unexpected(*failed)) : result<void>());
  }

  /** @brief Reads the next piece, after the `100 Continue` that the peer waits for. */
  void next_part() noexcept {
    RELOCO_UNSAFE("as in send()") {
      const pinned_self<http_message_io> self(this);
      if (declared_ > max_body_) {
        channel_->report(reloco::unexpected(error::message_too_large),
                         [self](result<http_progress> r) noexcept { self->got_part(r); });
      } else if (std::exchange(owes_continue_, false)) {
        channel_->write(string_view("HTTP/1.1 100 Continue\r\n\r\n").as_bytes(), {}, progress_limit_, cancel_,
                        [self](result<http_progress> r) noexcept {
                          if (r) {
                            self->next_part();
                          } else {
                            self->got_part(r);
                          }
                        });
      } else {
        channel_->read_body(decoder_, progress_limit_, cancel_,
                            [self](result<http_progress> r) noexcept { self->got_part(r); });
      }
    }
  }
  void got_part(const result<http_progress> &r) noexcept {
    optional<error> failed;
    if (!r) {
      failed = r.error();
    } else if (r->has_value()) {
      received_ += (*r)->size();
      if (received_ > max_body_) {
        failed = error::message_too_large;
      } else if (into_) {
        RELOCO_UNSAFE("into_ is not null (checked above) and is the vector start_read_all() captured") {
          if (auto added = into_->try_append(**r); !added) {
            failed = added.error();
          }
        }
        if (!failed) {
          next_part();
          return;
        }
      }
    }
    if (failed) {
      failure_ = *failed;
      broken_ = true; // the end of the body, and so the next message, cannot be found
    }
    if (into_) {
      into_ = nullptr;
      end_void_with(failed);
      return;
    }
    part_handler handler = std::exchange(on_part_, part_handler{});
    if (failed) {
      handler(reloco::unexpected(*failed));
    } else {
      handler((*r).value_or(span<const std::byte>()));
    }
  }

  static constexpr std::size_t least_out = 64; // a chunk's header, with the end of the one before

  std::size_t put_chunk_end() noexcept {
    return std::exchange(owes_chunk_end_, false) ? put(0, http::chunk_end.as_bytes()) : 0;
  }

  optional<read_buffer> in_{};
  vector<std::byte> out_{};
  vector<std::byte> head_{};
  RELOCO_UNSAFE("views into head_, whose bytes stay until the next head replaces both")
  array<http::header, MaxHeaders> storage_{};
  cancel_ptr cancel_;
  optional<duration> progress_limit_{};
  http::body_decoder decoder_{http::body_framing{}};
  std::uint64_t declared_{0};
  std::uint64_t received_{0};
  std::uint64_t max_body_{0};
  std::uint64_t left_{0}; // to send, of a sized body
  value_ptr<vector<std::byte>> into_{};
  void_handler on_void_{};
  part_handler on_part_{};
  optional<error> failure_{}; // of the last read
  sending sending_{sending::nothing};
  bool mute_{false};           // the answer to HEAD: all but the body
  bool owes_chunk_end_{false}; // written with the next chunk
  bool owes_continue_{false};
  bool broken_{false};          // the end of the body that is being read cannot be found
  bool write_failed_{false};    // what the peer has got is unknown
  optional<channel> channel_{}; // destroyed first
};

} // namespace reloco::io::detail

#if RELOCO_HAS_COROUTINES
#include "../coroutine.hpp"

namespace reloco::io::detail {

/** @brief Awaits something that @p Connection was told to start: `start(connection, handler)`. */
template <typename Connection, typename Value, typename Start> class [[nodiscard]] RELOCO_POINTER http_awaiter {
  using reactor_type = typename Connection::reactor_type;

public:
  http_awaiter(Connection &c RELOCO_LIFETIMEBOUND, Start start RELOCO_LIFETIMEBOUND) noexcept
      : connection_(std::addressof(c)), start_(std::move(start)) {}
  http_awaiter(const http_awaiter &) = delete;
  http_awaiter &operator=(const http_awaiter &) = delete;
  /** @brief A coroutine destroyed while it waits leaves the connection unusable. */
  ~http_awaiter() {
    if (waiting_) {
      RELOCO_UNSAFE("connection_ is the constructor's connection, which outlives this") { connection_->abandon(); }
    }
  }

  [[nodiscard]] bool await_ready() const noexcept { return false; }
  bool await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS
                         RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    sync_.set_handle(h);
    waiting_ = true;
    RELOCO_UNSAFE("this awaiter does not move while suspended (its coroutine frame holds it), and its destructor takes "
                  "the handler back, so it never runs on a dead awaiter; connection_ outlives it") {
      const pinned_self<http_awaiter> self(this);
      start_(*connection_, [self](result<Value> v) noexcept { self->finish(std::move(v)); });
    }
    return sync_.finish_setup(); // nothing of *this after this line
  }
  [[nodiscard]] result<Value> await_resume() noexcept {
    waiting_ = false;
    optional<result<Value>> outcome = std::exchange(outcome_, nullopt);
    return std::move(*outcome);
  }

private:
  void finish(result<Value> &&v) noexcept {
    outcome_.emplace(std::move(v));
    sync_.complete(); // may resume, and so destroy, *this
  }

  value_ptr<Connection> connection_;
  Start start_;
  optional<result<Value>> outcome_{};
  wait_sync sync_{};
  bool waiting_{false};
};

template <typename Value, typename Connection, typename Start>
http_awaiter<Connection, Value, Start> await_http(Connection &c RELOCO_LIFETIMEBOUND,
                                                  Start start RELOCO_LIFETIMEBOUND) noexcept {
  return http_awaiter<Connection, Value, Start>(c, std::move(start));
}

} // namespace reloco::io::detail

namespace reloco {
template <typename Connection, typename Value, typename Start>
struct RELOCO_UNSAFE("its handler runs once and is ordered with the setup by wait_sync's countdown; the coroutine that "
                     "holds it has the connection to itself, which is Send")
    is_send<io::detail::http_awaiter<Connection, Value, Start>> : is_send<Connection> {};
} // namespace reloco
#endif
