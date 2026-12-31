// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_client.hpp
 * @brief An HTTP/1.1 client: `http_client` fetches URLs, with connections kept for the next request, redirects and a
 * time limit; `http_client_connection` is one connection, for bodies that are too large for memory.
 *
 * @code
 * const io::tcp_dialer<io::reactor> dialer(r, pool);              // pool: a started blocking_pool, for name lookups
 * const io::http_client client(r, dialer);
 *
 * io::http_request request;
 * request.url = "http://example.org/items?page=2";
 * auto got = co_await client.fetch(request);                      // result<http_response>
 * if (got && got->status() == 200) {
 *   use(got->headers().find("content-type"), got->body());
 * }
 * @endcode
 *
 * A status such as 404 is a response, not an error. In C++17 `http_fetch` does the same with a handler.
 *
 * `tcp_dialer` knows `http` only, and gives `protocol_not_supported` for `https`; `tls_dialer` (`https.hpp`) adds that. A
 * dialer of your own can make other connections. It is a class with
 *
 * @code
 * using reactor_type = ...;
 * using stream = ...;                                             // a stream (stream.hpp) that can be moved until used
 * class operation {                                               // makes one connection at a time
 *   operation(const reactor_type &r, const Dialer &d);
 *   template <typename Handler>                                   // void(result<stream>) noexcept, one pointer large
 *   void start(string_view scheme, string_view host, std::uint16_t port, Handler handler, const cancel_signal &cancel);
 * };
 * @endcode
 */

#include "detail/http_channel.hpp"

#include "../unique_ptr.hpp"
#include "../url.hpp"
#include "async_channel.hpp"
#include "sockets.hpp"

namespace reloco::io {

/** @brief The limits of an HTTP client's connection. */
struct http_connection_options {
  std::size_t max_head{std::size_t{16} * 1024};         ///< Of a response, in bytes; `capacity_exceeded` beyond.
  std::size_t max_request_head{8192};                   ///< The same for a request.
  std::uint64_t max_body{std::uint64_t{16} << 20U};     ///< Of a response; `message_too_large`. See `set_max_body`.
  optional<duration> progress{duration::from_secs(30)}; ///< For a response to come, each piece of a body, each write.
};

/**
 * @brief The client's side of an HTTP connection on @p Stream: `send` a request, `receive` the head of its response,
 * then `read_body` or `read_all`, and again if it is `reusable`. One operation at a time.
 */
template <typename Stream, std::size_t MaxHeaders = 64>
class RELOCO_OWNER http_client_connection : public detail::http_message_io<Stream, MaxHeaders> {
  using base = detail::http_message_io<Stream, MaxHeaders>;
  using typename base::sending;

public:
  using typename base::cancel_signal;
  using typename base::reactor_type;

  /** @brief @p stop ends any operation; it may be left out. */
  explicit http_client_connection(const http_connection_options &options,
                                  optional<const cancel_signal &> stop RELOCO_LIFETIMEBOUND = nullopt) noexcept
      : base(stop.as_ptr()), body_limit_(options.max_body), max_head_(options.max_head),
        max_out_(options.max_request_head) {
    this->progress_limit_ = options.progress;
  }

  /** @brief Allocates its buffers, with room for the longest heads. */
  [[nodiscard]] result<void> open(const reactor_type &r RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  const Stream &s RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) noexcept {
    return this->open_io(r, s, max_head_, max_out_, alloc);
  }

  /** @brief The head of the response, valid until the next one is received. */
  [[nodiscard]] const http::response_head &response() const noexcept RELOCO_LIFETIMEBOUND { return response_; }
  /** @brief The last response is complete, and another request may follow. */
  [[nodiscard]] bool reusable() const noexcept {
    return keep_ && !waiting_ && !this->busy() && !this->broken_ && !this->write_failed_ && this->decoder_.ended() &&
           this->sending_ == sending::nothing && this->in_.has_value() && this->in_->buffered().empty();
  }

  /**
   * @brief Sends a request. @p host is the `Host` header, @p target the path and query; @p headers and @p body are
   * borrowed until the handler runs. `Content-Length` is added; `invalid_argument` if @p headers has it, a
   * `Transfer-Encoding` or a `Host`.
   */
  template <typename Handler>
  void start_send(string_view method, string_view host, string_view target, span<const http::header> headers,
                  span<const std::byte> body RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    this->on_void_ = std::forward<Handler>(handler);
    const auto size = write_head(method, host, target, headers, sending::sized, body.size());
    if (!size) {
      this->fail_void(size.error());
      return;
    }
    this->send(*size, body);
  }
  /** @brief Sends a request whose body follows with `start_write` and `start_finish`: of @p length bytes, or as many as
   * come. */
  template <typename Handler>
  void start_request(string_view method, string_view host, string_view target, span<const http::header> headers,
                     optional<std::uint64_t> length,
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    this->on_void_ = std::forward<Handler>(handler);
    const auto way = base::way_to_send(length, http::version::http_1_1);
    const auto size = write_head(method, host, target, headers, way, length.value_or(0));
    if (!size) {
      this->fail_void(size.error());
      return;
    }
    this->sending_ = way;
    this->left_ = length.value_or(0);
    this->send(*size, {});
  }

  /** @brief Reads the head of the response, past announcements such as `100 Continue`. `connection_reset` if the server
   * has closed the connection instead. */
  template <typename Handler>
  void start_receive(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    this->on_void_ = std::forward<Handler>(handler);
    if (!waiting_) {
      this->fail_void(error::invalid_state);
      return;
    }
    receive_head();
  }

#if RELOCO_HAS_COROUTINES
  // The same with co_await, which gives the result<T>.

  [[nodiscard]] auto send(string_view method RELOCO_LIFETIMEBOUND, string_view host RELOCO_LIFETIMEBOUND,
                          string_view target RELOCO_LIFETIMEBOUND,
                          span<const http::header> headers RELOCO_LIFETIMEBOUND = {},
                          span<const std::byte> body RELOCO_LIFETIMEBOUND = {}) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, [=](http_client_connection &c, auto handler) noexcept {
      c.start_send(method, host, target, headers, body, handler);
    });
  }
  [[nodiscard]] auto begin_request(string_view method RELOCO_LIFETIMEBOUND, string_view host RELOCO_LIFETIMEBOUND,
                                   string_view target RELOCO_LIFETIMEBOUND,
                                   span<const http::header> headers RELOCO_LIFETIMEBOUND = {},
                                   optional<std::uint64_t> length = nullopt) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, [=](http_client_connection &c, auto handler) noexcept {
      c.start_request(method, host, target, headers, length, handler);
    });
  }
  [[nodiscard]] auto write(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(
        *this, [data](http_client_connection &c, auto handler) noexcept { c.start_write(data, handler); });
  }
  [[nodiscard]] auto finish() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this,
                                    [](http_client_connection &c, auto handler) noexcept { c.start_finish(handler); });
  }
  [[nodiscard]] auto receive() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this,
                                    [](http_client_connection &c, auto handler) noexcept { c.start_receive(handler); });
  }
  /** @brief Yields a `span<const std::byte>`, empty at the end. */
  [[nodiscard]] auto read_body() noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<span<const std::byte>>(
        *this, [](http_client_connection &c, auto handler) noexcept { c.start_read_body(handler); });
  }
  [[nodiscard]] auto read_all(vector<std::byte> &into RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(
        *this, [&into](http_client_connection &c, auto handler) noexcept { c.start_read_all(into, handler); });
  }
#endif

private:
  template <typename> friend class http_fetch;
  using base::send;

  [[nodiscard]] result<std::size_t> write_head(string_view method, string_view host, string_view target,
                                               span<const http::header> headers, sending way,
                                               std::uint64_t length) noexcept {
    const http::header_list given(headers);
    if (waiting_ || this->sending_ != sending::nothing || !this->decoder_.ended() || this->broken_ ||
        this->write_failed_ || !keep_) {
      return reloco::unexpected(error::invalid_state);
    }
    if (given.count(string_view("content-length")) != 0 || given.count(string_view("transfer-encoding")) != 0 ||
        given.count(string_view("host")) != 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    http::head_writer w(span<std::byte>(this->out_));
    w.request(method, target).header(string_view("Host"), host);
    for (const http::header &h : headers) {
      w.header(h.name, h.value);
    }
    if (way == sending::chunked) {
      w.header(string_view("Transfer-Encoding"), string_view("chunked"));
    } else if (length != 0 || method == string_view("POST") || method == string_view("PUT") ||
               method == string_view("PATCH")) {
      w.header(string_view("Content-Length"), length);
    }
    const auto head = w.finish();
    if (!head) {
      return reloco::unexpected(head.error());
    }
    closes_ = given.has_token(string_view("connection"), string_view("close"));
    head_only_ = method == string_view("HEAD");
    connects_ = method == string_view("CONNECT");
    this->owes_chunk_end_ = false;
    this->failure_ = nullopt;
    waiting_ = true;
    return head->size();
  }

  void receive_head() noexcept {
    RELOCO_UNSAFE("a connection does not move, and channel_ dies with it, so its handler never runs on a dead one") {
      const detail::pinned_self<http_client_connection> self(this);
      this->channel_->read_head(this->progress_limit_, this->cancel_,
                                [self](const result<detail::http_progress> &p) noexcept { self->got_head(p); });
    }
  }

  void got_head(const result<detail::http_progress> &p) noexcept {
    result<void> r;
    if (!p) {
      r = reloco::unexpected(p.error());
    } else if (!p->has_value()) {
      r = reloco::unexpected(error::connection_reset);
    } else {
      r = take_head(**p);
      if (r && response_.status < 200 && response_.status != 101) {
        receive_head(); // the response is still to come
        return;
      }
    }
    waiting_ = false;
    if (!r) {
      this->broken_ = true;
      this->failure_ = r.error();
    }
    this->end_void(r ? result<detail::http_progress>(detail::http_progress())
                     : result<detail::http_progress>(reloco::unexpected(r.error())));
  }

  [[nodiscard]] result<void> take_head(span<const std::byte> bytes) noexcept {
    const auto head = this->keep_head(bytes);
    if (!head) {
      return reloco::unexpected(head.error());
    }
    RELOCO_UNSAFE("response_ and storage_ view head_, which the next head replaces together with them") {
      const auto response = http::parse_response(*head, this->storage_.as_span());
      if (!response) {
        return reloco::unexpected(response.error());
      }
      response_ = *response;
    }
    const auto framing = http::framing_of(response_, string_view(head_only_ ? "HEAD" : connects_ ? "CONNECT" : "GET"));
    if (!framing) {
      return reloco::unexpected(framing.error());
    }
    this->max_body_ = body_limit_;
    this->expect_body(*framing);
    keep_ = !closes_ && response_.status != 101 && framing->how != http::body_framing::kind::until_closed &&
            http::keeps_alive(response_.version, response_.headers);
    return {};
  }

  RELOCO_UNSAFE("views into head_, as storage_")
  http::response_head response_{};
  std::uint64_t body_limit_;
  std::size_t max_head_;
  std::size_t max_out_;
  bool waiting_{false}; // for a response
  bool head_only_{false};
  bool connects_{false};
  bool closes_{false};
  bool keep_{true};
};

/** @brief What to fetch. Everything is borrowed until the response is there. */
struct RELOCO_POINTER http_request {
  string_view method{"GET"};
  string_view url{}; ///< Absolute. A user name and password in it are not sent.
  /** @brief Besides `Host`, `Content-Length` and `User-Agent`. */
  span<const http::header> headers{};
  span<const std::byte> body{};
  /** @brief Whether it does no harm to send it twice, which allows an old connection that may be closed any moment;
   * nothing: by the method, so not for POST and PATCH. */
  optional<bool> repeatable{};
};

/** @brief A response with its body, which owns its memory. */
class http_response {
public:
  [[nodiscard]] unsigned status() const noexcept { return status_; }
  /** @brief 200 to 299. */
  [[nodiscard]] bool ok() const noexcept { return status_ >= 200 && status_ < 300; }
  [[nodiscard]] http::header_list headers() const noexcept RELOCO_LIFETIMEBOUND {
    return http::header_list(span<const http::header>(headers_));
  }
  [[nodiscard]] span<const std::byte> body() const noexcept RELOCO_LIFETIMEBOUND { return body_; }
  [[nodiscard]] string_view text() const noexcept RELOCO_LIFETIMEBOUND { return string_view::from_bytes(body()); }
  [[nodiscard]] vector<std::byte> take_body() && noexcept { return std::move(body_); }
  /** @brief Where it came from, after redirects. */
  [[nodiscard]] string_view url() const noexcept RELOCO_LIFETIMEBOUND { return url_.view(); }

private:
  template <typename> friend class http_fetch;
  explicit http_response(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : head_(alloc), headers_(alloc), body_(alloc), url_(alloc) {}

  unsigned status_{0};
  vector<std::byte> head_;
  RELOCO_UNSAFE("views into head_, whose bytes do not move when the vector does")
  vector<http::header> headers_;
  vector<std::byte> body_;
  string url_;
};

/** @brief How an `http_client` fetches. */
struct RELOCO_POINTER http_client_options {
  optional<duration> timeout{duration::from_secs(60)}; ///< For everything: lookup, redirects and the whole body.
  std::size_t max_redirects{10};                       ///< `symlink_loop` beyond; 0 gives the redirects themselves.
  std::size_t max_idle{8};                             ///< Connections kept for later.
  duration idle{duration::from_secs(60)};              ///< How long they are used again.
  string_view user_agent{"reloco"};                    ///< Empty for none.
  http_connection_options connection{};
};

namespace detail {

/** @brief A connection with the stream it is on. */
template <typename Stream> struct dialed_connection {
  dialed_connection(Stream s, string o, const http_connection_options &options) noexcept
      : stream(std::move(s)), origin(std::move(o)), http(options) {}
  dialed_connection(const dialed_connection &) = delete;
  dialed_connection &operator=(const dialed_connection &) = delete;
  ~dialed_connection() = default;

  Stream stream;
  string origin; // scheme://host:port
  reloco::instant since{};
  http_client_connection<Stream> http; // destroyed before the stream
};

} // namespace detail

template <typename Dialer> class http_fetch;

/** @brief Fetches URLs over connections that it keeps for the next request (see the file comment). Any number of
 * requests at once; it must outlive them. */
template <typename Dialer> class RELOCO_OWNER http_client {
public:
  using reactor_type = typename Dialer::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;

  http_client(const reactor_type &r RELOCO_LIFETIMEBOUND, const Dialer &dialer RELOCO_LIFETIMEBOUND,
              const http_client_options &options = {},
              allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : reactor_(std::addressof(r)), dialer_(std::addressof(dialer)), options_(options), alloc_(alloc), idle_(alloc) {}
  http_client(const http_client &) = delete;
  http_client &operator=(const http_client &) = delete;
  ~http_client() = default;

  /** @brief Closes the connections that are kept and not in use. */
  void close_idle() const noexcept {
    vector<unique_ptr<connection>> closed(alloc_); // destroyed without the lock
    const guard g(lock_);
    std::swap(closed, idle_);
  }
  [[nodiscard]] std::size_t idle_connections() const noexcept {
    const guard g(lock_);
    return idle_.size();
  }

#if RELOCO_HAS_COROUTINES
  /** @brief `co_await`: a `result<http_response>`. Everything in @p request is borrowed until then. */
  [[nodiscard]] auto
  fetch(const http_request &request RELOCO_LIFETIMEBOUND,
        optional<const cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) const noexcept RELOCO_LIFETIMEBOUND;
#endif

private:
  template <typename> friend class http_fetch;
  using connection = detail::dialed_connection<typename Dialer::stream>;
  using guard = detail::lock_holder<detail::channel_mutex<reactor_type>>;

  [[nodiscard]] const reactor_type &reactor() const noexcept {
    RELOCO_UNSAFE("the constructor's reactor, which outlives this") { return *reactor_; }
  }
  [[nodiscard]] const Dialer &dialer() const noexcept {
    RELOCO_UNSAFE("the constructor's dialer, which outlives this") { return *dialer_; }
  }

  // A connection is closed without the lock: that waits for a callback of it that still runs on another thread.

  /** @brief The connection to @p origin that was used last, if one is kept. */
  [[nodiscard]] unique_ptr<connection> take(string_view origin) const noexcept {
    const reloco::instant now = reactor().now();
    for (;;) {
      unique_ptr<connection> expired;
      const guard g(lock_);
      for (std::size_t i = idle_.size(); i != 0 && !expired;) {
        --i;
        const bool fresh = now.duration_since(idle_[i]->since) < options_.idle;
        if (!fresh || idle_[i]->origin.view() == origin) {
          unique_ptr<connection> found = std::exchange(idle_[i], unique_ptr<connection>());
          (void)idle_.try_erase_at(i);
          if (fresh) {
            return found;
          }
          expired = std::move(found);
        }
      }
      if (!expired) {
        return {};
      }
    }
  }
  void give(unique_ptr<connection> c) const noexcept {
    if (options_.max_idle == 0) {
      return;
    }
    c->since = reactor().now();
    unique_ptr<connection> oldest;
    const guard g(lock_);
    if (idle_.size() >= options_.max_idle) {
      oldest = std::exchange(idle_[0], unique_ptr<connection>());
      (void)idle_.try_erase_at(0);
    }
    (void)idle_.try_push_back(std::move(c)); // or it is closed
  }

  value_ptr<const reactor_type> reactor_;
  value_ptr<const Dialer> dialer_;
  http_client_options options_;
  allocator_ref alloc_;
  RELOCO_UNSAFE("a lock: its own operations synchronize")
  mutable detail::channel_mutex<reactor_type> lock_{};
  RELOCO_UNSAFE("only used under lock_")
  mutable vector<unique_ptr<connection>> idle_;
};

/**
 * @brief Fetches one URL at a time with an `http_client`, and calls a handler with the `result<http_response>`.
 *
 * It follows the redirects 301, 302, 303, 307 and 308, as browsers do: a POST becomes a GET except with the last two.
 * On the way to another server it leaves out `Authorization`, `Cookie` and `Proxy-Authorization`; it never goes from
 * `https` to `http` (`security_violation`).
 */
template <typename Dialer> class http_fetch {
public:
  using reactor_type = typename Dialer::reactor_type;
  using cancel_signal = typename reactor_type::cancel_signal;
  using value_type = http_response;
  using handler_type = inplace_function<void(result<http_response>), RELOCO_IO_HANDLER_CAPACITY>;

  http_fetch(const reactor_type &r RELOCO_LIFETIMEBOUND,
             const http_client<Dialer> &client RELOCO_LIFETIMEBOUND) noexcept
      : client_(std::addressof(client)), url_(client.alloc_), location_(client.alloc_), headers_(client.alloc_),
        response_(client.alloc_), stop_(r), strand_(r), begin_(r, strand_), next_(r, strand_), end_(r, strand_),
        done_(r), dial_(r, client.dialer()) {
    // The handlers reach this operation through a raw pointer, as its members hold them (Rust: Pin + Drop).
    RELOCO_UNSAFE("a fetch does not move, and what holds its handlers dies with it, so they never run on a dead one") {
      const detail::pinned_self<http_fetch> self(this);
      begin_.on_run([self]() noexcept { self->begin(); });
      next_.on_run([self]() noexcept {
        self->release();
        self->go();
      });
      end_.on_run([self]() noexcept { self->wind_up(); });
      done_.on_run([self]() noexcept { self->deliver(); });
      timer_.set_strand(strand_);
      timer_.on_expiry([self]() noexcept {
        self->late_ = true;
        self->stop();
      });
      slot_.set_strand(strand_);
      slot_.on_cancel([self]() noexcept { self->stop(); });
    }
  }
  explicit http_fetch(const http_client<Dialer> &client RELOCO_LIFETIMEBOUND) noexcept
      : http_fetch(client.reactor(), client) {}
  http_fetch(const http_fetch &) = delete;
  http_fetch &operator=(const http_fetch &) = delete;
  ~http_fetch() = default;

  /** @brief Fetches @p request, which is borrowed until @p handler, `void(result<http_response>) noexcept`, runs on the
   * reactor. Not while `busy()`. Ends with `timed_out`, or `operation_canceled` when @p cancel is emitted. */
  template <typename Handler>
  void start(const http_request &request RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>),
             optional<const cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS = nullopt) noexcept {
    static_assert(std::is_nothrow_invocable_v<Handler &, result<http_response>>,
                  "io: the handler must be callable noexcept with result<http_response>");
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    handler_ = std::forward<Handler>(handler);
    begin_with(request, cancel.as_ptr());
  }
  /** @brief Started, and its handler not yet called. */
  [[nodiscard]] bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
  using connection = typename http_client<Dialer>::connection;
  using self_type = detail::pinned_self<http_fetch>;

  void begin_with(const http_request &request RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    request_ = request;
    cancel_ = cancel;
    busy_.store(true, std::memory_order_release);
    (void)begin_.post(); // hands the fields to the strand
  }

  // begin(), next_, the timer, the slot and wind_up() run on the strand. Between them the steps follow each other, each
  // begun by the end of the one before, and share only stop_ with it. A connection is given back only on the strand,
  // not in its own callback: closing the one it replaces would wait there, and two such callbacks for each other.

  void begin() noexcept {
    stop_.reset();
    late_ = false;
    redirects_ = 0;
    method_ = request_.method;
    body_ = request_.body;
    outcome_ = result<void>();
    RELOCO_UNSAFE("as in the constructor; cancel_ is null or the signal start() captured, which outlives this, and the "
                  "slot disconnects when it ends or dies") {
      if (cancel_) {
        if (cancel_->emitted()) {
          fail(error::operation_canceled);
          return;
        }
        slot_.connect(*cancel_);
      }
      if (client_->options_.timeout.has_value()) {
        timer_.start_after(client_->reactor(), *client_->options_.timeout);
      }
      if (auto r = url_.try_assign(request_.url); !r) {
        fail(r.error());
        return;
      }
      if (auto r = collect_headers(); !r) {
        fail(r.error());
        return;
      }
    }
    go();
  }

  /** @brief Ends what is running. On the strand. */
  void stop() noexcept { (void)stop_.emit(); }

  [[nodiscard]] result<void> collect_headers() noexcept {
    headers_.clear();
    RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
      if (const string_view agent = client_->options_.user_agent; !agent.empty()) {
        if (http::header_list(request_.headers).count(string_view("user-agent")) == 0) {
          RELOCO_RETURN_IF_ERROR(headers_.try_push_back(http::header{string_view("User-Agent"), agent}));
        }
      }
    }
    return headers_.try_append(request_.headers);
  }

  /** @brief Requests url_: on a connection that is kept, if there is one and the request may be sent twice. */
  void go() noexcept {
    const auto url = url_view::parse(url_.view());
    if (!url) {
      fail(url.error());
      return;
    }
    const auto port = url->port_or_default();
    if (!port.has_value()) {
      fail(error::protocol_not_supported);
      return;
    }
    port_ = *port;
    if (auto r = name_origin(origin_, *url, *port); !r) {
      fail(r.error());
      return;
    }
    reused_ = false;
    RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
      if (repeatable()) {
        connection_ = client_->take(origin_.view());
        reused_ = static_cast<bool>(connection_);
      }
    }
    if (reused_) {
      send();
    } else {
      dial();
    }
  }

  [[nodiscard]] bool repeatable() const noexcept {
    return request_.repeatable.value_or(method_ != string_view("POST") && method_ != string_view("PATCH"));
  }

  /** @brief Sets @p origin: `scheme://host:port` in lower case, the port always there. */
  [[nodiscard]] static result<void> name_origin(string &origin, const url_view &url, std::uint16_t port) noexcept {
    origin.clear();
    RELOCO_RETURN_IF_ERROR(origin.try_append_all(url.scheme(), string_view("://"), url.host(), string_view(":")));
    array<char, 5> digits{};
    std::size_t at = digits.size();
    for (std::uint32_t left = port; at == digits.size() || left != 0; left /= 10U) {
      --at;
      digits[at] = static_cast<char>('0' + left % 10U);
    }
    RELOCO_RETURN_IF_ERROR(origin.try_append(string_view(span<const char>(digits.as_span()).subspan(at))));
    for (char &c : origin) {
      c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return {};
  }

  void dial() noexcept {
    const auto url = url_view::parse(url_.view());
    connection_ = nullptr;
    reused_ = false;
    RELOCO_UNSAFE("as in the constructor") {
      const self_type self(this);
      dial_.start(
          url->scheme(), url->host(), port_,
          [self](result<typename Dialer::stream> s) noexcept { self->dialed(std::move(s)); }, stop_);
    }
  }

  void dialed(result<typename Dialer::stream> &&s) noexcept {
    if (!s) {
      fail(s.error());
      return;
    }
    RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
      auto origin = origin_.try_clone();
      if (!origin) {
        fail(origin.error());
        return;
      }
      auto made = unique_ptr<connection>::try_allocate(client_->alloc_, std::move(*s), std::move(*origin),
                                                       client_->options_.connection);
      if (!made) {
        fail(made.error());
        return;
      }
      connection_ = std::move(*made);
      if (auto r = connection_->http.open(client_->reactor(), connection_->stream, client_->alloc_); !r) {
        fail(r.error());
        return;
      }
    }
    send();
  }

  void send() noexcept {
    const auto url = url_view::parse(url_.view());
    connection_->http.cancel_ = std::addressof(stop_); // until it is given back
    RELOCO_UNSAFE("as in the constructor; connection_ dies with this, or is given back when nothing runs on it") {
      const self_type self(this);
      string_view target = url->path_and_query();
      if (target.empty() || target[0] != '/') { // the path must not be empty
        if (auto r = location_.try_assign(string_view("/")); !r) {
          fail(r.error());
          return;
        }
        if (auto r = location_.try_append(target); !r) {
          fail(r.error());
          return;
        }
        target = location_.view();
      }
      connection_->http.start_send(method_, url->host_and_port(), target, span<const http::header>(headers_), body_,
                                   [self](result<void> r) noexcept { self->sent(r); });
    }
  }

  void sent(result<void> r) noexcept {
    if (!r && !connection_->http.waiting_) { // not a valid request
      fail(r.error());
      return;
    }
    // Even if not all was sent: a server that refuses a body answers before it closes.
    unsent_ = r;
    RELOCO_UNSAFE("as in send()") {
      const self_type self(this);
      connection_->http.start_receive([self](result<void> got) noexcept { self->received(got); });
    }
  }

  void received(result<void> r) noexcept {
    if (!r) {
      if (reused_ && !stop_.emitted()) {
        dial(); // the server had closed it, as it may at any time
      } else {
        fail(!unsent_ ? unsent_.error() : r.error());
      }
      return;
    }
    const unsigned status = connection_->http.response().status;
    const bool redirect = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    RELOCO_UNSAFE("as in send(); client_ is the constructor's client") {
      follow_ = redirect && client_->options_.max_redirects != 0 &&
                connection_->http.response().headers.count(string_view("location")) == 1;
      const self_type self(this);
      response_.body_.clear();
      connection_->http.start_read_all(response_.body_, [self](result<void> got) noexcept { self->complete(got); });
    }
  }

  void complete(result<void> r) noexcept {
    if (follow_ && (r || !stop_.emitted())) { // whether its body made sense is not important
      if (auto next = redirect(); !next) {
        fail(next.error());
        return;
      }
      (void)next_.post();
      return;
    }
    if (!r) {
      fail(r.error());
      return;
    }
    if (auto kept = keep_response(); !kept) {
      fail(kept.error());
      return;
    }
    (void)end_.post(); // nothing of *this after this line
  }

  /** @brief Sets url_, method_, body_ and headers_ for where the response points to. */
  [[nodiscard]] result<void> redirect() noexcept {
    RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
      if (redirects_ == client_->options_.max_redirects) {
        return reloco::unexpected(error::symlink_loop);
      }
      ++redirects_;
      const http::response_head &response = connection_->http.response();
      const auto from = url_view::parse(url_.view());
      auto next = resolve_url(*from, *response.headers.find(string_view("location")), client_->alloc_);
      if (!next) {
        return reloco::unexpected(next.error());
      }
      const auto to = url_view::parse(next->view());
      if (!to) {
        return reloco::unexpected(to.error());
      }
      if (from->is_scheme(string_view("https")) && !to->is_scheme(string_view("https"))) {
        return reloco::unexpected(error::security_violation);
      }
      const bool elsewhere = !to->is_scheme(from->scheme()) || !to->host().eq_ignore_ascii_case(from->host()) ||
                             to->port_or_default() != from->port_or_default();
      const bool to_get = (response.status == 303 && method_ != string_view("HEAD")) ||
                          ((response.status == 301 || response.status == 302) && method_ == string_view("POST"));
      if (to_get) {
        method_ = string_view("GET");
        body_ = {};
      }
      headers_.retain([&](const http::header &h) noexcept {
        const auto is = [&h](const char *name) noexcept { return h.name.eq_ignore_ascii_case(string_view(name)); };
        return !(elsewhere && (is("authorization") || is("cookie") || is("proxy-authorization"))) &&
               !(to_get && (is("content-type") || is("content-encoding") || is("content-language")));
      });
      url_ = std::move(*next);
      return {};
    }
  }

  /** @brief Takes the head from the connection. */
  [[nodiscard]] result<void> keep_response() noexcept {
    const http::response_head &head = connection_->http.response();
    response_.status_ = head.status;
    response_.headers_.clear();
    RELOCO_UNSAFE("the views stay valid: the bytes they refer to do not move when the vector is moved below") {
      RELOCO_RETURN_IF_ERROR(response_.headers_.try_append(head.headers.all()));
      response_.head_ = std::exchange(connection_->http.head_, vector<std::byte>(client_->alloc_));
    }
    RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
      response_.url_ = std::exchange(url_, string(client_->alloc_));
    }
    return {};
  }

  /** @brief Gives the connection back, or closes it. */
  void release() noexcept {
    if (connection_ && connection_->http.reusable()) {
      connection_->http.cancel_ = nullptr;
      RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
        client_->give(std::move(connection_));
      }
    }
    connection_ = nullptr;
  }

  void fail(error e) noexcept {
    outcome_ = reloco::unexpected(e);
    connection_ = nullptr;
    (void)end_.post(); // nothing of *this after this line
  }

  /** @brief On the strand: the timer and the slot do not run after this. */
  void wind_up() noexcept {
    (void)timer_.cancel();
    (void)slot_.disconnect();
    release();
    if (late_ && !outcome_ && outcome_.error() == error::operation_canceled) {
      outcome_ = reloco::unexpected(error::timed_out);
    }
    (void)done_.post(); // nothing of *this after this line
  }

  /** @brief Not on the strand, so that the handler may destroy this. Nothing of *this is touched after it is called. */
  void deliver() noexcept {
    handler_type handler = std::exchange(handler_, handler_type{});
    const result<void> outcome = outcome_;
    RELOCO_UNSAFE("client_ is the constructor's client, which outlives this") {
      http_response response = std::exchange(response_, http_response(client_->alloc_));
      busy_.store(false, std::memory_order_release);
      if (outcome) {
        handler(result<http_response>(std::move(response)));
      } else {
        handler(result<http_response>(reloco::unexpected(outcome.error())));
      }
    }
  }

  value_ptr<const http_client<Dialer>> client_;
  http_request request_{};
  handler_type handler_{};
  value_ptr<const cancel_signal> cancel_{};
  string_view method_{};
  span<const std::byte> body_{};
  string url_;
  string origin_{};
  string location_;
  vector<http::header> headers_;
  http_response response_;
  result<void> outcome_{};
  result<void> unsent_{};
  std::size_t redirects_{0};
  std::uint16_t port_{0};
  bool reused_{false};
  bool follow_{false};
  bool late_{false};
  std::atomic<bool> busy_{false};
  cancel_signal stop_;                   // destroyed after what waits for it
  typename reactor_type::strand strand_; // destroyed after everything that runs on it
  typename reactor_type::completion begin_;
  typename reactor_type::completion next_; // after a redirect
  typename reactor_type::completion end_;
  typename reactor_type::completion done_;
  typename reactor_type::timer timer_{};
  typename reactor_type::cancel_slot slot_{};
  typename Dialer::operation dial_;
  unique_ptr<connection> connection_{}; // destroyed first
  typename reactor_type::strand_closer closer_{strand_}; // destroyed first: the callbacks use several members
};

} // namespace reloco::io

#if RELOCO_IO_HAS_SOCKETS

namespace reloco::io {

/** @brief A connected TCP socket as a stream that owns it. */
template <typename Reactor> class tcp_transport {
  using view = socket_stream<Reactor, reloco::net::tcp_stream>;

public:
  using reactor_type = Reactor;
  using read_operation = typename view::read_operation;
  using write_operation = typename view::write_operation;
  using finish_operation = typename view::finish_operation;
  using cancel_ref = typename view::cancel_ref;

  explicit tcp_transport(reloco::net::tcp_stream s) noexcept : socket_(std::move(s)) {}
  [[nodiscard]] const reloco::net::tcp_stream &socket() const noexcept RELOCO_LIFETIMEBOUND { return socket_; }

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    view(socket_).start_read(op, buf, std::forward<Handler>(handler), cancel);
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    view(socket_).start_write(op, data, std::forward<Handler>(handler), cancel);
  }
  template <typename Handler>
  void start_finish(finish_operation &op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                    cancel_ref cancel) const noexcept {
    view(socket_).start_finish(op, std::forward<Handler>(handler), cancel);
  }

private:
  reloco::net::tcp_stream socket_;
};

/** @brief Connects an `http_client` over TCP, for `http` URLs. It looks names up as `host_connector` does: on a
 * `blocking_pool`, or with DNS by a `net::dns::resolver_config` (`dns.hpp`). It borrows both. What a lookup needs is
 * from the allocator. */
template <typename Reactor, typename Source = blocking_pool> class RELOCO_POINTER tcp_dialer {
public:
  using reactor_type = Reactor;
  using stream = tcp_transport<Reactor>;
  using cancel_signal = typename Reactor::cancel_signal;

  tcp_dialer(const Reactor &, const Source &names RELOCO_LIFETIMEBOUND,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : names_(std::addressof(names)), alloc_(alloc) {}

  class operation {
  public:
    operation(const Reactor &r RELOCO_LIFETIMEBOUND, const tcp_dialer &d RELOCO_LIFETIMEBOUND) noexcept
        : alloc_(d.alloc_), refuse_(r), connect_(r, d.names()) {}

    template <typename Handler>
    void start(string_view scheme, string_view host, std::uint16_t port,
               Handler handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
               const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
      if (!scheme.eq_ignore_ascii_case(string_view("http"))) {
        refuse(handler, error::protocol_not_supported);
        return;
      }
      auto name = string::try_allocate(alloc_, host);
      if (!name) {
        refuse(handler, name.error());
        return;
      }
      connect_.start(
          std::move(*name), port,
          [handler](result<reloco::net::tcp_stream> s) noexcept {
            if (!s) {
              handler(result<stream>(reloco::unexpected(s.error())));
              return;
            }
            (void)s->set_nodelay(true); // requests are written whole
            handler(result<stream>(stream(std::move(*s))));
          },
          cancel);
    }

  private:
    template <typename Handler> void refuse(Handler handler, error e) noexcept {
      refuse_.start(reloco::unexpected(e),
                    [handler](result<void> r) noexcept { handler(result<stream>(reloco::unexpected(r.error()))); });
    }

    allocator_ref alloc_;
    detail::post_operation<Reactor> refuse_;
    host_connector<Reactor, Source> connect_;
  };

private:
  [[nodiscard]] const Source &names() const noexcept {
    RELOCO_UNSAFE("the constructor's, which outlives this") { return *names_; }
  }
  value_ptr<const Source> names_;
  allocator_ref alloc_;
};

} // namespace reloco::io

#endif // RELOCO_IO_HAS_SOCKETS

namespace reloco {
template <typename Stream, std::size_t MaxHeaders>
struct RELOCO_UNSAFE("as http_server_connection")
    is_send<io::http_client_connection<Stream, MaxHeaders>> : is_send<io::detail::http_channel<Stream>> {};
template <typename Dialer>
struct RELOCO_UNSAFE("borrows of the reactor and the dialer, both Sync, and connections that are only used under lock_")
    is_send<io::http_client<Dialer>> : is_sync<typename Dialer::reactor_type> {};
template <typename Dialer>
struct RELOCO_UNSAFE("shared access uses the kept connections only under lock_")
    is_sync<io::http_client<Dialer>> : is_sync<typename Dialer::reactor_type> {};
template <typename Dialer>
struct RELOCO_UNSAFE(
    "its steps run one after the other, each begun by the end of the last one, and what may come at any "
    "time runs on its strand and shares only a signal; the handler is Send (start requires it)")
    is_send<io::http_fetch<Dialer>> : is_sync<typename Dialer::reactor_type> {};
#if RELOCO_IO_HAS_SOCKETS
template <typename Reactor>
struct RELOCO_UNSAFE("a socket, whose const functions may be called from any thread")
    is_sync<io::tcp_transport<Reactor>> : std::true_type {};
#endif
} // namespace reloco

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail {
/** @brief Starts an `http_fetch`, for its awaiter. */
struct RELOCO_POINTER start_fetch {
  http_request request;
  template <typename Operation, typename Handler>
  void operator()(Operation &op, Handler handler,
                  value_ptr<const typename Operation::cancel_signal> cancel) const noexcept
      RELOCO_LIFETIME_CAPTURE_BY(op) {
    using cancel_ref = optional<const typename Operation::cancel_signal &>;
    RELOCO_UNSAFE("cancel is null or the signal fetch() took by lifetimebound reference, which outlives the awaiter") {
      op.start(request, handler, cancel ? cancel_ref(*cancel) : cancel_ref());
    }
  }
};
} // namespace detail

template <typename Dialer>
auto http_client<Dialer>::fetch(const http_request &request, optional<const cancel_signal &> cancel) const noexcept {
  return detail::operation_awaiter<reactor_type, http_fetch<Dialer>, detail::start_fetch>(
      reactor(), *this, detail::start_fetch{request}, cancel.as_ptr());
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
