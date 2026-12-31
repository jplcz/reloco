// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file mqtt.hpp
 * @brief An MQTT 3.1.1 client (`reloco/mqtt.hpp`) on a reactor, over any stream (`stream.hpp`): TCP, or TLS.
 *
 * @code
 * io::mqtt_client<reactor> client;                                  // what is to be said, from anywhere
 *
 * mqtt::connect_options options;
 * options.client_id = "greenhouse-3";
 * const auto on_event = [&client](const mqtt::event &e) noexcept {
 *   if (e.kind == mqtt::event_kind::connected) (void)client.subscribe("greenhouse/3/set/#");
 *   if (e.kind == mqtt::event_kind::message) apply(e.topic, e.data);        // both only valid here
 * };
 * auto tcp = co_await io::connect_host(r, *names, std::move(host), 1883);
 * const io::tcp_transport<reactor> server(std::move(*tcp));          // or a tls_stream
 * auto end = co_await io::run_mqtt(r, client, server, options, on_event);  // as long as the connection lasts
 *
 * (void)client.publish("greenhouse/3/temperature", "21.5");         // meanwhile, for example from a timer
 * @endcode
 *
 * In C++17 `mqtt_run` does what `run_mqtt` does, with a handler.
 *
 * - `publish`, `subscribe` and the others put a packet in the client's buffer, which the connection sends as fast as it
 *   can; they do not wait. `capacity_exceeded` means that the buffer is full, or that too many messages wait for the
 *   server's word: try again after the next event `published`, or later.
 * - The client answers the server itself, after the callback has seen the event, and sends a ping when there was
 * silence for half of `keep_alive`. If nothing comes back in the same time again, the run ends with `timed_out`.
 * - The run ends with success after `disconnect`, and otherwise with an error. Then connect again, with a growing
 * pause, and run the same client, which knows what was left unfinished: `publish_again`, see `reloco/mqtt.hpp`.
 * - `InFlight` and `Incoming` limit how many messages are unfinished: see `mqtt::session`.
 * - The stream stays the caller's, to be closed after the run.
 */

#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../mqtt.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "async_channel.hpp"
#include "buffered.hpp"
#include "detail/operation_awaiter.hpp"
#include "stream.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

struct mqtt_client_options {
  std::size_t send_buffer{4096};                     ///< Holds the longest packet that we send.
  std::size_t receive_buffer{4096};                  ///< Holds the longest packet that comes.
  duration connect_timeout{duration::from_secs(10)}; ///< Until the server lets us in.
};

/** @brief The program's side of an MQTT connection, which lasts from one to the next. Any thread may use it, if the
 * reactor is multi-threaded; otherwise the reactor's. It must outlive the runs. */
template <typename Reactor, std::size_t InFlight = 16, std::size_t Incoming = 64> class RELOCO_OWNER mqtt_client {
public:
  using reactor_type = Reactor;

  explicit mqtt_client(const mqtt_client_options &options = {},
                       allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : options_(options), alloc_(alloc), state_(alloc) {}
  mqtt_client(const mqtt_client &) = delete;
  mqtt_client &operator=(const mqtt_client &) = delete;
  ~mqtt_client() = default;

  /** @brief Sends a message; its number, which the event `published` will have, or 0 for `at_most_once`. */
  [[nodiscard]] result<std::uint16_t> publish(string_view topic, span<const std::byte> data,
                                              const mqtt::publish_options &o = {}) const noexcept {
    return say([&](session &s, span<std::byte> out) noexcept { return s.publish(out, topic, data, o); });
  }
  [[nodiscard]] result<std::uint16_t> publish(string_view topic, string_view text,
                                              const mqtt::publish_options &o = {}) const noexcept {
    return publish(topic, text.as_bytes(), o);
  }
  /** @brief On a new connection, sends the message @p id again if the server did not acknowledge it; `not_found` if it
   * did. */
  [[nodiscard]] result<void> publish_again(std::uint16_t id, string_view topic, span<const std::byte> data,
                                           const mqtt::publish_options &o) const noexcept {
    const auto r = say([&](session &s, span<std::byte> out) noexcept -> result<mqtt::sent> {
      const auto n = s.publish_again(out, id, topic, data, o);
      return n ? result<mqtt::sent>(mqtt::sent{*n, id}) : reloco::unexpected(n.error());
    });
    return r ? result<void>() : reloco::unexpected(r.error());
  }
  /** @brief Whether the message @p id still has to be kept. */
  [[nodiscard]] bool unacknowledged(std::uint16_t id) const noexcept {
    const guard g(lock_);
    return state_.said.unacknowledged(id);
  }
  /** @brief Asks for messages; the event `subscribed` with the same number tells what came of it. */
  [[nodiscard]] result<std::uint16_t> subscribe(string_view filter,
                                                mqtt::quality qos = mqtt::quality::at_most_once) const noexcept {
    return say([&](session &s, span<std::byte> out) noexcept { return s.subscribe(out, filter, qos); });
  }
  [[nodiscard]] result<std::uint16_t> unsubscribe(string_view filter) const noexcept {
    return say([&](session &s, span<std::byte> out) noexcept { return s.unsubscribe(out, filter); });
  }
  /** @brief Says goodbye once everything else is sent, which ends the run. */
  void disconnect() const noexcept {
    const guard g(lock_);
    state_.leaving = true;
    wake();
  }
  /** @brief Between the event `connected` and the end of the run. */
  [[nodiscard]] bool connected() const noexcept {
    const guard g(lock_);
    return state_.said.connected();
  }

private:
  template <typename, std::size_t, std::size_t> friend class mqtt_run;
  using session = mqtt::session<InFlight, Incoming>;
  using guard = detail::lock_holder<detail::channel_mutex<Reactor>>;

  struct shared_state {
    explicit shared_state(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : queue(alloc) {}
    session said{};
    vector<std::byte> queue; // packets to be sent, in its first `queued` bytes
    std::size_t queued{0};
    bool leaving{false};                                 // disconnect() was called
    value_ptr<const typename Reactor::completion> run{}; // to be told of new packets
  };

  void wake() const noexcept { // under lock_
    if (state_.run) {
      RELOCO_UNSAFE("a run takes its completion out, under the lock, before that dies") { (void)state_.run->post(); }
    }
  }
  /** @brief Adds the packet that @p write makes to the queue. */
  template <typename Write> [[nodiscard]] result<std::uint16_t> say(const Write &write) const noexcept {
    const guard g(lock_);
    if (state_.leaving) {
      return reloco::unexpected(error::not_connected);
    }
    const result<mqtt::sent> r = write(state_.said, span<std::byte>(state_.queue).subspan(state_.queued));
    if (!r) {
      return reloco::unexpected(r.error());
    }
    state_.queued += r->size;
    wake();
    return r->id;
  }

  mqtt_client_options options_;
  allocator_ref alloc_; // also of the buffers of its runs, which the queue is swapped with
  RELOCO_UNSAFE("a lock: its own operations synchronize")
  mutable detail::channel_mutex<Reactor> lock_{};
  RELOCO_UNSAFE("only used under lock_")
  mutable shared_state state_;
};

/** @brief Runs an `mqtt_client` on a stream, one connection at a time; see the file comment. */
template <typename Stream, std::size_t InFlight = 16, std::size_t Incoming = 64> class mqtt_run {
public:
  using reactor_type = typename Stream::reactor_type;
  using client_type = mqtt_client<reactor_type, InFlight, Incoming>;
  using cancel_signal = typename reactor_type::cancel_signal;
  using value_type = void;
  using event_handler = inplace_function<void(const mqtt::event &), RELOCO_IO_HANDLER_CAPACITY>;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  mqtt_run(const reactor_type &r RELOCO_LIFETIMEBOUND, const client_type &client RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), client_(std::addressof(client)), out_(client.alloc_), strand_(r), stop_(r),
        read_(r, strand_), write_(r, strand_), step_(r, strand_), done_(r) {
    // The handlers reach this run through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a run does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<mqtt_run> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept { self->tick(); });
      step_.on_run([self]() noexcept { self->step(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  mqtt_run(const mqtt_run &) = delete;
  mqtt_run &operator=(const mqtt_run &) = delete;
  /** @brief Neither handler runs again; the stream is left as it is. */
  ~mqtt_run() { leave_client(); }

  /**
   * @brief Greets the server at the other end of @p s with @p options, and keeps the connection until it ends.
   * @p on_event is called with each `const mqtt::event &`, in order, and @p handler with the `result<void>` at the end,
   * both on the reactor. What @p options refers to is not needed after this returns. One run at a time per client
   * (`busy`), and not while this one is `busy()`. Ends with `operation_canceled` when @p cancel is emitted.
   */
  template <typename OnEvent, typename Handler>
  void start(const Stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS, const mqtt::connect_options &options,
             OnEvent &&on_event RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(s, options, std::forward<OnEvent>(on_event), std::forward<Handler>(handler), cancel.as_ptr());
  }
  /** @brief Ends it with `operation_canceled`, without a word to the server. Any thread. */
  void cancel() noexcept {
    if (busy()) {
      cancel_requested_.store(true, std::memory_order_release);
      (void)step_.post();
    }
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using self_pointer = detail::pinned_self<mqtt_run>;
  using guard = typename client_type::guard;

  [[nodiscard]] const client_type &client() const noexcept {
    RELOCO_UNSAFE("the constructor's client, which outlives this") { return *client_; }
  }

  template <typename OnEvent, typename Handler>
  void begin(const Stream &s, const mqtt::connect_options &options, OnEvent &&on_event, Handler &&handler,
             value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<OnEvent &, const mqtt::event &>,
                  "io: the callback must be callable noexcept with const mqtt::event &");
    static_assert(std::is_nothrow_invocable_v<Handler &, result<void>>,
                  "io: the handler must be callable noexcept with result<void>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    stream_ = std::addressof(s);
    on_event_ = std::forward<OnEvent>(on_event);
    handler_ = std::forward<Handler>(handler);
    // A ping after half of the time, and the end after the other half.
    pause_ = duration::from_millis(std::uint64_t{options.keep_alive} * 500U);
    cancel_requested_.store(false, std::memory_order_relaxed);
    stop_.reset();
    busy_.store(true, std::memory_order_release);
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal start() captured, which outlives this; the "
                    "slot disconnects when it ends or dies") {
        slot_.connect(*cancel);
      }
    }
    outcome_ = enter_client(options);
    begun_.store(true, std::memory_order_release); // hands the fields above to the strand
    (void)step_.post();
  }
  /** @brief Makes the buffers and the first packet. */
  [[nodiscard]] result<void> enter_client(const mqtt::connect_options &options) noexcept {
    const client_type &c = client();
    if (!in_.has_value()) {
      auto in = read_buffer::try_create(c.options_.receive_buffer, c.alloc_);
      if (!in) {
        return reloco::unexpected(in.error());
      }
      in_.emplace(std::move(*in));
    }
    in_->consume(in_->buffered().size());
    RELOCO_RETURN_IF_ERROR(out_.try_resize(c.options_.send_buffer));
    const guard g(c.lock_);
    if (c.state_.run) {
      return reloco::unexpected(error::busy);
    }
    RELOCO_RETURN_IF_ERROR(c.state_.queue.try_resize(c.options_.send_buffer));
    mqtt::connect_options ours = options;
    if (ours.max_packet == 0) {
      ours.max_packet = static_cast<std::uint32_t>(std::min<std::size_t>(c.options_.receive_buffer, 268'435'460U));
    }
    const auto n = c.state_.said.connect(span<std::byte>(c.state_.queue), ours);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    c.state_.queued = *n;
    c.state_.leaving = false;
    c.state_.run = std::addressof(step_);
    return {};
  }
  void leave_client() noexcept {
    const client_type &c = client();
    const guard g(c.lock_);
    if (c.state_.run.get() == std::addressof(step_)) {
      c.state_.run = nullptr;
      c.state_.said.lost();
      c.state_.queued = 0;
    }
  }

  // Everything from here to deliver() runs on the strand, one at a time.

  void step() noexcept {
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      reading_ = false;
      sending_ = 0;
      answer_ = nullopt;
      heard_ = true;
      goodbye_ = false;
      if (!outcome_) {
        ending_ = true;
      } else {
        ending_ = false;
        RELOCO_UNSAFE("the constructor's reactor, which outlives this") {
          timer_.start_after(*reactor_, client().options_.connect_timeout);
        }
      }
    }
    if (!active_) {
      return;
    }
    if (cancel_requested_.load(std::memory_order_acquire)) {
      end(reloco::unexpected(error::operation_canceled));
    }
    go_on();
  }

  /** @brief After anything has happened: reads and writes what there is to read and write. */
  void go_on() noexcept {
    if (!ending_ && !reading_ && !goodbye_) {
      take_packets();
    }
    if (!ending_ && sending_ == 0) {
      send_packets();
    }
    if (ending_ && !reading_ && sending_ == 0) {
      active_ = false;
      (void)timer_.cancel();
      (void)done_.post(); // nothing of *this after this line
    }
  }
  /** @brief The first reason counts. The operations that run end soon. */
  void end(result<void> why) noexcept {
    if (!ending_) {
      ending_ = true;
      outcome_ = std::move(why);
      (void)stop_.emit();
    }
  }

  /** @brief Deals with the packets that are in the buffer, and then reads on. */
  void take_packets() noexcept {
    const client_type &c = client();
    for (;;) {
      if (answer_.has_value() && !answer()) {
        return; // send_packets() will make room
      }
      result<mqtt::received> got{};
      {
        const guard g(c.lock_);
        got = c.state_.said.receive(in_->buffered());
      }
      if (!got) {
        end(reloco::unexpected(got.error()));
        return;
      }
      if (got->consumed == 0) {
        read_more();
        return;
      }
      const std::size_t consumed = got->consumed;
      if (got->event.has_value()) {
        const mqtt::event &e = *got->event;
        const bool begun = e.kind == mqtt::event_kind::connected;
        on_event_(e);
        remember(e, answer_.emplace());
        if (begun) {
          if (e.keep_alive.has_value()) { // the server's word counts (MQTT 5)
            pause_ = duration::from_millis(std::uint64_t{*e.keep_alive} * 500U);
          }
          restart_timer();
        }
      }
      in_->consume(consumed);
      if (cancel_requested_.load(std::memory_order_acquire)) {
        end(reloco::unexpected(error::operation_canceled));
        return;
      }
    }
  }
  /** @brief Keeps in @p out, a new event, what an answer needs of @p e, which refers to the buffer. */
  static void remember(const mqtt::event &e, mqtt::event &out) noexcept {
    out.kind = e.kind;
    out.qos = e.qos;
    out.id = e.id;
    out.refused = e.refused;
  }
  /** @brief Whether the answer to the last event is in the queue. */
  [[nodiscard]] bool answer() noexcept {
    const client_type &c = client();
    const guard g(c.lock_);
    const auto n = c.state_.said.answer(span<std::byte>(c.state_.queue).subspan(c.state_.queued), *answer_);
    if (!n) {
      return false;
    }
    c.state_.queued += *n;
    answer_ = nullopt;
    return true;
  }
  void read_more() noexcept {
    const span<std::byte> room = detail::fd::buffer_access::space(*in_);
    if (room.empty()) {
      end(reloco::unexpected(error::message_too_large));
      return;
    }
    reading_ = true;
    RELOCO_UNSAFE("as in the constructor; the stream is the one of start(), which outlives the run") {
      const self_pointer self(this);
      stream_->start_read(read_, room, [self](result<std::size_t> n) noexcept { self->has_read(n); }, stop_);
    }
  }
  void has_read(const result<std::size_t> &n) noexcept {
    reading_ = false;
    if (goodbye_) {
      go_on();
      return;
    }
    if (!n) {
      end(reloco::unexpected(n.error()));
    } else if (*n == 0) {
      end(reloco::unexpected(error::connection_reset));
    } else {
      heard_ = true;
      detail::fd::buffer_access::added(*in_, *n);
    }
    go_on();
  }

  void send_packets() noexcept {
    const client_type &c = client();
    bool left = false;
    {
      const guard g(c.lock_);
      if (c.state_.queued == 0 && c.state_.leaving && !goodbye_ && c.state_.said.connected()) {
        const auto n = c.state_.said.disconnect(span<std::byte>(c.state_.queue));
        c.state_.queued = n ? *n : 0;
        goodbye_ = true;
      }
      left = c.state_.queued == 0 && c.state_.leaving; // all is said, or we were never let in
      if (c.state_.queued != 0) {
        std::swap(c.state_.queue, out_);
        sending_ = std::exchange(c.state_.queued, 0);
        sent_ = 0;
      }
    }
    if (left) {
      end({});
    }
    if (sending_ == 0) {
      return;
    }
    if (answer_.has_value() && !reading_) {
      (void)step_.post(); // there is room for it now
    }
    send_rest();
  }
  void send_rest() noexcept {
    RELOCO_UNSAFE(
        "as in the constructor; the stream is the one of start(), which outlives the run, and out_ stays as it "
        "is while sending_ is not 0") {
      const self_pointer self(this);
      stream_->start_write(
          write_, span<const std::byte>(out_).subspan(sent_, sending_),
          [self](result<std::size_t> n) noexcept { self->has_sent(n); }, stop_);
    }
  }
  void has_sent(const result<std::size_t> &n) noexcept {
    if (!n) {
      sending_ = 0;
      end(reloco::unexpected(n.error()));
    } else {
      sent_ += *n;
      sending_ -= *n;
      if (ending_) {
        sending_ = 0;
      } else if (sending_ != 0) {
        send_rest();
        return;
      }
    }
    go_on();
  }

  void restart_timer() noexcept {
    (void)timer_.cancel();
    if (!pause_.is_zero()) {
      RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_after(*reactor_, pause_); }
    }
  }
  void tick() noexcept {
    if (!active_ || ending_) {
      return;
    }
    const client_type &c = client();
    bool pinged = false;
    {
      const guard g(c.lock_);
      if (c.state_.said.connected()) {
        const auto n = c.state_.said.ping(span<std::byte>(c.state_.queue).subspan(c.state_.queued));
        c.state_.queued += n ? *n : 0;
        pinged = true; // or the queue is full, which is no silence either
      }
    }
    if (!pinged || !heard_) { // neither let in nor answered
      end(reloco::unexpected(error::timed_out));
    } else {
      heard_ = false;
      restart_timer();
    }
    go_on();
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    leave_client();
    result<void> outcome = std::exchange(outcome_, result<void>());
    on_event_ = event_handler{};
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(std::move(outcome));
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const client_type> client_;
  value_ptr<const Stream> stream_{};
  event_handler on_event_{};
  handler_type handler_{};
  result<void> outcome_{};
  duration pause_{};
  optional<read_buffer> in_{};
  vector<std::byte> out_;
  std::size_t sent_{0};
  std::size_t sending_{0};         // what is left of out_; 0: no write runs
  optional<mqtt::event> answer_{}; // the event that the server has not been answered yet, without its views
  bool active_{false};
  bool reading_{false};
  bool ending_{false};
  bool goodbye_{false}; // disconnect() is said: what still comes does not matter
  bool heard_{false};   // since the last ping
  std::atomic<bool> begun_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  typename reactor_type::strand strand_; // destroyed after everything that runs on it
  cancel_signal stop_;                   // ends the two operations
  typename Stream::read_operation read_;
  typename Stream::write_operation write_;
  typename reactor_type::timer timer_{};
  typename reactor_type::completion step_;
  typename reactor_type::completion done_;
  typename reactor_type::cancel_slot slot_{};
  typename reactor_type::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io

namespace reloco {
template <typename Platform, std::size_t InFlight, std::size_t Incoming>
struct RELOCO_UNSAFE("everything that changes is used under lock_; the completion of a run is only posted")
    is_send<io::mqtt_client<io::basic_reactor<Platform, io::multi_threaded>, InFlight, Incoming>> : std::true_type {};
template <typename Platform, std::size_t InFlight, std::size_t Incoming>
struct RELOCO_UNSAFE("everything that changes is used under lock_; the completion of a run is only posted")
    is_sync<io::mqtt_client<io::basic_reactor<Platform, io::multi_threaded>, InFlight, Incoming>> : std::true_type {};
template <typename Stream, std::size_t InFlight, std::size_t Incoming>
struct RELOCO_UNSAFE(
    "the callbacks run one at a time, on the run's strand, which begun_ and done_ order with its owner; "
    "both handlers are Send (start requires it); the reactor and the client are Sync and outlive it")
    is_send<io::mqtt_run<Stream, InFlight, Incoming>>
    : std::conjunction<is_sync<Stream>, is_sync<typename Stream::reactor_type>> {};
template <typename Stream, std::size_t InFlight, std::size_t Incoming>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::mqtt_run<Stream, InFlight, Incoming>> : is_send<io::mqtt_run<Stream, InFlight, Incoming>> {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
template <typename Stream, typename OnEvent> struct RELOCO_POINTER start_mqtt {
  const Stream &stream;
  const mqtt::connect_options &options;
  OnEvent on_event;
  template <typename Operation, typename Handler>
  void operator()(Operation &op, Handler handler,
                  value_ptr<const typename Stream::reactor_type::cancel_signal> cancel) noexcept {
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null, and is the signal of run_mqtt, which outlives the operation") {
        op.start(stream, options, std::move(on_event), handler, *cancel);
      }
    } else {
      op.start(stream, options, std::move(on_event), handler);
    }
  }
};
} // namespace detail

/** @brief `co_await`: runs @p client on the stream @p s until the connection ends, and yields a `result<void>` (see
 * `mqtt_run`). @p on_event gets each `const mqtt::event &`. Ends with `operation_canceled` when @p cancel is emitted.
 */
template <typename Stream, std::size_t InFlight, std::size_t Incoming, typename OnEvent>
detail::operation_awaiter<typename Stream::reactor_type, mqtt_run<Stream, InFlight, Incoming>,
                          detail::start_mqtt<Stream, OnEvent>>
run_mqtt(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND,
    const mqtt_client<typename Stream::reactor_type, InFlight, Incoming> &client RELOCO_LIFETIMEBOUND,
    const Stream &s RELOCO_LIFETIMEBOUND, const mqtt::connect_options &options RELOCO_LIFETIMEBOUND,
    OnEvent on_event RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, client, {s, options, std::move(on_event)}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
