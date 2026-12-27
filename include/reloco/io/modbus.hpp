// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file modbus.hpp
 * @brief Modbus on a reactor, over any stream (`stream.hpp`): `modbus_call` asks a device, `modbus_server` is one. The
 * messages are those of `reloco/modbus.hpp`.
 *
 * @code
 * using transport = io::tcp_transport<io::reactor>;         // or the stream of a serial port, with modbus::rtu
 *
 * const io::modbus_client<modbus::tcp> client;             // what lasts from one call to the next
 * io::modbus_call<transport, modbus::tcp> call(r, client);
 * call.start(stream, unit, modbus::read_holding_registers(100, 4), [](reloco::result<modbus::pdu> a) noexcept {
 *   if (!a) return;
 *   if (auto v = modbus::registers_in(a->bytes(), 4)) use(v->at(0));
 * });
 * auto a = co_await io::modbus_request(r, client, stream, unit, modbus::read_coils(0, 8));  // C++20
 *
 * io::modbus_server<transport, modbus::tcp, pump> server(r);
 * server.start(stream, my_pump, [](reloco::result<void> end) noexcept { ... }, shutdown);   // for each connection
 * @endcode
 *
 * - One call at a time on each stream, all with the same client, and a new client for a new stream.
 * - An answer that comes after its time is over is dropped with `modbus::tcp`, which numbers them. A serial line cannot
 *   tell it from the next one, so make the timeout long enough for the slowest device.
 * - The device is shared between the connections, so its `write` is `const`, and what it changes is in atomics, cells
 * or behind a lock.
 */

#include "../array.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../modbus.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "detail/operation_awaiter.hpp"
#include "reactor.hpp"
#include "stream.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

template <typename Stream, typename Framing> class modbus_call;

/** @brief What the calls on one stream have in common: how long they may take, and what has come for none of them.
 * @p Framing is `modbus::rtu` or `modbus::tcp`. It must outlive the calls. */
template <typename Framing> class modbus_client {
public:
  /** @brief @p timeout is for each call. */
  explicit modbus_client(duration timeout = duration::from_secs(1)) noexcept : timeout_(timeout) {}
  modbus_client(const modbus_client &) = delete;
  modbus_client &operator=(const modbus_client &) = delete;
  ~modbus_client() = default;

private:
  template <typename, typename> friend class modbus_call;
  struct leftovers {
    array<std::byte, modbus::max_frame> in{};
    std::size_t got{0};
    std::uint16_t number{0};
  };
  duration timeout_;
  RELOCO_UNSAFE("an atomic flag: whether a call uses the rest")
  mutable std::atomic<bool> used_{false};
  RELOCO_UNSAFE("only for the call that has set used_, on its strand")
  mutable leftovers state_{};
};

/** @brief Asks a device, one thing at a time; see the file comment. */
template <typename Stream, typename Framing> class modbus_call {
public:
  using reactor_type = typename Stream::reactor_type;
  using value_type = modbus::pdu;
  using cancel_signal = typename reactor_type::cancel_signal;
  using handler_type = inplace_function<void(result<modbus::pdu> &&), RELOCO_IO_HANDLER_CAPACITY>;

  modbus_call(const reactor_type &r RELOCO_LIFETIMEBOUND,
              const modbus_client<Framing> &client RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), client_(std::addressof(client)), strand_(r), stop_(r), read_(r, strand_),
        write_(r, strand_), step_(r, strand_), done_(r) {
    // The handlers reach this call through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a call does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<modbus_call> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept {
        if (self->active_ && self->time() >= self->due_) {
          self->late_ = true;
          (void)self->stop_.emit();
        }
      });
      step_.on_run([self]() noexcept { self->step(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  modbus_call(const modbus_call &) = delete;
  modbus_call &operator=(const modbus_call &) = delete;
  /** @brief The handler does not run. */
  ~modbus_call() { leave_client(); }

  /**
   * @brief Sends @p request to the device @p unit at the other end of @p s; @p handler gets its answer, on the reactor.
   * If the device refuses, that is an answer: see `modbus::exception_in`. With `modbus::rtu` and unit 0, which is
   * everybody, there is none: an empty one, as soon as the request is out. Errors: `invalid_argument` for an empty
   * request, `timed_out`, `bad_message`, `connection_reset`, those of the stream, and `busy` while another call uses
   * the client. Not while this one is `busy()`. Ends with `operation_canceled` when @p cancel is emitted.
   */
  template <typename Handler>
  void start(const Stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint8_t unit, const modbus::pdu &request,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(s, unit, request, std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, unless it has its answer. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      cancel_requested_.store(true, std::memory_order_release);
      (void)step_.post();
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = detail::pinned_self<modbus_call>;
  static constexpr bool numbered = std::is_same_v<Framing, modbus::tcp>;

  [[nodiscard]] const modbus_client<Framing> &client() const noexcept {
    RELOCO_UNSAFE("the constructor's client, which outlives this") { return *client_; }
  }
  void leave_client() noexcept {
    if (std::exchange(entered_, false)) {
      client().used_.store(false, std::memory_order_release);
    }
  }

  template <typename Handler>
  void begin(const Stream &s, std::uint8_t unit, const modbus::pdu &request, Handler &&handler,
             value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<modbus::pdu>>,
                  "io: the handler must be callable noexcept with result<modbus::pdu>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    stream_ = std::addressof(s);
    unit_ = unit;
    pdu_ = request;
    handler_ = std::forward<Handler>(handler);
    failure_ = nullopt;
    entered_ = !client().used_.exchange(true, std::memory_order_acq_rel);
    cancel_requested_.store(false, std::memory_order_relaxed);
    stop_.reset();
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives this; the "
                    "slot disconnects when it ends or dies") {
        slot_.connect(*cancel);
      }
    }
    begun_.store(true, std::memory_order_release); // hands the fields above to the strand
    (void)step_.post();
  }

  // Everything from here to deliver() runs on the strand, one at a time. While it is active, one operation runs.

  void step() noexcept {
    const bool canceled = cancel_requested_.load(std::memory_order_acquire);
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      late_ = false;
      if (!entered_) {
        end(error::busy);
        return;
      }
      ++client().state_.number;
      const auto frame = Framing::write(out_.as_span(), unit_, pdu_.bytes(), client().state_.number);
      if (canceled || !frame) {
        end(canceled ? error::operation_canceled : frame.error());
        return;
      }
      if (!numbered) {
        client().state_.got = 0; // whatever it is, it is too late
      }
      size_ = frame->size();
      sent_ = 0;
      due_ = time() + client().timeout_;
      RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_at(*reactor_, due_); }
      write();
    } else if (active_ && canceled) {
      (void)stop_.emit(); // the handler of what runs does the rest
    }
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  void end(optional<error> failure) noexcept {
    active_ = false;
    failure_ = failure;
    (void)timer_.cancel();
    (void)done_.post(); // nothing of *this after this line
  }
  /** @brief At the start of each handler: whether it went well; if not, that was all. */
  [[nodiscard]] bool proceed(const result<std::size_t> &n) noexcept {
    if (cancel_requested_.load(std::memory_order_acquire)) {
      end(error::operation_canceled);
    } else if (late_) {
      end(error::timed_out);
    } else if (!n) {
      end(n.error());
    } else {
      return true;
    }
    return false;
  }

  void write() noexcept {
    RELOCO_UNSAFE("as in the constructor; the stream is that of start(), which outlives this") {
      const self_pointer self(this);
      stream_->start_write(
          write_, out_.as_span().subspan(sent_, size_ - sent_),
          [self](result<std::size_t> n) noexcept {
            if (!self->proceed(n)) {
              return;
            }
            self->sent_ += *n;
            if (self->sent_ < self->size_) {
              self->write();
            } else if (!numbered && self->unit_ == 0) {
              self->pdu_ = modbus::pdu();
              self->end(nullopt);
            } else {
              self->look();
            }
          },
          stop_);
    }
  }
  void read() noexcept {
    RELOCO_UNSAFE("as in the constructor; the stream is that of start(), which outlives this, as does the client") {
      const self_pointer self(this);
      stream_->start_read(
          read_, client().state_.in.as_span().subspan(client().state_.got),
          [self](result<std::size_t> n) noexcept {
            if (!self->proceed(n)) {
              return;
            }
            if (*n == 0) {
              self->end(error::connection_reset);
              return;
            }
            self->client().state_.got += *n;
            self->look();
          },
          stop_);
    }
  }
  /** @brief Whether the answer is there. */
  void look() noexcept {
    auto &rest = client().state_;
    for (;;) {
      const auto f = Framing::read(rest.in.as_span().first(rest.got));
      if (!f) {
        rest.got = 0;
        end(f.error() == error::invalid_argument ? error::bad_message : f.error());
        return;
      }
      if (!f->has_value()) {
        read(); // there is room, as a frame is never longer than the buffer
        return;
      }
      const modbus::frame &answer = **f;
      const bool ours = answer.unit == unit_ && (!numbered || answer.transaction == rest.number);
      optional<error> failure;
      if (ours) {
        if (const auto good = modbus::check_answer(pdu_.bytes(), answer.pdu);
            !good && good.error() != error::permission_denied) {
          failure = good.error();
        }
      }
      const std::size_t used = answer.consumed;
      if (ours) {
        pdu_.assign(answer.pdu); // last: f refers to what moves now
      }
      for (std::size_t i = used; i < rest.got; ++i) {
        rest.in[i - used] = rest.in[i];
      }
      rest.got -= used;
      if (ours) {
        end(failure);
        return;
      }
    }
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    leave_client();
    result<modbus::pdu> outcome(pdu_);
    if (failure_.has_value()) {
      outcome = reloco::unexpected(*failure_);
    }
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(std::move(outcome));
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const Stream> stream_{};
  value_ptr<const modbus_client<Framing>> client_;
  handler_type handler_{};
  modbus::pdu pdu_{}; // the request, and then the answer
  optional<error> failure_{};
  array<std::byte, modbus::max_frame> out_{};
  std::size_t size_{0};
  std::size_t sent_{0};
  instant due_{};
  std::uint8_t unit_{0};
  bool entered_{false}; // the client is ours
  bool active_{false};
  bool late_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  typename reactor_type::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::timer timer_{};
  typename reactor_type::completion step_;
  typename reactor_type::completion done_;
  typename reactor_type::cancel_slot slot_{};
  typename reactor_type::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

struct modbus_server_options {
  optional<std::uint8_t> unit{}; ///< Which device this is; others are not answered. Nothing: any. Needed with `rtu`.
  /** @brief With `rtu`: a frame that is not complete after such a silence is dropped. */
  duration silence{duration::from_millis(50)};
};

/** @brief Answers what comes on one stream from one device; see the file comment, and `modbus::serve` for @p Device. */
template <typename Stream, typename Framing, typename Device> class modbus_server {
public:
  using reactor_type = typename Stream::reactor_type;
  using value_type = void;
  using cancel_signal = typename reactor_type::cancel_signal;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  explicit modbus_server(const reactor_type &r RELOCO_LIFETIMEBOUND, const modbus_server_options &options = {}) noexcept
      : reactor_(std::addressof(r)), options_(options), strand_(r), stop_(r), read_(r, strand_), write_(r, strand_),
        step_(r, strand_), quit_(r, strand_), done_(r) {
    // The handlers reach this server through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a server does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<modbus_server> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept {
        if (self->time() >= self->due_) {
          self->got_ = 0;
          self->fresh_ = true;
        }
      });
      step_.on_run([self]() noexcept { self->step(); });
      quit_.on_run([self]() noexcept {
        self->canceled_ = true;
        self->step();
      });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  modbus_server(const modbus_server &) = delete;
  modbus_server &operator=(const modbus_server &) = delete;
  /** @brief The handler does not run. */
  ~modbus_server() = default;

  /** @brief Answers what comes on @p s from @p device, until the other side ends the stream or @p cancel is emitted,
   * which is a success, or the stream fails. Then calls @p handler with the `result<void>`, on the reactor. */
  template <typename Handler>
  void start(const Stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS, const Device &device RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(s, device, std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it, with success. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      (void)quit_.post(); // that alone, as the handler may destroy this as soon as anything can be seen
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = detail::pinned_self<modbus_server>;
  static constexpr bool serial = std::is_same_v<Framing, modbus::rtu>;

  template <typename Handler>
  void begin(const Stream &s, const Device &device, Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: the handler must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    stream_ = std::addressof(s);
    device_ = std::addressof(device);
    handler_ = std::forward<Handler>(handler);
    outcome_ = {};
    (void)quit_.cancel();
    canceled_ = false;
    stop_.reset();
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives this; the "
                    "slot disconnects when it ends or dies") {
        slot_.connect(*cancel);
      }
    }
    begun_.store(true, std::memory_order_release); // hands the fields above to the strand
    (void)step_.post();
  }

  // Everything from here to deliver() runs on the strand, one at a time. While it is active, one operation runs.

  void step() noexcept {
    const bool canceled = canceled_;
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      got_ = 0;
      if (canceled) {
        end({});
      } else {
        read();
      }
    } else if (active_ && canceled) {
      (void)stop_.emit(); // the handler of what runs does the rest
    }
  }
  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  void end(result<void> how) noexcept {
    active_ = false;
    outcome_ = std::move(how);
    (void)timer_.cancel();
    (void)done_.post(); // nothing of *this after this line
  }

  void read() noexcept {
    fresh_ = false;
    if (serial && got_ != 0) {
      due_ = time() + options_.silence;
      RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_at(*reactor_, due_); }
    }
    RELOCO_UNSAFE("as in the constructor; the stream is that of start(), which outlives this") {
      const self_pointer self(this);
      stream_->start_read(
          read_, in_.as_span().subspan(got_), [self](result<std::size_t> n) noexcept { self->has_read(n); }, stop_);
    }
  }
  void has_read(const result<std::size_t> &n) noexcept {
    (void)timer_.cancel();
    if (canceled_ || (n && *n == 0)) {
      end({});
      return;
    }
    if (!n) {
      end(reloco::unexpected(n.error()));
      return;
    }
    if (fresh_) { // the read began behind bytes that are dropped since
      for (std::size_t i = 0; i < *n; ++i) {
        in_[i] = in_[began_ + i];
      }
    }
    got_ += *n;
    look();
  }
  /** @brief Answers the next frame, if there is a whole one. */
  void look() noexcept {
    for (;;) {
      const auto f = Framing::read(in_.as_span().first(got_), false);
      if (!f) {
        if (!serial) {
          end(reloco::unexpected(f.error()));
          return;
        }
        got_ = 0; // noise: whoever has sent it tries again
        began_ = 0;
        read();
        return;
      }
      if (!f->has_value()) {
        began_ = got_;
        read(); // there is room, as a frame is never longer than the buffer
        return;
      }
      const modbus::frame &request = **f;
      const bool everybody = serial && request.unit == 0;
      size_ = 0;
      if (everybody || !options_.unit.has_value() || request.unit == *options_.unit) {
        RELOCO_UNSAFE("the device of start(), which outlives this") {
          const auto answer = modbus::serve(request.pdu, *device_, pdu_.as_span());
          if (answer && !everybody) {
            const auto frame = Framing::write(out_.as_span(), request.unit, *answer, request.transaction);
            size_ = frame ? frame->size() : 0;
          }
        }
      }
      const std::size_t used = request.consumed;
      for (std::size_t i = used; i < got_; ++i) {
        in_[i - used] = in_[i];
      }
      got_ -= used;
      if (size_ != 0) {
        sent_ = 0;
        write();
        return;
      }
    }
  }
  void write() noexcept {
    RELOCO_UNSAFE("as in the constructor; the stream is that of start(), which outlives this") {
      const self_pointer self(this);
      stream_->start_write(
          write_, out_.as_span().subspan(sent_, size_ - sent_),
          [self](result<std::size_t> n) noexcept { self->has_written(n); }, stop_);
    }
  }
  void has_written(const result<std::size_t> &n) noexcept {
    if (canceled_) {
      end({});
    } else if (!n) {
      end(reloco::unexpected(n.error()));
    } else {
      sent_ += *n;
      if (sent_ < size_) {
        write();
      } else {
        look();
      }
    }
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    const result<void> outcome = outcome_;
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(outcome);
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const Stream> stream_{};
  value_ptr<const Device> device_{};
  modbus_server_options options_;
  handler_type handler_{};
  result<void> outcome_{};
  array<std::byte, modbus::max_frame> in_{};
  array<std::byte, modbus::max_frame> out_{};
  array<std::byte, modbus::max_pdu> pdu_{};
  std::size_t got_{0};
  std::size_t began_{0}; // where the read that runs puts its bytes
  std::size_t size_{0};
  std::size_t sent_{0};
  instant due_{};
  bool fresh_{false}; // silence has ended what was there when the read began
  bool active_{false};
  std::atomic<bool> begun_{false};
  bool canceled_{false};
  std::atomic<bool> busy_{false};
  typename reactor_type::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::timer timer_{};
  typename reactor_type::completion step_;
  typename reactor_type::completion quit_;
  typename reactor_type::completion done_;
  typename reactor_type::cancel_slot slot_{};
  typename reactor_type::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io

namespace reloco {
template <typename Framing>
struct RELOCO_UNSAFE("plain data that one call at a time uses") is_send<io::modbus_client<Framing>> : std::true_type {};
template <typename Framing>
struct RELOCO_UNSAFE("used_ lets one call at a time use the rest")
    is_sync<io::modbus_client<Framing>> : std::true_type {};
template <typename Stream, typename Framing>
struct RELOCO_UNSAFE("the callbacks run one at a time, on the call's strand, which begun_ and done_ order with its "
                     "owner; the handler is Send (start requires it); the reactor and the stream are Sync and outlive "
                     "it") is_send<io::modbus_call<Stream, Framing>>
    : std::conjunction<is_sync<Stream>, is_sync<typename Stream::reactor_type>> {};
template <typename Stream, typename Framing>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::modbus_call<Stream, Framing>> : is_send<io::modbus_call<Stream, Framing>> {};
template <typename Stream, typename Framing, typename Device>
struct RELOCO_UNSAFE("as for modbus_call; the device is Sync and outlives it")
    is_send<io::modbus_server<Stream, Framing, Device>>
    : std::conjunction<is_sync<Stream>, is_sync<Device>, is_sync<typename Stream::reactor_type>> {};
template <typename Stream, typename Framing, typename Device>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::modbus_server<Stream, Framing, Device>> : is_send<io::modbus_server<Stream, Framing, Device>> {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Stream, typename Framing> struct RELOCO_POINTER start_modbus {
  const Stream &stream;
  std::uint8_t unit;
  modbus::pdu request;
  template <typename Handler>
  void operator()(modbus_call<Stream, Framing> &op, Handler handler,
                  value_ptr<const typename Stream::reactor_type::cancel_signal> cancel) noexcept {
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null, and is the signal of modbus_request, which outlives the operation") {
        op.start(stream, unit, request, handler, *cancel);
      }
    } else {
      op.start(stream, unit, request, handler);
    }
  }
};
} // namespace detail

/** @brief `co_await`: asks the device @p unit at the other end of @p s, and yields its answer, a `modbus::pdu` (see
 * `modbus_call::start`). Ends with `operation_canceled` when @p cancel is emitted. */
template <typename Stream, typename Framing>
detail::operation_awaiter<typename Stream::reactor_type, modbus_call<Stream, Framing>,
                          detail::start_modbus<Stream, Framing>>
modbus_request(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND,
    const modbus_client<Framing> &client RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND, std::uint8_t unit,
    const modbus::pdu &request,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, client, {s, unit, request}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
