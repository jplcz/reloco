// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file can.hpp
 * @brief A CAN bus on a reactor, on Linux: frames, and messages of up to 4095 bytes over them (ISO-TP).
 *
 * @code
 * auto bus = io::can_open("can0");                         // result<posix::can_socket>, not blocking
 *
 * // frames
 * io::receive_can_operation<io::reactor> receive(r);
 * io::async_receive_can(receive, *bus, [](reloco::result<reloco::can_frame> f) noexcept { ... });
 * auto f = co_await io::async_receive_can(r, *bus);        // C++20
 *
 * // a question and its answer
 * io::isotp_options_for<> options;
 * options.link.send_id = 0x7E0;
 * options.link.receive_id = 0x7E8;
 * io::isotp_exchange<io::reactor, 512> ask(r, options);
 * ask.start(*bus, question, buffer, [](reloco::result<reloco::span<const std::byte>> answer) noexcept { ... });
 *
 * // the other side: `out` is for the answer, whose size is the result; 0 for none
 * io::isotp_server<io::reactor, 512> server(r, options.link);
 * server.start(*bus, [](reloco::span<const std::byte> question, reloco::span<std::byte> out) noexcept { return n; },
 *              [](reloco::result<void> end) noexcept { ... }, shutdown);
 * @endcode
 *
 * - Every exchange and every server sees all frames that come to its socket, and takes those with its id. Two at the
 *   same time need a socket each; Linux gives all of them every frame. Set filters (`can_socket::set_filters`), so that
 *   the rest of the bus does not wake the program.
 * - When the queue of the interface is full, a frame waits and is tried again. If it is still there after a second,
 *   something is wrong with the bus: an exchange ends with `timed_out`, and a server drops that answer.
 * - `io/uds.hpp` has the rules of vehicle diagnostics for an exchange.
 *
 * Empty unless `RELOCO_IO_HAS_CAN`: on Linux.
 */

#include "../posix/can_socket.hpp"
#include "fd_ops.hpp"

#if RELOCO_IO_HAS_FD_OPS && RELOCO_HAS_CAN_SOCKET
#define RELOCO_IO_HAS_CAN 1

#include "../array.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../instant.hpp"
#include "../isotp.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../value_ptr.hpp"
#include "async_fd.hpp"
#include "detail/operation_awaiter.hpp"
#include "reactor.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief `posix::can_socket::open`, not blocking. */
[[nodiscard]] inline result<reloco::posix::can_socket> can_open(string_view interface_name) noexcept {
  auto s = reloco::posix::can_socket::open(interface_name);
  if (s) {
    if (auto r = s->set_nonblocking(true); !r) {
      return reloco::unexpected(r.error());
    }
  }
  return s;
}

namespace detail::fd {

class RELOCO_POINTER receive_can_op {
public:
  using value_type = can_frame;
  static constexpr io_events wanted = io_events::readable();

  explicit receive_can_op(
      const reloco::posix::can_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : socket_(std::addressof(s)) {}
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") { return socket_->borrow().as_raw(); }
  }
  [[nodiscard]] optional<result<value_type>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      result<value_type> got = socket_->receive();
      if (!got && got.error() == error::try_again) {
        return nullopt;
      }
      return got;
    }
  }

private:
  value_ptr<const reloco::posix::can_socket> socket_;
};

class RELOCO_POINTER send_can_op {
public:
  using value_type = void;
  static constexpr io_events wanted = io_events::writable();

  send_can_op(const reloco::posix::can_socket &s RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
              const can_frame &frame) noexcept
      : socket_(std::addressof(s)), frame_(frame) {}
  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") { return socket_->borrow().as_raw(); }
  }
  [[nodiscard]] optional<result<void>> attempt() noexcept {
    RELOCO_UNSAFE("socket_ is the caller's socket, borrowed for the operation") {
      result<void> sent = socket_->send(frame_);
      if (!sent && sent.error() == error::try_again) {
        return nullopt;
      }
      return sent;
    }
  }

private:
  value_ptr<const reloco::posix::can_socket> socket_;
  can_frame frame_;
};

} // namespace detail::fd

/** @brief Runs `async_receive_can`. */
template <typename Reactor> using receive_can_operation = fd_operation<Reactor, detail::fd::receive_can_op>;
/** @brief Runs `async_send_can`. */
template <typename Reactor> using send_can_operation = fd_operation<Reactor, detail::fd::send_can_op>;

/** @brief Receives a frame. The handler is `void(result<can_frame>) noexcept`. */
template <typename Reactor, typename Handler>
void async_receive_can(
    receive_can_operation<Reactor> &op, const reloco::posix::can_socket &s RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::fd::receive_can_op(s), std::forward<Handler>(handler), cancel.as_ptr());
}
/** @brief Sends @p frame. The handler is `void(result<void>) noexcept`: `capacity_exceeded` if the queue of the
 * interface is full. */
template <typename Reactor, typename Handler>
void async_send_can(
    send_can_operation<Reactor> &op, const reloco::posix::can_socket &s RELOCO_LIFETIME_CAPTURE_BY(op),
    const can_frame &frame, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::fd::send_can_op(s, frame), std::forward<Handler>(handler), cancel.as_ptr());
}

// ---- messages -----------------------------------------------------------------------------------------------------

/** @brief What a message that came means to an exchange. */
struct isotp_verdict {
  enum class what : std::uint8_t {
    answer, ///< That was it.
    ignore, ///< Not about the question.
    wait,   ///< The answer will come within `longer` from now.
  };
  what is{what::answer};
  duration longer{};
};
/** @brief The first message that comes is the answer. Rules of your own are a class with these three functions. */
struct isotp_plain_rules {
  duration answer{duration::from_millis(1000)};

  /** @brief How long the answer to @p question may take, once that is out; nothing if there is none. */
  [[nodiscard]] optional<duration> wait_for(span<const std::byte> question) const noexcept {
    (void)question;
    return answer;
  }
  [[nodiscard]] isotp_verdict judge(span<const std::byte> question, span<const std::byte> message) const noexcept {
    (void)question;
    (void)message;
    return {};
  }
};
template <typename Rules = isotp_plain_rules> struct isotp_options_for {
  isotp_options link{};
  Rules rules{};
};

namespace detail {

/** @brief Keeps the frames of an `isotp_link` going, as the last member of its @p Owner, which has these functions, all
 * but the last for the strand: `on_begin()`, `on_message(message, now)`, `on_time(now)`, `on_stuck()`, `due()`,
 * `canceled()` and `deliver()`. */
template <typename Reactor, std::size_t MaxMessage, typename Owner> class RELOCO_POINTER isotp_pump {
public:
  using cancel_signal = typename Reactor::cancel_signal;

  isotp_pump(const Reactor &r RELOCO_LIFETIMEBOUND, const isotp_options &options, pinned_self<Owner> owner) noexcept
      : reactor_(std::addressof(r)), owner_(owner), link_(options), strand_(r), stop_(r), send_(r, strand_),
        receive_(r, strand_), step_(r, strand_), quit_(r, strand_), done_(r) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const self_pointer self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->go_on(); });
      step_.on_run([self]() noexcept { self->begin(); });
      quit_.on_run([self]() noexcept { self->quit(); });
      done_.on_run([self]() noexcept { self->owner().deliver(); }); // not on the strand: that may destroy both
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  isotp_pump(const isotp_pump &) = delete;
  isotp_pump &operator=(const isotp_pump &) = delete;
  ~isotp_pump() = default;

  void cancel() noexcept {
    if (busy()) {
      (void)quit_.post(); // that alone, as the handler may destroy this as soon as anything can be seen
    }
  }
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

  void launch(const reloco::posix::can_socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS,
              value_ptr<const cancel_signal> cancel) noexcept {
    socket_ = std::addressof(socket);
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
    begun_.store(true, std::memory_order_release); // hands what was set before to the strand
    (void)step_.post();
  }
  void end(const result<void> &how) noexcept {
    if (!ending_) {
      ending_ = true;
      outcome_ = how;
      (void)timer_.cancel();
      (void)stop_.emit();
    }
  }
  [[nodiscard]] isotp_link<MaxMessage> &link() noexcept RELOCO_LIFETIMEBOUND { return link_; }
  /** @brief Everything that the link had for the bus is out. */
  [[nodiscard]] bool idle() const noexcept { return !sending_ && !held_.has_value(); }
  /** @brief For `deliver`, before it calls the handler, after which nothing of this may be touched. */
  [[nodiscard]] result<void> leave() noexcept {
    (void)slot_.disconnect();
    const result<void> how = outcome_;
    busy_.store(false, std::memory_order_release);
    return how;
  }

private:
  using self_pointer = pinned_self<isotp_pump>;

  [[nodiscard]] instant time() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return reactor_->now(); }
  }
  [[nodiscard]] Owner &owner() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("this is a member of the owner, which does not move") { return *owner_.operator->(); }
  }
  [[nodiscard]] static optional<instant> sooner(optional<instant> a, optional<instant> b) noexcept {
    return !a.has_value() || (b.has_value() && *b < *a) ? b : a;
  }

  // Everything from here on runs on the strand, one at a time.

  void begin() noexcept {
    if (!begun_.exchange(false, std::memory_order_acq_rel)) {
      return;
    }
    active_ = true;
    ending_ = false;
    link_.reset();
    held_ = nullopt;
    if (canceled_) {
      end(Owner::canceled());
    } else {
      owner().on_begin();
    }
    if (!ending_) {
      receive();
    }
    go_on();
  }
  void quit() noexcept {
    canceled_ = true;
    if (active_) {
      end(Owner::canceled());
      settle();
    }
  }
  /** @brief At the end of each handler: sends what there is to send, and waits for the rest. */
  void go_on() noexcept {
    if (active_ && !ending_) {
      const instant now = time();
      if (!sending_) {
        pump(now);
      }
      owner().on_time(now);
      if (!ending_) {
        const optional<instant> next = sending_            ? optional<instant>()
                                       : held_.has_value() ? optional<instant>(again_)
                                                           : link_.next_timeout();
        if (const optional<instant> due = sooner(owner().due(), next); due.has_value()) {
          RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_at(*reactor_, *due); }
        } else {
          (void)timer_.cancel();
        }
      }
    }
    settle();
  }
  void pump(instant now) noexcept {
    if (held_.has_value() && now >= give_up_) {
      held_ = nullopt;
      link_.reset();
      owner().on_stuck();
      return;
    }
    if (!held_.has_value()) {
      held_ = link_.transmit(now);
      again_ = now;
      give_up_ = now + duration::from_secs(1);
    }
    if (held_.has_value() && now >= again_) {
      sending_ = true;
      RELOCO_UNSAFE("as in the constructor; the socket is that of start(), which outlives this") {
        const self_pointer self(this);
        async_send_can(send_, *socket_, *held_, [self](result<void> r) noexcept { self->sent(r); }, stop_);
      }
    }
  }
  void sent(const result<void> &r) noexcept {
    sending_ = false;
    if (r) {
      held_ = nullopt;
    } else if (r.error() == error::capacity_exceeded) { // the queue of the interface is full
      again_ = time() + duration::from_millis(1);
    } else {
      end(r);
    }
    go_on();
  }
  void receive() noexcept {
    receiving_ = true;
    RELOCO_UNSAFE("as in the constructor; the socket is that of start(), which outlives this") {
      const self_pointer self(this);
      async_receive_can(receive_, *socket_, [self](const result<can_frame> &f) noexcept { self->received(f); }, stop_);
    }
  }
  void received(const result<can_frame> &f) noexcept {
    receiving_ = false;
    if (!ending_ && f) {
      const instant now = time();
      const auto m = link_.receive(*f, now); // a message with a piece missing is lost, as if it had not come
      if (m && m->has_value()) {
        RELOCO_UNSAFE("the message is in link_ until the next frame comes, and on_message is done with it before it "
                      "gives link_ something to send, which goes elsewhere") {
          owner_->on_message(**m, now);
        }
      }
    } else if (!ending_ && f.error() != error::bad_message) {
      end(reloco::unexpected(f.error()));
    }
    if (!ending_) {
      receive();
    }
    go_on();
  }
  /** @brief Once nothing runs any more, that is all. */
  void settle() noexcept {
    if (active_ && ending_ && !sending_ && !receiving_) {
      active_ = false;
      (void)done_.post(); // nothing of *this after this line
    }
  }

  value_ptr<const Reactor> reactor_;
  pinned_self<Owner> owner_;
  value_ptr<const reloco::posix::can_socket> socket_{};
  isotp_link<MaxMessage> link_;
  optional<can_frame> held_{}; // on its way out
  instant again_{};
  instant give_up_{};
  result<void> outcome_{};
  bool active_{false};
  bool ending_{false};
  bool sending_{false};
  bool receiving_{false};
  bool canceled_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;              // ends the two operations
  send_can_operation<Reactor> send_;
  receive_can_operation<Reactor> receive_;
  typename Reactor::timer timer_{};
  typename Reactor::completion step_;
  typename Reactor::completion quit_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace detail

/** @brief One question and its answer at a time; see the file comment. */
template <typename Reactor, std::size_t MaxMessage = 4095, typename Rules = isotp_plain_rules>
class RELOCO_POINTER isotp_exchange {
public:
  using value_type = span<const std::byte>;
  using cancel_signal = typename Reactor::cancel_signal;
  using handler_type = inplace_function<void(result<span<const std::byte>>), RELOCO_IO_HANDLER_CAPACITY>;

  isotp_exchange(const Reactor &r RELOCO_LIFETIMEBOUND, const isotp_options_for<Rules> &options) noexcept
      : rules_(options.rules), pump_(r, options.link, own_pointer()) {}
  isotp_exchange(const isotp_exchange &) = delete;
  isotp_exchange &operator=(const isotp_exchange &) = delete;
  /** @brief The handler does not run. */
  ~isotp_exchange() = default;

  /**
   * @brief Sends @p question on @p socket; @p handler gets the answer, in @p buffer, on the reactor. It is empty if the
   * rules say that there is none. Errors: `timed_out`, `message_too_large` if the question is or the other end has no
   * room for it, `capacity_exceeded` if @p buffer has none for the answer, `protocol_error`, and those of the socket.
   * Not while `busy()`. Ends with `operation_canceled` when @p cancel is emitted.
   */
  template <typename Handler>
  void start(const reloco::posix::can_socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<const std::byte> question RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<std::byte> buffer RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<span<const std::byte>>>,
                  "io: the handler must be callable noexcept with result<span<const std::byte>>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    question_ = question;
    buffer_ = buffer;
    size_ = 0;
    due_ = nullopt;
    handler_ = std::forward<Handler>(handler);
    pump_.launch(socket, cancel.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, unless it has its answer. Any thread. */
  void cancel() noexcept { pump_.cancel(); }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return pump_.busy(); }

private:
  using pump = detail::isotp_pump<Reactor, MaxMessage, isotp_exchange>;
  friend pump;

  [[nodiscard]] detail::pinned_self<isotp_exchange> own_pointer() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("an exchange does not move, and pump_, which holds this, dies with it") {
      return detail::pinned_self<isotp_exchange>(this);
    }
  }

  [[nodiscard]] static result<void> canceled() noexcept { return reloco::unexpected(error::operation_canceled); }
  void on_begin() noexcept {
    if (const auto r = pump_.link().send(question_); !r) {
      pump_.end(r);
    }
  }
  void on_stuck() noexcept { pump_.end(reloco::unexpected(error::timed_out)); }
  void on_time(instant now) noexcept {
    if (due_.has_value()) {
      if (now >= *due_) {
        pump_.end(reloco::unexpected(error::timed_out));
      }
      return;
    }
    const result<void> out = pump_.link().status();
    if (!out) {
      if (out.error() != error::busy) {
        pump_.end(out);
      }
    } else if (pump_.idle()) {
      if (const auto wait = rules_.wait_for(question_); wait.has_value()) {
        due_ = now + *wait;
      } else {
        pump_.end({});
      }
    }
  }
  void on_message(span<const std::byte> m, instant now) noexcept {
    if (!pump_.link().status()) {
      return; // from before
    }
    const isotp_verdict v = rules_.judge(question_, m);
    if (v.is == isotp_verdict::what::wait) {
      due_ = now + v.longer;
    } else if (v.is == isotp_verdict::what::answer) {
      if (m.size() > buffer_.size()) {
        pump_.end(reloco::unexpected(error::capacity_exceeded));
        return;
      }
      buffer_.first(m.size()).copy_from(m);
      size_ = m.size();
      pump_.end({});
    }
  }
  [[nodiscard]] optional<instant> due() const noexcept { return due_; }
  void deliver() noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    const span<const std::byte> out = buffer_.first(size_);
    const result<void> how = pump_.leave();
    handler(how ? result<span<const std::byte>>(out) : reloco::unexpected(how.error())); // may destroy this
  }

  Rules rules_;
  span<const std::byte> question_{};
  span<std::byte> buffer_{};
  std::size_t size_{0};
  optional<instant> due_{};
  handler_type handler_{};
  pump pump_; // destroyed first
};

/** @brief Answers questions, one after the other; see the file comment. */
template <typename Reactor, std::size_t MaxMessage = 4095> class RELOCO_POINTER isotp_server {
public:
  using value_type = void;
  using cancel_signal = typename Reactor::cancel_signal;
  using callback_type =
      inplace_function<std::size_t(span<const std::byte>, span<std::byte>), RELOCO_IO_HANDLER_CAPACITY>;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  isotp_server(const Reactor &r RELOCO_LIFETIMEBOUND, const isotp_options &options) noexcept
      : pump_(r, options, own_pointer()) {}
  isotp_server(const isotp_server &) = delete;
  isotp_server &operator=(const isotp_server &) = delete;
  /** @brief Neither function runs again. */
  ~isotp_server() = default;

  /**
   * @brief Calls @p on_question with each message that comes to @p socket and room for the answer, of which it gives
   * the size, until @p cancel is emitted or the socket fails; then @p handler with success or that error. Both run on
   * the reactor. What comes while an answer is on its way is not answered.
   */
  template <typename OnQuestion, typename Handler>
  void start(const reloco::posix::can_socket &socket RELOCO_LIFETIME_CAPTURE_BY_THIS,
             OnQuestion &&on_question RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    static_assert(
        std::is_nothrow_invocable_r_v<std::size_t, OnQuestion &, span<const std::byte>, span<std::byte>>,
        "io: the function for questions must be std::size_t(span<const std::byte>, span<std::byte>) noexcept");
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: the handler must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    on_question_ = std::forward<OnQuestion>(on_question);
    handler_ = std::forward<Handler>(handler);
    pump_.launch(socket, cancel.as_ptr());
  }
  /** @brief Ends it, with success. Any thread. */
  void cancel() noexcept { pump_.cancel(); }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return pump_.busy(); }

private:
  using pump = detail::isotp_pump<Reactor, MaxMessage, isotp_server>;
  friend pump;

  [[nodiscard]] detail::pinned_self<isotp_server> own_pointer() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("a server does not move, and pump_, which holds this, dies with it") {
      return detail::pinned_self<isotp_server>(this);
    }
  }

  [[nodiscard]] static result<void> canceled() noexcept { return {}; }
  void on_begin() noexcept {}
  void on_stuck() noexcept {} // the client asks again
  void on_time(instant now) noexcept { (void)now; }
  void on_message(span<const std::byte> m, instant now) noexcept {
    (void)now;
    if (const auto out = pump_.link().status(); !out && out.error() == error::busy) {
      return;
    }
    const std::size_t size = on_question_(m, out_.as_span());
    if (size != 0 && size <= out_.size()) {
      (void)pump_.link().send(out_.as_span().first(size)); // it is not busy, and there is room
    }
  }
  [[nodiscard]] optional<instant> due() const noexcept { return nullopt; }
  void deliver() noexcept {
    on_question_ = callback_type{};
    handler_type handler = std::exchange(handler_, handler_type{});
    const result<void> how = pump_.leave();
    handler(how); // may destroy this
  }

  array<std::byte, MaxMessage> out_{};
  callback_type on_question_{};
  handler_type handler_{};
  pump pump_; // destroyed first
};

} // namespace reloco::io

namespace reloco {
template <typename Platform, std::size_t MaxMessage, typename Owner>
struct RELOCO_UNSAFE("a part of its owner, which goes where that does; everything that changes is used on its strand")
    is_send<io::detail::isotp_pump<io::basic_reactor<Platform, io::multi_threaded>, MaxMessage, Owner>>
    : std::true_type {};
template <typename Platform, std::size_t MaxMessage, typename Owner>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::detail::isotp_pump<io::basic_reactor<Platform, io::multi_threaded>, MaxMessage, Owner>>
    : std::true_type {};
template <typename Platform, std::size_t MaxMessage, typename Rules>
struct RELOCO_UNSAFE("under a multi-threaded reactor the callbacks run one at a time, on the pump's strand, which "
                     "begun_ and done_ order with its owner; the handler is Send (start requires it), and the reactor "
                     "and the socket are Sync and outlive it")
    is_send<io::isotp_exchange<io::basic_reactor<Platform, io::multi_threaded>, MaxMessage, Rules>> : is_send<Rules> {};
template <typename Platform, std::size_t MaxMessage, typename Rules>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::isotp_exchange<io::basic_reactor<Platform, io::multi_threaded>, MaxMessage, Rules>> : std::true_type {};
template <typename Platform, std::size_t MaxMessage>
struct RELOCO_UNSAFE("as for isotp_exchange")
    is_send<io::isotp_server<io::basic_reactor<Platform, io::multi_threaded>, MaxMessage>> : std::true_type {};
template <typename Platform, std::size_t MaxMessage>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::isotp_server<io::basic_reactor<Platform, io::multi_threaded>, MaxMessage>> : std::true_type {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief `co_await`: the next frame, as `async_receive_can`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::receive_can_op>
async_receive_can(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::can_socket &s RELOCO_LIFETIMEBOUND,
                  optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::receive_can_op(s), cancel.as_ptr()};
}
/** @brief `co_await`: sends @p frame, as the other `async_send_can`. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::send_can_op>
async_send_can(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::posix::can_socket &s RELOCO_LIFETIMEBOUND,
               const can_frame &frame,
               optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::send_can_op(s, frame), cancel.as_ptr()};
}

namespace detail {
template <typename Reactor, std::size_t MaxMessage, typename Rules> struct RELOCO_POINTER start_isotp {
  const reloco::posix::can_socket &socket;
  span<const std::byte> question;
  span<std::byte> buffer;
  template <typename Handler>
  void operator()(isotp_exchange<Reactor, MaxMessage, Rules> &op, Handler handler,
                  value_ptr<const typename Reactor::cancel_signal> cancel) noexcept {
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null, and is the signal of isotp_ask, which outlives the operation") {
        op.start(socket, question, buffer, handler, *cancel);
      }
    } else {
      op.start(socket, question, buffer, handler);
    }
  }
};
} // namespace detail

/** @brief `co_await`: sends @p question and yields the answer, in @p buffer (see `isotp_exchange::start`). The frame of
 * the coroutine holds twice @p MaxMessage bytes for it. */
template <std::size_t MaxMessage = 4095, typename Reactor, typename Rules>
detail::operation_awaiter<Reactor, isotp_exchange<Reactor, MaxMessage, Rules>,
                          detail::start_isotp<Reactor, MaxMessage, Rules>>
isotp_ask(const Reactor &r RELOCO_LIFETIMEBOUND, const isotp_options_for<Rules> &options,
          const reloco::posix::can_socket &socket RELOCO_LIFETIMEBOUND,
          span<const std::byte> question RELOCO_LIFETIMEBOUND, span<std::byte> buffer RELOCO_LIFETIMEBOUND,
          optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, options, {socket, question, buffer}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#else
#define RELOCO_IO_HAS_CAN 0
#endif
