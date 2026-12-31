// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sftp.hpp
 * @brief The files of another machine: the requests of `sftp.hpp` on an SSH connection, each of which waits for its
 * answer.
 *
 * @code
 * reloco::ssh_client client(random, in_room, out_room);          // 34 KiB each for the fastest transfers
 * io::ssh_connection ssh(r, stream, client);
 * ...                                                            // see io/ssh.hpp: after `ready`
 * ok = ssh.subsystem("sftp");                                    // and then the event `started`
 *
 * sftp::client names(more_in_room, more_out_room);               // 34 KiB each, too
 * io::sftp_connection files(ssh, names);
 * if (!files.start()) co_return;
 * auto file = co_await files.ask(sftp::open("/var/log/syslog"));
 * std::uint64_t at = 0;
 * while (file) {
 *   auto n = co_await files.ask(sftp::read(*file, at, buffer));
 *   if (!n || *n == 0) break;
 *   at += *n; ...
 * }
 * if (file) (void)co_await files.ask(sftp::close(*file));
 *
 * auto directory = co_await files.ask(sftp::open_directory("/etc"));
 * auto some = co_await files.ask(sftp::read_directory(*directory));
 * while (some) { auto e = some->next(); if (!e || !e->has_value()) break; print((*e)->name); }
 * @endcode
 *
 * In C++17 `start_ask` does the same with an operation and a handler, `void(result<Request::answer>) noexcept`.
 *
 * - An answer that is a view (`entries`, a path) is good until the handler returns; in a coroutine until it waits
 * again.
 * - What a request refers to has to stay until its answer came: the text of a path, a handle and a buffer.
 * - Any number of requests may wait at the same time: with a few `read` of parts one after the other a file comes much
 *   faster. Those that have no room yet are sent later, in their order.
 * - The end of the SSH connection ends all with its error, or `connection_reset`. While this runs nobody else may call
 *   `next` of the SSH connection.
 * - A request that is destroyed is not taken back: the server does it anyway.
 */

#include "../detail/assert.hpp"
#include "../detail/compat.hpp"
#include "../duration.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../pin_list.hpp"
#include "../sftp.hpp"
#include "../span.hpp"
#include "../ssh.hpp"
#include "detail/http_channel.hpp"

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#if RELOCO_HAS_COROUTINES
#include <coroutine>
#endif

namespace reloco::io {

struct sftp_options {
  optional<duration> answer{duration::from_secs(60)}; ///< For an answer to come; nothing: as long as it takes.
};

template <typename Ssh> class sftp_connection;

namespace detail {

/** @brief A request that waits for its answer, whatever that is. */
template <typename Ssh> class sftp_wait {
public:
  using reactor_type = typename Ssh::reactor_type;
  sftp_wait(const sftp_wait &) = delete;
  sftp_wait &operator=(const sftp_wait &) = delete;

  [[nodiscard]] bool waits() const noexcept { return hook_.linked(); }

protected:
  using send_fn = result<std::uint32_t> (*)(sftp_wait &, sftp::client &) noexcept;
  using finish_fn = void (*)(sftp_wait &, const result<sftp::reply> &) noexcept;

  sftp_wait(const reactor_type &r RELOCO_LIFETIMEBOUND, send_fn sender, finish_fn finisher) noexcept
      : reactor_(r), send_(sender), finish_(finisher) {
    // The handler reaches this through a raw pointer, as its member holds it (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and the timer dies with it, so its handler never runs on a dead one") {
      const pinned_self<sftp_wait> self(this);
      timer_.on_expiry([self]() noexcept { self->finish(reloco::unexpected(error::timed_out)); });
    }
  }
  ~sftp_wait() = default;

private:
  friend class sftp_connection<Ssh>;

  /** @brief Hands over what came of it, which may destroy this. */
  void finish(const result<sftp::reply> &r) noexcept {
    hook_.unlink();
    (void)timer_.cancel();
    finish_(*this, r);
  }

  const reactor_type &reactor_;
  send_fn send_;
  finish_fn finish_;
  pin_list_hook hook_{};
  std::uint32_t id_{0}; // 0: it was not sent yet
  typename reactor_type::timer timer_{};
};

} // namespace detail

/** @brief One request at a time, of the kind @p Request. Stays where it is made; destroyed, it hears nothing. */
template <typename Ssh, typename Request> class sftp_operation final : public detail::sftp_wait<Ssh> {
  using base = detail::sftp_wait<Ssh>;

public:
  using answer = result<typename Request::answer>;
  using handler_type = inplace_function<void(answer), RELOCO_IO_HANDLER_CAPACITY>;

  explicit sftp_operation(const typename Ssh::reactor_type &r RELOCO_LIFETIMEBOUND) noexcept
      : base(r, &send_out, &hand_over) {}

private:
  friend class sftp_connection<Ssh>;

  /** @brief The base calls back with itself. */
  static sftp_operation &whole(base &b RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("only the constructor of this class gives the base these functions, so it is a part of one") {
      return static_cast<sftp_operation &>(b);
    }
  }
  static result<std::uint32_t> send_out(base &b, sftp::client &to) noexcept {
    const sftp_operation &self = whole(b);
    if (!self.request_.has_value()) {
      return reloco::unexpected(error::invalid_state);
    }
    return to.send(*self.request_);
  }
  static void hand_over(base &b, const result<sftp::reply> &r) noexcept {
    sftp_operation &self = whole(b);
    const optional<Request> request = std::exchange(self.request_, nullopt);
    handler_type handler = std::exchange(self.handler_, handler_type{});
    if (handler && request.has_value()) {
      handler(r ? request->answer_of(*r) : answer(reloco::unexpected(r.error()))); // nothing of *this after this line
    }
  }
  optional<Request> request_{};
  handler_type handler_{};
};

/** @brief Runs an `sftp::client` on @p Ssh, an `ssh_connection` whose client has started the subsystem "sftp". Stays
 * where it is made, and may be destroyed at any time, also by its handlers: requests that wait hear nothing then. */
template <typename Ssh> class RELOCO_POINTER sftp_connection {
public:
  using reactor_type = typename Ssh::reactor_type;
  using end_handler = inplace_function<void(error), RELOCO_IO_HANDLER_CAPACITY>;
  static_assert(!handlers_cross_threads<reactor_type>, "io: an sftp_connection belongs to the thread of its reactor");

  sftp_connection(Ssh &ssh RELOCO_LIFETIMEBOUND, sftp::client &client RELOCO_LIFETIMEBOUND,
                  const sftp_options &options = {}) noexcept
      : ssh_(ssh), client_(client), limit_(options.answer), ready_(ssh.reactor()) {
    // The handlers reach this through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("this does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<sftp_connection> self(this);
      ready_.on_run([self]() noexcept { self->go_on(); });
    }
  }
  sftp_connection(const sftp_connection &) = delete;
  sftp_connection &operator=(const sftp_connection &) = delete;
  /** @brief The SSH connection is of no use after that, if this was started. */
  ~sftp_connection() {
    if (listening_) {
      ssh_.abandon();
    }
  }

  /** @brief Hears why it is over. */
  template <typename Handler> void on_end(Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, error>,
                  "io: the handler must be callable noexcept with error");
    on_end_ = std::forward<Handler>(handler);
  }
  /** @brief Begins. Requests may be made right after it. */
  [[nodiscard]] result<void> start() noexcept {
    const auto ok = client_.start();
    (void)ready_.post();
    return ok;
  }

  /** @brief Makes a request; @p op is on the same reactor. @p handler gets the answer, or why there is none. */
  template <typename Request, typename Handler>
  void start_ask(sftp_operation<Ssh, Request> &op, Request request RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<typename Request::answer>>,
                  "io: the handler must be callable noexcept with result<Request::answer>");
    RELOCO_ASSERT(!op.waits(), "io: operation started while the previous one is still running");
    op.id_ = 0;
    op.request_ = request;
    op.handler_ = std::forward<Handler>(handler);
    requests_.push_back(op);
    if (limit_.has_value()) {
      op.timer_.start_after(op.reactor_, *limit_);
    }
    (void)ready_.post(); // handlers never run in here
  }
#if RELOCO_HAS_COROUTINES
  /** @brief The same with co_await, which gives the answer. */
  template <typename Request> [[nodiscard]] auto ask(const Request &request RELOCO_LIFETIMEBOUND) noexcept {
    return awaiter<Request>(*this, request);
  }
#endif

private:
#if RELOCO_HAS_COROUTINES
  template <typename Request> class [[nodiscard]] awaiter {
  public:
    using answer = result<typename Request::answer>;
    awaiter(sftp_connection &files RELOCO_LIFETIMEBOUND, const Request &request RELOCO_LIFETIMEBOUND) noexcept
        : op_(files.ssh_.reactor()) {
      RELOCO_UNSAFE("this does not move (it is made where it stays), and op_, which holds the handler, dies with it") {
        const detail::pinned_self<awaiter> self(this);
        files.start_ask(op_, request, [self](answer a) noexcept { self->finish(std::move(a)); });
      }
    }
    awaiter(const awaiter &) = delete;
    awaiter &operator=(const awaiter &) = delete;
    ~awaiter() = default;

    [[nodiscard]] bool await_ready() const noexcept { return outcome_.has_value(); }
    void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { waiting_ = h; }
    [[nodiscard]] answer await_resume() noexcept {
      optional<answer> outcome = std::exchange(outcome_, nullopt);
      return std::move(*outcome);
    }

  private:
    void finish(answer &&a) noexcept {
      outcome_.emplace(std::move(a));
      if (const auto h = std::exchange(waiting_, {})) {
        h.resume(); // nothing of *this after this line
      }
    }
    sftp_operation<Ssh, Request> op_;
    optional<answer> outcome_{};
    std::coroutine_handle<> waiting_{};
  };
#endif
  using wait = detail::sftp_wait<Ssh>;

  /** @brief Does one thing, or waits for more. Only runs from the reactor. */
  void go_on() noexcept {
    if (failure_.has_value()) {
      say_goodbye(*failure_);
      return;
    }
    flush();
    if (!send_waiting()) {
      return; // *this may be gone
    }
    if (failure_.has_value()) {
      return; // told in the next round
    }
    const bool was_ready = client_.is_ready();
    const auto r = client_.next();
    if (!was_ready && client_.is_ready()) {
      (void)ready_.post(); // requests have waited for that
    }
    if (!r) {
      end(r.error());
    } else if (r->has_value()) {
      (void)ready_.post(); // for the next one, unless a handler destroys this
      deliver(**r);
    } else if (!came_.empty()) {
      const std::size_t n = client_.accept(came_);
      came_ = came_.subspan(n);
      (void)ready_.post();
    } else if (!listening_) {
      listen();
    }
  }
  /** @brief Sends the requests that wait for that; false if one could not be, and was told so. */
  [[nodiscard]] RELOCO_NOINLINE bool send_waiting() noexcept {
    if (!client_.is_ready()) {
      return true;
    }
    for (optional<wait &> op = requests_.front(); op; op = requests_.next(*op)) {
      if (op->id_ != 0) {
        continue;
      }
      const auto id = op->send_(*op, client_);
      if (!id && id.error() == error::busy) {
        return true;
      }
      if (!id) {
        (void)ready_.post();
        op->finish(reloco::unexpected(id.error()));
        return false;
      }
      op->id_ = *id;
      flush();
    }
    return true;
  }
  RELOCO_NOINLINE void deliver(const sftp::reply &r) noexcept {
    optional<wait &> op = requests_.front();
    while (op && op->id_ != r.id) {
      op = requests_.next(*op);
    }
    if (op) { // or else nobody waits for it any more
      op->finish(r);
    }
  }
  RELOCO_NOINLINE void say_goodbye(error why) noexcept {
    if (const optional<wait &> op = requests_.front()) {
      (void)ready_.post();
      op->finish(reloco::unexpected(why));
    } else if (end_handler handler = std::exchange(on_end_, end_handler{})) {
      handler(why); // nothing of *this after this line
    }
  }

  /** @brief Gives the SSH connection what it takes; its event `writable` tells when it takes more. */
  void flush() noexcept {
    while (!failure_.has_value() && !client_.output().empty()) {
      const auto n = ssh_.write(client_.output());
      if (!n) {
        end(n.error());
      } else if (*n == 0) {
        return;
      } else {
        client_.sent(*n);
      }
    }
  }
  RELOCO_NOINLINE void listen() noexcept {
    listening_ = true;
    RELOCO_UNSAFE("this does not move, and the destructor takes the handler back") {
      const detail::pinned_self<sftp_connection> self(this);
      ssh_.start_next([self](const result<ssh_event> &e) noexcept { self->heard(e); });
    }
  }
  void heard(const result<ssh_event> &e) noexcept {
    listening_ = false;
    if (!e) {
      end(e.error());
    } else if (e->kind == ssh_event_kind::data) {
      came_ = e->data; // good until the next event is asked for, which is not before all of it is used up
    } else if (e->kind == ssh_event_kind::closed || e->kind == ssh_event_kind::disconnected) {
      end(error::connection_reset);
    }
    (void)ready_.post();
  }
  void end(error why) noexcept {
    if (!failure_.has_value()) {
      failure_ = why;
      (void)ready_.post();
    }
  }

  Ssh &ssh_;
  sftp::client &client_;
  optional<duration> limit_;
  end_handler on_end_{};
  optional<error> failure_{};
  bool listening_{false};
  span<const std::byte> came_{};
  pin_list<wait, &wait::hook_> requests_{};
  typename reactor_type::completion ready_;
};

template <typename Ssh> sftp_connection(Ssh &, sftp::client &) -> sftp_connection<Ssh>;

} // namespace reloco::io
