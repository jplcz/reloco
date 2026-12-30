// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file tls.hpp
 * @brief An encrypted stream over another one: `tls_stream`, with a TLS library that you choose by including its
 * header.
 *
 * | Header              | Library                                             |
 * |---------------------|-----------------------------------------------------|
 * | `tls_openssl.hpp`   | OpenSSL 1.1.1 or later, wolfSSL: `openssl_tls`      |
 * | `tls_mbedtls.hpp`   | Mbed TLS 3.6 or later: `mbedtls_tls`                |
 * | `tls_botan.hpp`     | Botan 3, in C++20: `botan_tls`                      |
 * | `tls_schannel.hpp`  | Windows itself: `schannel_tls`                      |
 *
 * reloco includes none by itself; link the library yourself. `https.hpp` has HTTPS servers and clients.
 *
 * @code
 * auto tls = io::openssl_tls::client();                                  // trusts what the system trusts
 * auto session = tls->client_session("example.org");                     // the name its certificate must have
 * auto s = io::tls_stream<transport, io::openssl_session>::try_create(r, std::move(socket), std::move(*session));
 * auto done = co_await io::async_handshake(r, *s, stop);                 // security_violation: not trusted
 * auto sent = co_await io::async_write(r, *s, request);                  // from here on, a stream like any other
 * @endcode
 *
 * - The handshake also happens by itself with the first read or write.
 * - A write is done when its bytes are encrypted and on their way, as with a socket. What is still there when the
 *   stream is destroyed is lost: end with `async_finish`, which waits until everything went out.
 * - A connection that ends without TLS's own goodbye reads as `connection_reset`, not as the end: somebody may have cut
 *   it.
 * - `protocol_error` is any other failure of TLS; `failure()` has the library's words for it.
 *
 * Another library takes a session class of your own, which works in memory only:
 *
 * @code
 * class session {                                             // nothrow movable until attach()
 *   static constexpr bool thread_safe;                        // sessions may be used on several threads, each on one
 *   void attach(io::tls_wire &wire) noexcept;                 // once, before the rest; both stay where they are
 *   result<void> handshake() noexcept;                        // these four: `try_again` if the wire has nothing to
 *   result<std::size_t> read(span<std::byte> out) noexcept;   //   take or no room, and to be called again then.
 *   result<std::size_t> write(span<const std::byte> data) noexcept;   // read: 0 after the peer's goodbye
 *   result<void> close() noexcept;                            // says goodbye
 *   string_view version() const noexcept;                     // "TLSv1.3"
 *   string_view application_protocol() const noexcept;        // agreed with ALPN, or empty
 *   string_view failure() const noexcept;                     // why something failed, for a log
 * };
 * @endcode
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../unique_ptr.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "async_channel.hpp"
#include "stream.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
template <typename Transport, typename Session> class tls_core;

/** @brief Bytes that are put in at one end and taken out at the other, in one piece of memory. */
class RELOCO_OWNER tls_bytes {
public:
  [[nodiscard]] result<void> open(std::size_t capacity, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    auto bytes = vector<std::byte>::try_allocate_sized(alloc, capacity);
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    bytes_ = std::move(*bytes);
    return {};
  }
  [[nodiscard]] span<const std::byte> held() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_).subspan(begin_, end_ - begin_);
  }
  [[nodiscard]] span<std::byte> room() noexcept RELOCO_LIFETIMEBOUND { return span<std::byte>(bytes_).subspan(end_); }
  void put(std::size_t n) noexcept { end_ += n; }
  void take(std::size_t n) noexcept { begin_ += n; }
  /** @brief Moves what is held to the front. Not while somebody else reads or writes the memory. */
  void compact() noexcept {
    const span<std::byte> all(bytes_);
    std::copy(all.begin() + static_cast<std::ptrdiff_t>(begin_), all.begin() + static_cast<std::ptrdiff_t>(end_),
              all.begin());
    end_ -= begin_;
    begin_ = 0;
  }

private:
  vector<std::byte> bytes_{};
  std::size_t begin_{0};
  std::size_t end_{0};
};
} // namespace detail

/** @brief The encrypted bytes of a `tls_stream` on their way in and out, for its session. */
class RELOCO_OWNER tls_wire {
public:
  /** @brief Takes at most `out.size()` bytes that have come; 0 if there are none now. */
  [[nodiscard]] std::size_t take(span<std::byte> out) noexcept {
    const span<const std::byte> held = in_.held();
    const std::size_t n = std::min(held.size(), out.size());
    std::copy_n(held.begin(), n, out.begin());
    in_.take(n);
    starved_ = starved_ || n == 0;
    return n;
  }
  /** @brief Nothing is left to take, and nothing more will come. */
  [[nodiscard]] bool ended() const noexcept { return ended_ && in_.held().empty(); }
  /** @brief Sends as much of @p data as there is room for; 0 if there is none now. */
  [[nodiscard]] std::size_t put(span<const std::byte> data) noexcept {
    const span<std::byte> room = out_.room();
    const std::size_t n = std::min(room.size(), data.size());
    std::copy_n(data.begin(), n, room.begin());
    out_.put(n);
    return n;
  }

private:
  template <typename, typename> friend class detail::tls_core;
  detail::tls_bytes in_{};
  detail::tls_bytes out_{};
  bool ended_{false};
  bool starved_{false}; // take() had nothing since this was last cleared
};

/** @brief A short text of a TLS library, by value. */
class tls_text {
public:
  tls_text() noexcept = default;
  explicit tls_text(string_view text) noexcept : size_(std::min(text.size(), text_.size())) {
    text_.as_span().first(size_).copy_from(span<const char>(text).first(size_));
  }
  [[nodiscard]] string_view view() const & noexcept RELOCO_LIFETIMEBOUND {
    return string_view(span<const char>(text_.as_span()).first(size_));
  }
  string_view view() const && = delete;

private:
  array<char, 120> text_{};
  std::size_t size_{0};
};

/** @brief The buffers of a `tls_stream`, one each way. A record of TLS has up to 16 KiB, and the library puts it
 * together itself, so less than that works too, with more steps. At least 2 KiB. */
struct tls_stream_options {
  std::size_t buffer{std::size_t{17} * 1024};
};

namespace detail {

/**
 * @brief What a `tls_stream` points to. The session and the wire are used under lock_, by whoever reads, writes or
 * finishes; the transport only on the strand, by pump() and what it started. A read or write that cannot go on joins a
 * queue and is woken when bytes have come in or gone out.
 */
template <typename Transport, typename Session> class RELOCO_OWNER tls_core {
public:
  using reactor_type = typename Transport::reactor_type;
  static_assert(Session::thread_safe || !handlers_cross_threads<reactor_type>,
                "io: this TLS library was built without thread support, which a multi-threaded reactor needs");

  tls_core(const reactor_type &r RELOCO_LIFETIMEBOUND, Transport transport, Session session) noexcept
      : transport_(std::move(transport)), session_(std::move(session)), stop_read_(r), strand_(r), pump_(r, strand_),
        read_(r, strand_), write_(r, strand_), finish_(r, strand_) {
    RELOCO_UNSAFE("a core does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const pinned_self<const tls_core> self(this);
      pump_.on_run([self]() noexcept { self->pump(); });
    }
  }
  tls_core(const tls_core &) = delete;
  tls_core &operator=(const tls_core &) = delete;
  ~tls_core() = default;

  [[nodiscard]] result<void> open(std::size_t buffer, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    if (buffer < 2048) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_RETURN_IF_ERROR(wire_.in_.open(buffer, alloc));
    RELOCO_RETURN_IF_ERROR(wire_.out_.open(buffer, alloc));
    session_.attach(wire_);
    return {};
  }

  [[nodiscard]] const Transport &transport() const noexcept RELOCO_LIFETIMEBOUND { return transport_; }
  /** @brief Calls @p get with the session, for its texts. */
  template <typename Get> [[nodiscard]] tls_text text(Get get) const noexcept {
    const guard g(lock_);
    return tls_text(get(std::as_const(session_)));
  }

  /** @brief The queue a step waits in. */
  enum class place : unsigned char { none, input, output };

  /** @brief What a step does each time it is woken: tries, and waits in a queue if it has to. */
  template <typename Try>
  [[nodiscard]] auto attempt(channel_waiter *self, place &where, Try &&attempt_once) const noexcept
      -> optional<decltype(attempt_once())> {
    const guard g(lock_);
    wire_.starved_ = false;
    auto r = attempt_once();
    const bool failed = !r && r.error() != error::try_again;
    // Before it ends with a failure of TLS, the alert that tells the other side about it goes out.
    const bool flushing = failed && failure_.has_value() && !wire_.out_.held().empty() && !write_error_.has_value();
    const bool waits = flushing || (!r && !failed);
    if (self != nullptr) {
      RELOCO_UNSAFE("a channel_operation gives itself, or null, and leaves before it dies") {
        const place next = !waits ? place::none : wire_.starved_ && !flushing ? place::input : place::output;
        if (next != where) {
          take_out(*self, where);
          where = next;
        }
        if (next != place::none) {
          (next == place::input ? input_ : output_).join(*self); // unless it is there
        }
      }
    }
    if ((waits && self != nullptr) || (!writing_ && !wire_.out_.held().empty())) {
      (void)pump_.post();
    }
    if (waits) {
      return nullopt;
    }
    return optional<decltype(attempt_once())>(std::move(r));
  }
  void leave(channel_waiter &self, place &where) const noexcept {
    const guard g(lock_);
    take_out(self, where);
    if (reading_ && input_.may_go(nullptr)) {
      (void)pump_.post(); // nobody wants what is being read
    }
  }

  // What the steps try, with the lock held.

  [[nodiscard]] result<void> handshake() const noexcept {
    if (ready_) {
      return {};
    }
    RELOCO_RETURN_IF_ERROR(usable());
    const result<void> r = settle(session_.handshake());
    ready_ = r.has_value();
    return r;
  }
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) const noexcept {
    RELOCO_RETURN_IF_ERROR(handshake());
    RELOCO_RETURN_IF_ERROR(usable());
    if (goodbye_ || out.empty()) { // a library may tell of the goodbye only once
      return std::size_t{0};
    }
    auto n = settle(session_.read(out));
    goodbye_ = n && *n == 0;
    return n;
  }
  [[nodiscard]] result<std::size_t> write(span<const std::byte> data) const noexcept {
    RELOCO_RETURN_IF_ERROR(handshake());
    if (closing_) {
      return reloco::unexpected(error::broken_pipe);
    }
    if (write_error_.has_value()) {
      return reloco::unexpected(*write_error_);
    }
    RELOCO_RETURN_IF_ERROR(usable());
    // Only what is sure to fit once encrypted, so that the library never keeps a part of it: a cancelled write has then
    // sent nothing.
    make_room();
    const std::size_t room = wire_.out_.room().size();
    const std::size_t n = std::min(data.size(), room > overhead ? room - overhead : 0);
    if (n < std::min(data.size(), least_record)) {
      return reloco::unexpected(error::try_again);
    }
    return settle(session_.write(data.first(n)));
  }
  [[nodiscard]] result<void> finish() const noexcept {
    if (ready_ && !closing_ && !failure_.has_value()) {
      make_room();
      const result<void> r = session_.close();
      if (!r && r.error() == error::try_again) {
        return r;
      }
    }
    closing_ = true;
    return finished_.has_value() ? *finished_ : result<void>(reloco::unexpected(error::try_again));
  }

private:
  using guard = lock_holder<channel_mutex<reactor_type>>;
  static constexpr std::size_t overhead = 512; // of a record, and of what the library may send before it
  static constexpr std::size_t least_record = 1024;

  /** @brief A waiter may leave only the queue it is in. */
  void take_out(channel_waiter &self, place &where) const noexcept {
    if (where != place::none) {
      (where == place::input ? input_ : output_).leave(self);
      where = place::none;
    }
  }
  [[nodiscard]] result<void> usable() const noexcept {
    if (failure_.has_value()) {
      return reloco::unexpected(*failure_);
    }
    return {};
  }
  /** @brief A failure is the session's last word. */
  template <typename T> [[nodiscard]] result<T> settle(result<T> r) const noexcept {
    if (!r && r.error() != error::try_again) {
      failure_ = r.error() == error::connection_reset && read_error_.has_value() ? *read_error_ : r.error();
      return reloco::unexpected(*failure_);
    }
    if (!r && !ready_ && write_error_.has_value()) {
      return reloco::unexpected(*write_error_); // a handshake would wait for ever
    }
    return r;
  }
  void make_room() const noexcept {
    if (!writing_) {
      wire_.out_.compact();
    }
  }

  /** @brief Starts what the transport has to do now. On the strand. */
  void pump() const noexcept {
    span<const std::byte> out;
    span<std::byte> in;
    bool finishing = false;
    bool unwanted = false;
    {
      const guard g(lock_);
      if (!writing_ && !write_error_.has_value() && !wire_.out_.held().empty()) {
        writing_ = true;
        out = wire_.out_.held();
      }
      if (closing_ && !finishing_ && !writing_) {
        finishing_ = true;
        finishing = true;
      }
      const bool wanted = !input_.may_go(nullptr);
      if (wanted && !reading_ && !wire_.ended_) {
        wire_.in_.compact();
        in = wire_.in_.room();
        reading_ = !in.empty();
      }
      unwanted = reading_ && !wanted;
    }
    RELOCO_UNSAFE("as in the constructor; the buffers are the wire's, whose memory does not move, and the parts given "
                  "away here are left alone until the operation ends") {
      const pinned_self<const tls_core> self(this);
      if (!out.empty()) {
        transport_.start_write(write_, out, [self](result<std::size_t> n) noexcept { self->wrote(n); }, nullopt);
      }
      if (finishing) {
        transport_.start_finish(finish_, [self](result<void> r) noexcept { self->finished(r); }, nullopt);
      }
      if (!in.empty()) {
        stop_read_.reset();
        transport_.start_read(read_, in, [self](result<std::size_t> n) noexcept { self->got(n); }, stop_read_);
      } else if (unwanted) {
        (void)stop_read_.emit(); // it would keep the reactor running
      }
    }
  }

  void wrote(result<std::size_t> n) const noexcept {
    {
      const guard g(lock_);
      writing_ = false;
      if (n) {
        wire_.out_.take(*n);
      } else {
        write_error_ = n.error();
        wire_.out_.take(wire_.out_.held().size());
      }
      wire_.out_.compact();
      output_.wake_all();
      if (write_error_.has_value()) {
        input_.wake_all(); // a handshake cannot go on
      }
    }
    pump();
  }
  void got(result<std::size_t> n) const noexcept {
    {
      const guard g(lock_);
      reading_ = false;
      if (n && *n != 0) {
        wire_.in_.put(*n);
      } else if (n || n.error() != error::operation_canceled) {
        wire_.ended_ = true;
        read_error_ = n ? error::connection_reset : n.error();
      }
      input_.wake_all();
    }
    pump();
  }
  void finished(result<void> r) const noexcept {
    const guard g(lock_);
    finished_ = write_error_.has_value() ? result<void>(reloco::unexpected(*write_error_)) : r;
    output_.wake_all();
  }

  Transport transport_;
  RELOCO_UNSAFE("the lock itself: locking changes it, from any thread, and it synchronizes its own state")
  mutable channel_mutex<reactor_type> lock_{};
  RELOCO_UNSAFE("changed only under lock_") mutable tls_wire wire_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable Session session_;
  RELOCO_UNSAFE("changed only under lock_") mutable channel_queue input_ {};  // waits for bytes to come
  RELOCO_UNSAFE("changed only under lock_") mutable channel_queue output_ {}; // waits for bytes to go
  RELOCO_UNSAFE("changed only under lock_") mutable optional<error> failure_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable optional<error> read_error_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable optional<error> write_error_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable bool goodbye_ { false }; // the peer writes no more
  RELOCO_UNSAFE("changed only under lock_") mutable optional<result<void>> finished_ {};
  RELOCO_UNSAFE("changed only under lock_") mutable bool ready_ { false }; // the handshake is done
  RELOCO_UNSAFE("changed only under lock_") mutable bool closing_ { false };
  RELOCO_UNSAFE("changed only under lock_") mutable bool finishing_ { false };
  RELOCO_UNSAFE("changed only under lock_") mutable bool reading_ { false };
  RELOCO_UNSAFE("changed only under lock_") mutable bool writing_ { false };
  RELOCO_UNSAFE("reset and emitted only on the strand") mutable typename reactor_type::cancel_signal stop_read_;
  typename reactor_type::strand strand_; // destroyed after everything that runs on it
  typename reactor_type::completion pump_;
  RELOCO_UNSAFE("used only on the strand") mutable typename Transport::read_operation read_;
  RELOCO_UNSAFE("used only on the strand") mutable typename Transport::write_operation write_;
  RELOCO_UNSAFE("used only on the strand") mutable typename Transport::finish_operation finish_;
  typename reactor_type::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

/** @brief A step of `channel_operation` on a core: @p Do is what it tries. */
template <typename Core, typename Do> class RELOCO_POINTER tls_step {
public:
  using value_type = typename Do::value_type;
  tls_step(const Core &core RELOCO_LIFETIMEBOUND, Do what RELOCO_LIFETIMEBOUND) noexcept
      : core_(std::addressof(core)), what_(what) {}
  [[nodiscard]] optional<result<value_type>> attempt(channel_waiter *self) noexcept {
    RELOCO_UNSAFE("core_ is that of the stream the operation was started on, which outlives it; self is null or the "
                  "operation's own waiter") {
      const Core &core = *core_;
      return core.attempt(self, where_, [this, &core]() noexcept { return what_(core); });
    }
  }
  void leave(channel_waiter &self) noexcept {
    RELOCO_UNSAFE("core_ is that of the stream the operation was started on, which outlives it") {
      core_->leave(self, where_);
    }
  }

private:
  value_ptr<const Core> core_;
  Do what_;
  typename Core::place where_{Core::place::none}; // under the core's lock
};

struct tls_do_handshake {
  using value_type = void;
  template <typename Core> [[nodiscard]] result<void> operator()(const Core &c) const noexcept { return c.handshake(); }
};
struct tls_do_finish {
  using value_type = void;
  template <typename Core> [[nodiscard]] result<void> operator()(const Core &c) const noexcept { return c.finish(); }
};
struct RELOCO_POINTER tls_do_read {
  using value_type = std::size_t;
  span<std::byte> buf;
  template <typename Core> [[nodiscard]] result<std::size_t> operator()(const Core &c) const noexcept {
    return c.read(buf);
  }
};
struct RELOCO_POINTER tls_do_write {
  using value_type = std::size_t;
  span<const std::byte> data;
  template <typename Core> [[nodiscard]] result<std::size_t> operator()(const Core &c) const noexcept {
    return c.write(data);
  }
};

} // namespace detail

/**
 * @brief TLS over @p Transport, a stream it owns (`tcp_transport`), or one that borrows (`socket_stream`), with a
 * @p Session of a TLS library. See the file comment. It may be moved while no operation runs on it.
 */
template <typename Transport, typename Session> class RELOCO_OWNER tls_stream {
  using core = detail::tls_core<Transport, Session>;
  template <typename Do> using step = detail::tls_step<core, Do>;

public:
  using reactor_type = typename Transport::reactor_type;
  using session_type = Session;
  using handshake_operation = channel_operation<reactor_type, step<detail::tls_do_handshake>>;
  using read_operation = channel_operation<reactor_type, step<detail::tls_do_read>>;
  using write_operation = channel_operation<reactor_type, step<detail::tls_do_write>>;
  using finish_operation = channel_operation<reactor_type, step<detail::tls_do_finish>>;
  using cancel_ref = optional<const typename reactor_type::cancel_signal &>;

  /** @brief A stream that has not begun its handshake. The context that made @p session must outlive it. */
  [[nodiscard]] static result<tls_stream>
  try_create(const reactor_type &r RELOCO_LIFETIMEBOUND, Transport transport, Session session RELOCO_LIFETIMEBOUND,
             const tls_stream_options &options = {},
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    auto made = unique_ptr<core>::try_allocate(alloc, r, std::move(transport), std::move(session));
    if (!made) {
      return reloco::unexpected(made.error());
    }
    if (auto opened = (*made)->open(options.buffer, alloc); !opened) {
      return reloco::unexpected(opened.error());
    }
    return tls_stream(std::move(*made));
  }

  template <typename Handler>
  void start_handshake(handshake_operation &op,
                       Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                       cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({*core_, {}}, std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({*core_, {buf}}, std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({*core_, {data}}, std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_finish(finish_operation &op,
                    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
                    cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept RELOCO_LIFETIME_CAPTURE_BY(op) {
    op.start({*core_, {}}, std::forward<Handler>(handler), cancel.as_ptr());
  }

#if RELOCO_HAS_COROUTINES
  /** @brief For `async_handshake`. */
  [[nodiscard]] channel_awaiter<reactor_type, step<detail::tls_do_handshake>>
  handshake(const reactor_type &r RELOCO_LIFETIMEBOUND,
            cancel_ref cancel RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
    return {r, {*core_, {}}, cancel.as_ptr()};
  }
#endif

  [[nodiscard]] const Transport &transport() const noexcept RELOCO_LIFETIMEBOUND { return core_->transport(); }
  /** @brief "TLSv1.3", for one, after the handshake. */
  [[nodiscard]] tls_text version() const noexcept {
    return core_->text([](const Session &s) noexcept { return s.version(); });
  }
  /** @brief The protocol agreed with ALPN, such as "h2", after the handshake; or empty. */
  [[nodiscard]] tls_text application_protocol() const noexcept {
    return core_->text([](const Session &s) noexcept { return s.application_protocol(); });
  }
  /** @brief Why an operation failed, in the library's words, for a log. */
  [[nodiscard]] tls_text failure() const noexcept {
    return core_->text([](const Session &s) noexcept { return s.failure(); });
  }

private:
  explicit tls_stream(unique_ptr<core> c) noexcept : core_(std::move(c)) {}
  unique_ptr<core> core_;
};

/** @brief Agrees on keys with the other side and checks its certificate: `security_violation` if that is not to be
 * trusted. @p handler gets a `result<void>`. */
template <typename Transport, typename Session, typename Handler>
void async_handshake(typename tls_stream<Transport, Session>::handshake_operation &op,
                     const tls_stream<Transport, Session> &s RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Transport::reactor_type>),
                     optional<const typename Transport::reactor_type::cancel_signal &> cancel
                         RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  s.start_handshake(op, std::forward<Handler>(handler), cancel);
}
#if RELOCO_HAS_COROUTINES
/** @brief The same with `co_await`. */
template <typename Transport, typename Session>
[[nodiscard]] auto async_handshake(
    const typename Transport::reactor_type &r RELOCO_LIFETIMEBOUND,
    const tls_stream<Transport, Session> &s RELOCO_LIFETIMEBOUND,
    optional<const typename Transport::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return s.handshake(r, cancel);
}
#endif

} // namespace reloco::io

namespace reloco {
template <typename Transport, typename Session>
struct RELOCO_UNSAFE("the session and the wire are used under the core's lock, the transport on its strand")
    is_send<io::detail::tls_core<Transport, Session>> : is_sync<typename Transport::reactor_type> {};
template <typename Transport, typename Session>
struct RELOCO_UNSAFE("the session and the wire are used under the core's lock, the transport on its strand")
    is_sync<io::detail::tls_core<Transport, Session>> : is_sync<typename Transport::reactor_type> {};
template <typename Core, typename Do>
struct RELOCO_UNSAFE("a borrow of the core, which is Sync, and of a buffer the operation has to itself")
    is_send<io::detail::tls_step<Core, Do>> : is_sync<Core> {};
} // namespace reloco
