// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file dns.hpp
 * @brief Finds the addresses of a name on the reactor, by asking DNS servers itself (`net/dns.hpp`). The system's own
 * resolver blocks, so with it each lookup needs a thread (`resolve_operation` in `sockets.hpp`).
 *
 * @code
 * const auto names = io::system_resolver();                                   // once: reads /etc/resolv.conf and hosts
 * auto addresses = co_await io::resolve(r, *names, std::move(host), 443);     // result<vector<socket_address>>
 * auto server = co_await io::connect_host(r, *names, std::move(host), 443);   // the same, and connects
 * const io::tcp_dialer dialer(r, *names);                                     // for an http_client
 * @endcode
 *
 * In C++17 `dns_lookup` and `host_connector` do this with a handler.
 *
 * IP addresses, `localhost` and names in `hosts` need no server. For others it asks for IPv6 and IPv4 addresses at
 * once, the first server first and the next one after `timeout` or a failure, and over TCP what does not fit in a
 * datagram.
 *
 * - What the system does beyond that it does not: mDNS (`.local`), `nsswitch.conf`, DNSSEC. On systems where these
 *   matter, a local service such as systemd-resolved does them for whoever asks it with DNS.
 * - Nothing is remembered. Keep connections, or have a server on the machine that caches.
 * - The answers are not authenticated: whoever is on the way can change them. TLS notices. `dns_tls.hpp` asks the
 *   servers over TLS.
 * - `system_resolver` exists on POSIX systems. Elsewhere, or without those files, fill in a
 *   `net::dns::resolver_config`. It must outlive the lookups, and not change during them.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "../detail/compat.hpp"
#include "../int_ops.hpp"
#include "../net/dns.hpp"
#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "fd_ops.hpp"

#if RELOCO_IO_HAS_POSIX
#include "../c_fd.hpp"
#include "../posix/entropy.hpp"
#else
#include <random>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

#if RELOCO_IO_HAS_POSIX
namespace detail {
[[nodiscard]] RELOCO_NOINLINE inline result<string> text_of_file(string_view path,
                                                                 allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  const auto name = string::try_allocate(alloc, path);
  if (!name) {
    return reloco::unexpected(name.error());
  }
  vector<char> text(alloc);
  {
    const auto file = owned_c_fd::open(*name, fd_open_options::read_only());
    if (!file) {
      return file.error() == error::not_found ? result<string>(string(alloc)) : reloco::unexpected(file.error());
    }
    if (const auto n = file->borrow().read_to_end(text); !n) {
      return reloco::unexpected(n.error());
    }
  }
  return string::try_allocate(alloc, string_view(span<const char>(text)));
}
} // namespace detail

/** @brief The system's settings, from `/etc/resolv.conf` and `/etc/hosts`; either may be missing. It reads two files:
 * do so when the program starts. */
[[nodiscard]] inline result<reloco::net::dns::resolver_config>
system_resolver(allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
  const auto settings = detail::text_of_file("/etc/resolv.conf", alloc);
  if (!settings) {
    return reloco::unexpected(settings.error());
  }
  auto out = reloco::net::dns::resolver_config::parse(settings->view(), alloc);
  if (out) {
    auto hosts = detail::text_of_file("/etc/hosts", alloc);
    if (!hosts) {
      return reloco::unexpected(hosts.error());
    }
    out->hosts = std::move(*hosts);
  }
  return out;
}
#endif

namespace detail {
/** @brief How a lookup reaches the servers of a @p Source; here plainly. `dns_tls.hpp` has one with TLS. */
template <typename Reactor, typename Source> struct dns_wire {
  static constexpr bool encrypted = false;
  using stream = reloco::net::tcp_stream;
  using write = write_operation<Reactor>;
  using read = read_operation<Reactor>;
  struct opening {
    opening(const Reactor &, const typename Reactor::strand &) noexcept {}
  };
  [[nodiscard]] static const Source &settings(const Source &s RELOCO_LIFETIMEBOUND) noexcept { return s; }
};
} // namespace detail

/** @brief Looks up one name at a time; see the file comment. @p Source is a `net::dns::resolver_config`, or a
 * `dns_over_tls`. */
template <typename Reactor, typename Source = reloco::net::dns::resolver_config> class dns_lookup {
  using wire = detail::dns_wire<Reactor, Source>;

public:
  using config = reloco::net::dns::resolver_config;
  using addresses = vector<reloco::net::socket_address>;
  using handler_type = inplace_function<void(result<addresses>), RELOCO_IO_HANDLER_CAPACITY>;
  using cancel_signal = typename Reactor::cancel_signal;

  dns_lookup(const Reactor &r RELOCO_LIFETIMEBOUND, const Source &names RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), source_(std::addressof(names)), strand_(r), send_(r, strand_),
        receive_(r, strand_), connect_(r, strand_), opening_(r, strand_), write_(r, strand_), read_(r, strand_),
        step_(r, strand_), done_(r) {
    // The handlers reach this lookup through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a lookup does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<dns_lookup> self(this);
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept {
        self->due_ = true;
        self->interrupt();
      });
      step_.on_run([self]() noexcept { self->step(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      slot_.on_cancel([self]() noexcept { self->cancel(); });
    }
  }
  dns_lookup(const dns_lookup &) = delete;
  dns_lookup &operator=(const dns_lookup &) = delete;
  /** @brief The handler does not run. */
  ~dns_lookup() = default;

  /**
   * @brief Looks up @p host, a name or an address; @p handler gets a `result<vector<socket_address>>` with @p port,
   * IPv6 first, on the reactor. `not_found` if there is no such name or it has no address, `timed_out` if no server
   * answers, `try_again` if none can say. Not while `busy()`. Ends with
   * `operation_canceled` when @p cancel is emitted. All memory is from the allocator of @p host, the answer too.
   */
  template <typename Handler>
  void start(string host RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint16_t port,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    begin(std::move(host), port, std::forward<Handler>(handler), cancel.as_ptr());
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
  using record_type = reloco::net::dns::record_type;
  using status = reloco::net::dns::response_status;
  using self_pointer = detail::pinned_self<dns_lookup>;

  static constexpr std::size_t padded_size = 384; // of any query

  /** @brief The question for one type of address. */
  struct question {
    array<std::byte, 2 + reloco::net::dns::max_query> bytes{}; // the size, which TCP needs, comes first
    std::size_t size{0};
    bool open{false};
    bool again{false}; // over TCP

    [[nodiscard]] span<const std::byte> datagram() const noexcept RELOCO_LIFETIMEBOUND {
      return bytes.as_span().subspan(2, size);
    }
  };

  template <typename Handler>
  void begin(string &&host, std::uint16_t port, Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<addresses>>,
                  "io: the handler must be callable noexcept with result<vector<socket_address>>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    host_ = std::move(host);
    found_ = addresses(host_.get_allocator());
    long_answer_ = vector<std::byte>(host_.get_allocator());
    port_ = port;
    handler_ = std::forward<Handler>(handler);
    cancel_requested_.store(false, std::memory_order_relaxed);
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

  // Everything from here to deliver() runs on the strand, one at a time. While active_, exactly one operation runs, and
  // its handler decides what comes next.

  void step() noexcept {
    if (begun_.exchange(false, std::memory_order_acq_rel)) {
      active_ = true;
      if (cancel_requested_.load(std::memory_order_acquire)) {
        finish(error::operation_canceled);
      } else {
        look_nearby();
      }
      return;
    }
    if (active_ && cancel_requested_.load(std::memory_order_acquire)) {
      interrupt();
    }
  }
  /** @brief Ends the operation that runs; its handler does the rest. */
  void interrupt() noexcept {
    send_.cancel();
    receive_.cancel();
    connect_.cancel();
    if constexpr (wire::encrypted) {
      opening_.cancel();
    }
    write_.cancel();
    read_.cancel();
  }
  /** @brief At the start of each handler: whether to go on as if nothing had happened. */
  [[nodiscard]] bool proceed() noexcept {
    if (cancel_requested_.load(std::memory_order_acquire)) {
      finish(error::operation_canceled);
      return false;
    }
    return true;
  }

  void finish(error e) noexcept {
    failure_ = e;
    finish();
  }
  void finish() noexcept {
    active_ = false;
    (void)timer_.cancel();
    (void)done_.post(); // nothing of *this after this line
  }

  [[nodiscard]] static result<void> add(addresses &found, const reloco::net::socket_address &a) noexcept {
    for (const auto &b : found) {
      if (a == b) {
        return {};
      }
    }
    return found.try_push_back(a);
  }
  [[nodiscard]] const config &names() const noexcept { return wire::settings(source()); }
  [[nodiscard]] const Source &source() const noexcept {
    RELOCO_UNSAFE("the constructor's, which outlives this") { return *source_; }
  }

  /** @brief What needs no server. */
  void look_nearby() noexcept {
    failure_ = error::not_found;
    found_.clear();
    candidate_ = 0;
    const config &settings = names();
    string_view host = host_.view();
    if (host.ends_with('.')) {
      host = host.substr(0, host.size() - 1);
    }
    result<void> kept{};
    if (const auto a = config::to_address(host, port_); a.has_value()) {
      kept = found_.try_push_back(*a);
    } else {
      const auto keep = [&found = found_](const reloco::net::socket_address &b) noexcept { return add(found, b); };
      const auto known = settings.find_host(host, port_, keep);
      kept = known ? result<void>() : reloco::unexpected(known.error());
      const bool local =
          host.eq_ignore_ascii_case(string_view("localhost")) ||
          (host.size() > 10 && host.substr(host.size() - 10).eq_ignore_ascii_case(string_view(".localhost")));
      if (kept && known && *known == 0 && local) { // never asked of a server (RFC 6761)
        kept = found_.try_push_back(reloco::net::socket_address(reloco::net::ipv6_address::loopback(), port_));
        if (kept) {
          kept = found_.try_push_back(reloco::net::socket_address(reloco::net::ipv4_address::loopback(), port_));
        }
      }
    }
    if (!kept) {
      finish(kept.error());
    } else if (!found_.empty()) {
      finish();
    } else if (host.empty()) {
      finish(error::invalid_argument);
    } else {
      next_name();
    }
  }

  /** @brief Asks for the next name that the host may mean. */
  void next_name() noexcept {
    const string_view name = names().candidate(host_.view(), candidate_, name_.as_span());
    if (name.empty()) {
      finish(); // with the last failure, if it was not simply that there is no such name
      return;
    }
    ++candidate_;
    std::uint32_t random = 0;
    if (!random_bits(random)) {
      finish(error::io_error);
      return;
    }
    record_type type = record_type::aaaa;
    for (question &q : questions_) {
      const auto size = reloco::net::dns::write_query(q.bytes.as_span().subspan(2),
                                                      static_cast<std::uint16_t>(random & 0xFFFFU), name, type);
      if (!size) {
        finish(size.error());
        return;
      }
      q.size = *size;
      q.bytes[0] = static_cast<std::byte>(*size >> 8U);
      q.bytes[1] = static_cast<std::byte>(*size & 0xFFU);
      q.open = true;
      q.again = false;
      type = record_type::a;
      random >>= 16U;
    }
    attempt_ = 0;
    if constexpr (wire::encrypted) {
      if (stream_.has_value()) { // it knew the last name, or rather did not
        restart_timer();
        ask_secretly();
        return;
      }
    }
    next_server();
  }
  [[nodiscard]] static bool random_bits(std::uint32_t &out) noexcept {
#if RELOCO_IO_HAS_POSIX
    const auto r = reloco::posix::random_value<std::uint32_t>();
    out = r ? *r : 0;
    return r.has_value();
#else
    out = std::random_device{}(); // the system's generator
    return true;
#endif
  }

  /** @brief Sends the open questions to the next server. */
  void next_server() noexcept {
    const auto &servers = names().servers;
    while (attempt_ < saturating_product(servers.size(), names().attempts)) {
      server_ = servers[attempt_ % servers.size()];
      ++attempt_;
      if constexpr (wire::encrypted) {
        connect_secretly();
        return;
      } else {
        auto s = udp_bind(server_->is_ipv4() ? reloco::net::socket_address(reloco::net::ipv4_address::any(), 0)
                                             : reloco::net::socket_address(reloco::net::ipv6_address::any(), 0));
        if (!s) {
          failure_ = s.error();
          continue;
        }
        socket_.emplace(std::move(*s)); // a new port each time, which is hard to guess
        restart_timer();
        send_from(0);
        return;
      }
    }
    if (!found_.empty()) { // of one type
      finish();
    } else {
      finish(failure_ == error::not_found ? error::timed_out : failure_);
    }
  }
  void restart_timer() noexcept {
    due_ = false;
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { timer_.start_after(*reactor_, names().timeout); }
  }

  void send_from(std::size_t at) noexcept {
    while (at < questions_.size() && !questions_[at].open) {
      ++at;
    }
    if (at == questions_.size()) {
      receive();
      return;
    }
    RELOCO_UNSAFE("as in the constructor; the socket and the question stay while the operation runs") {
      const self_pointer self(this);
      asked_ = at;
      async_send_to(send_, *socket_, questions_[at].datagram(), *server_,
                    [self](result<std::size_t> n) noexcept { self->sent(n); });
    }
  }
  void sent(const result<std::size_t> &n) noexcept {
    if (!proceed()) {
      return;
    }
    if (due_ || !n) {
      failure_ = due_ ? error::timed_out : n.error();
      next_server();
      return;
    }
    send_from(asked_ + 1U);
  }

  void receive() noexcept {
    RELOCO_UNSAFE("as in the constructor; the socket and the buffer stay while the operation runs") {
      const self_pointer self(this);
      async_receive_from(receive_, *socket_, datagram_.as_span(),
                         [self](result<reloco::net::udp_socket::datagram> d) noexcept { self->received(d); });
    }
  }
  void received(const result<reloco::net::udp_socket::datagram> &d) noexcept {
    if (!proceed()) {
      return;
    }
    if (due_ || !d) {
      failure_ = due_ ? error::timed_out : d.error();
      next_server();
      return;
    }
    if (d->sender == *server_) { // others have no say
      for (std::size_t i = 0; i < questions_.size(); ++i) {
        if (!questions_[i].open) {
          continue;
        }
        const auto r = read(questions_[i], datagram_.as_span().first(d->size), port_, found_);
        if (!r) {
          if (r.error() == error::bad_message) {
            continue; // the answer to the other question, or nonsense
          }
          finish(r.error());
          return;
        }
        if (r->status == status::server_failed) {
          failure_ = error::try_again;
          next_server();
          return;
        }
        questions_[i].open = false;
        questions_[i].again = r->truncated;
        break;
      }
    }
    if (questions_[0].open || questions_[1].open) {
      receive();
    } else {
      ask_again();
    }
  }
  [[nodiscard]] static result<reloco::net::dns::response> read(const question &q, span<const std::byte> message,
                                                               std::uint16_t port, addresses &found) noexcept {
    const auto keep = [&found](const reloco::net::socket_address &a) noexcept { return add(found, a); };
    return reloco::net::dns::read_response(message, q.datagram(), port, keep);
  }

  // With TLS, both questions go on one connection, which stays for the next name.

  void connect_secretly() noexcept {
    stream_.reset();
    restart_timer();
    const reloco::net::socket_address to = wire::address(*server_);
    RELOCO_UNSAFE("as in the constructor") {
      const self_pointer self(this);
      async_tcp_connect(connect_, to, [self](result<reloco::net::tcp_stream> s) noexcept {
        if (self->proceed_secretly(s)) {
          self->agree(std::move(*s));
        }
      });
    }
  }
  /** @brief `proceed`, and after a failure the next server. */
  template <typename T> [[nodiscard]] bool proceed_secretly(const result<T> &r) noexcept {
    if (!proceed()) {
      return false;
    }
    if (due_ || !r) {
      try_another(due_ ? error::timed_out : r.error());
      return false;
    }
    return true;
  }
  void try_another(error e) noexcept {
    failure_ = e;
    stream_.reset();
    next_server();
  }
  void agree(reloco::net::tcp_stream &&s) noexcept {
    RELOCO_UNSAFE("as in the constructor; the stream stays while the operation runs") {
      auto made = wire::wrap(*reactor_, source(), std::move(s), host_.get_allocator());
      if (!made) {
        try_another(made.error());
        return;
      }
      stream_.emplace(std::move(*made));
      const self_pointer self(this);
      async_handshake(opening_, *stream_, [self](result<void> r) noexcept {
        if (self->proceed_secretly(r)) {
          self->ask_secretly();
        }
      });
    }
  }
  void ask_secretly() noexcept {
    if (const auto r = write_questions(); !r) {
      finish(r.error());
      return;
    }
    RELOCO_UNSAFE("as in the constructor; the stream and the buffer stay while the operation runs") {
      const self_pointer self(this);
      async_write(write_, *stream_, span<const std::byte>(long_answer_), [self](result<std::size_t> n) noexcept {
        if (self->proceed_secretly(n)) {
          self->read_secretly(true);
        }
      });
    }
  }
  /** @brief Those that are open, each with its size. */
  [[nodiscard]] result<void> write_questions() noexcept {
    long_answer_.clear();
    for (const question &q : questions_) {
      if (!q.open) {
        continue;
      }
      const std::size_t at = long_answer_.size();
      RELOCO_RETURN_IF_ERROR(long_answer_.try_resize(at + 2U + padded_size));
      const span<std::byte> to = span<std::byte>(long_answer_).subspan(at).subspan(2);
      to.first(q.size).copy_from(q.datagram());
      const auto size = reloco::net::dns::pad_query(to, q.size, padded_size); // all look alike
      if (!size) {
        return reloco::unexpected(size.error());
      }
      reloco::net::dns::detail::store_u16(long_answer_, at, static_cast<std::uint16_t>(*size));
    }
    return {};
  }
  void read_secretly(bool size) noexcept {
    wanted_ = size ? 2 : long_answer_.size();
    reads_size_ = size;
    RELOCO_UNSAFE("as in the constructor; the stream and both buffers stay while the operation runs") {
      const self_pointer self(this);
      const span<std::byte> to = size ? datagram_.as_span().first(2) : span<std::byte>(long_answer_);
      async_read(read_, *stream_, to, [self](result<std::size_t> n) noexcept {
        if (self->proceed_secretly(n)) {
          self->has_read_secretly(*n);
        }
      });
    }
  }
  void has_read_secretly(std::size_t n) noexcept {
    if (n != wanted_) {
      try_another(error::connection_reset);
      return;
    }
    if (reads_size_) {
      if (const auto r = long_answer_.try_resize(reloco::net::dns::detail::load_u16(datagram_.as_span(), 0)); !r) {
        finish(r.error());
        return;
      }
      read_secretly(false);
      return;
    }
    bool answers = false;
    for (question &q : questions_) { // the answers are in any order
      if (!q.open || answers) {
        continue;
      }
      const auto r = read(q, span<const std::byte>(long_answer_), port_, found_);
      if (r) {
        if (r->status == status::server_failed) {
          try_another(error::try_again);
          return;
        }
        q.open = false;
        answers = true;
      } else if (r.error() != error::bad_message) {
        finish(r.error());
        return;
      }
    }
    if (!answers) {
      try_another(error::bad_message);
    } else if (questions_[0].open || questions_[1].open) {
      read_secretly(true);
    } else if (found_.empty()) {
      failure_ = error::not_found;
      next_name();
    } else {
      finish();
    }
  }

  /** @brief Asks over TCP what did not fit. If that fails, what did fit has to do. */
  void ask_again() noexcept {
    stream_.reset();
    asked_ = questions_[0].again ? 0U : 1U;
    if (!questions_[asked_].again) {
      if (found_.empty()) {
        failure_ = error::not_found;
        next_name();
      } else {
        finish();
      }
      return;
    }
    questions_[asked_].again = false;
    restart_timer();
    RELOCO_UNSAFE("as in the constructor") {
      const self_pointer self(this);
      async_tcp_connect(connect_, *server_,
                        [self](result<reloco::net::tcp_stream> s) noexcept { self->connected(std::move(s)); });
    }
  }
  void connected(result<reloco::net::tcp_stream> &&s) noexcept {
    if (!proceed()) {
      return;
    }
    if (due_ || !s) {
      ask_again();
      return;
    }
    stream_.emplace(std::move(*s));
    RELOCO_UNSAFE("as in the constructor; the stream and the question stay while the operation runs") {
      const self_pointer self(this);
      const question &q = questions_[asked_];
      async_write(write_, *stream_, q.bytes.as_span().first(std::min(q.size, q.bytes.size() - 2) + 2),
                  [self](result<std::size_t> n) noexcept {
                    if (self->proceed()) {
                      self->read_stream(!self->due_ && n, true);
                    }
                  });
    }
  }
  /** @brief Reads the size of the answer, or then the answer. */
  void read_stream(bool good, bool size) noexcept {
    if (!good) {
      ask_again();
      return;
    }
    wanted_ = size ? 2 : long_answer_.size();
    reads_size_ = size;
    RELOCO_UNSAFE("as in the constructor; the stream and both buffers stay while the operation runs") {
      const self_pointer self(this);
      const span<std::byte> to = size ? datagram_.as_span().first(2) : span<std::byte>(long_answer_);
      async_read(read_, *stream_, to, [self](result<std::size_t> n) noexcept { self->has_read(n); });
    }
  }
  void has_read(const result<std::size_t> &n) noexcept {
    if (!proceed()) {
      return;
    }
    if (due_ || !n || *n != wanted_) {
      ask_again();
      return;
    }
    if (reads_size_) {
      const std::size_t size = reloco::net::dns::detail::load_u16(datagram_.as_span(), 0);
      if (const auto r = long_answer_.try_resize(size); !r) {
        finish(r.error());
        return;
      }
      read_stream(size != 0, false);
      return;
    }
    (void)read(questions_[asked_], span<const std::byte>(long_answer_), port_, found_);
    ask_again();
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    (void)slot_.disconnect();
    socket_.reset();
    stream_.reset();
    result<addresses> outcome = found_.empty() || failure_ == error::operation_canceled
                                    ? result<addresses>(reloco::unexpected(failure_))
                                    : result<addresses>(std::exchange(found_, addresses()));
    found_.clear();
    handler_type handler = std::exchange(handler_, handler_type{});
    busy_.store(false, std::memory_order_release);
    handler(std::move(outcome));
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const Source> source_;
  handler_type handler_{};
  string host_{};
  std::uint16_t port_{0};
  array<char, reloco::net::dns::max_name + 1U> name_{}; // the one that is asked for
  addresses found_{};
  error failure_{};
  std::size_t candidate_{0};
  std::size_t attempt_{0};
  std::size_t asked_{0};
  std::size_t wanted_{0};
  array<question, 2> questions_{};
  array<std::byte, 512> datagram_{};
  vector<std::byte> long_answer_{};
  optional<reloco::net::socket_address> server_{};
  optional<reloco::net::udp_socket> socket_{};
  optional<typename wire::stream> stream_{};
  bool active_{false};
  bool due_{false};
  bool reads_size_{false};
  std::atomic<bool> begun_{false};
  std::atomic<bool> cancel_requested_{false};
  std::atomic<bool> busy_{false};
  typename Reactor::strand strand_; // destroyed after everything that runs on it
  send_to_operation<Reactor> send_;
  receive_from_operation<Reactor> receive_;
  tcp_connect_operation<Reactor> connect_;
  typename wire::opening opening_;
  typename wire::write write_;
  typename wire::read read_;
  typename Reactor::timer timer_{};
  typename Reactor::completion step_;
  typename Reactor::completion done_;
  typename Reactor::cancel_slot slot_{};
  typename Reactor::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

namespace detail {
template <typename Reactor> struct lookup_with<Reactor, reloco::net::dns::resolver_config> {
  using type = dns_lookup<Reactor>;
};
} // namespace detail

} // namespace reloco::io

namespace reloco {
template <typename Platform, typename Source>
struct RELOCO_UNSAFE("under a multi-threaded reactor the lookup's callbacks run one at a time, on its strand, which "
                     "begun_ and done_ order with its owner; the handler is Send (start requires it), and the reactor "
                     "and the settings are Sync and outlive it")
    is_send<io::dns_lookup<io::basic_reactor<Platform, io::multi_threaded>, Source>> : std::true_type {};
template <typename Platform, typename Source>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::dns_lookup<io::basic_reactor<Platform, io::multi_threaded>, Source>> : std::true_type {};
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief `co_await`: looks up @p host by asking the servers of @p names (see `dns_lookup`). Yields a
 * `vector<socket_address>`, IPv6 first. Ends with `operation_canceled` when @p cancel is emitted. */
template <typename Reactor>
host_awaiter<Reactor, dns_lookup<Reactor>, reloco::net::dns::resolver_config, vector<reloco::net::socket_address>>
resolve(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::dns::resolver_config &names RELOCO_LIFETIMEBOUND,
        string host, std::uint16_t port,
        optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, names, std::move(host), port, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS
