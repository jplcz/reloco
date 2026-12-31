// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file http_files.hpp
 * @brief Files over HTTP: a server that sends them, whole, in parts or not again (`http_files`, `http_file_sender`),
 * and downloads that go on where they were cut off (`http_download`).
 *
 * @code
 * auto root = posix::confined_directory::open(path);                  // no request leads out of it
 * io::blocking_pool pool;
 * (void)pool.start(4);
 * io::http_files site(r, pool, *root);
 * RELOCO_CO_TRY(routes.add("GET", "/static/" "*path", [&site](auto &c, const http::path_params &p) { return
 *     site.serve(c, p.find("path").value_or("")); }));
 *
 * // A file that you opened yourself, in C++17:
 * io::http_file_sender<connection> sender(r, pool, buffer);
 * sender.start(c, file, headers, [](result<void> r) noexcept { ... });
 * @endcode
 *
 * They answer `If-None-Match`, `If-Modified-Since`, `Range` and so on, as `http_range.hpp` says, with an `ETag` made of
 * the file's size and time. Names are taken as they are: percent escapes are decoded, a directory stands for the
 * `index` in it, there are no listings, and names that begin with a point are not found unless the options say so.
 * The file system is only used on the threads of the pool.
 */

#include "../array.hpp"
#include "../civil_time.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../http_range.hpp"
#include "../inplace_function.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../url.hpp"
#include "../value_ptr.hpp"
#include "blocking_pool.hpp"
#include "file.hpp"
#include "http_client.hpp"
#include "http_server.hpp"

#if RELOCO_IO_HAS_POSIX
#include "../posix/confined_directory.hpp"
#endif

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#if RELOCO_IO_HAS_FILES

namespace reloco::io {

/** @brief An open file, with what HTTP tells about it. */
class RELOCO_OWNER http_file {
public:
  /** @brief Takes @p f. Blocks for a moment. `is_a_directory` or `invalid_argument` if it is no ordinary file. */
  [[nodiscard]] static result<http_file> from(file f) noexcept {
    std::int64_t seconds = 0;
    std::uint32_t nanos = 0;
    std::uint64_t size = 0;
#if RELOCO_IO_HAS_IOCP
    const auto length = f.size();
    if (!length) {
      return reloco::unexpected(length.error());
    }
    size = *length;
    RELOCO_UNSAFE("written is a live local that the call fills") {
      FILETIME written{};
      if (::GetFileTime(f.borrow(), nullptr, nullptr, &written) == FALSE) {
        return reloco::unexpected(reloco::windows::from_code(::GetLastError()));
      }
      const std::uint64_t ticks = std::uint64_t{written.dwHighDateTime} << 32U | written.dwLowDateTime; // since 1601
      seconds = static_cast<std::int64_t>(ticks / 10'000'000U) - 11'644'473'600;
      nanos = static_cast<std::uint32_t>(ticks % 10'000'000U) * 100U;
    }
#else
    const auto known = f.borrow().metadata();
    if (!known) {
      return reloco::unexpected(known.error());
    }
    if (known->kind != file_kind::regular) {
      return reloco::unexpected(known->kind == file_kind::directory ? error::is_a_directory : error::invalid_argument);
    }
    size = known->size;
    seconds = known->modified_seconds;
    nanos = known->modified_nanoseconds;
#endif
    const auto modified = civil_time::from_unix(seconds, nanos);
    if (!modified) {
      return reloco::unexpected(modified.error());
    }
    return http_file(std::move(f), size, *modified);
  }

  [[nodiscard]] const file &content() const noexcept RELOCO_LIFETIMEBOUND { return file_; }
  [[nodiscard]] http::file_facts facts() const noexcept RELOCO_LIFETIMEBOUND {
    return {size_, optional<civil_time>(modified_), tag_.view()};
  }

private:
  http_file(file f, std::uint64_t size, civil_time modified) noexcept
      : file_(std::move(f)), size_(size), modified_(modified), tag_(http::etag_of(size, modified)) {}

  file file_;
  std::uint64_t size_;
  civil_time modified_;
  http::etag_text tag_;
};

/**
 * @brief Answers a request with a file, one at a time: reads a piece on a thread of the pool, sends it, and so on.
 * Destroying it while it sends leaves the connection unusable.
 */
template <typename Connection> class RELOCO_POINTER http_file_sender {
public:
  using reactor_type = typename Connection::reactor_type;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;
  static constexpr std::size_t max_headers = 4; ///< Of the caller's own.

  /** @brief Reads through @p buffer: 16 to 64 KiB are good. */
  http_file_sender(const reactor_type &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                   span<std::byte> buffer RELOCO_LIFETIMEBOUND) noexcept
      : buffer_(buffer), read_(r, pool) {}
  http_file_sender(const http_file_sender &) = delete;
  http_file_sender &operator=(const http_file_sender &) = delete;
  ~http_file_sender() { abandon(); }

  /**
   * @brief Answers the request that @p c is at. @p headers, such as `Content-Type` and `Cache-Control`, are added to
   * those that this makes: `ETag`, `Last-Modified`, `Accept-Ranges` and `Content-Range`. The connection and the file
   * are borrowed until the handler runs. `io_error` if the file became shorter meanwhile; the connection then ends, as
   * the client could not tell otherwise.
   */
  template <typename Handler>
  void start(Connection &c RELOCO_LIFETIME_CAPTURE_BY_THIS, const http_file &f RELOCO_LIFETIME_CAPTURE_BY_THIS,
             span<const http::header> headers,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    RELOCO_ASSERT(!busy_, "io: a file sender sends one file at a time");
    busy_ = true;
    connection_ = std::addressof(c);
    file_ = std::addressof(f);
    handler_ = std::forward<Handler>(handler);
    const http::file_facts facts = f.facts();
    const http::file_answer a = http::answer_for(c.request(), facts);
    offset_ = a.bytes.offset;
    left_ = c.request().method == string_view("HEAD") ? 0 : a.bytes.length;
    const auto tag = facts.etag;
    const auto modified = facts.modified.has_value() ? facts.modified->to_http_date() : civil_text{};
    const auto part = http::content_range_for(a, facts.size);
    array<http::header, max_headers + 4> all{};
    std::size_t n = 0;
    auto add = [&all, &n](string_view name, string_view value) noexcept {
      if (!value.empty()) {
        all[n] = http::header{name, value};
        ++n;
      }
    };
    add("ETag", tag);
    add("Last-Modified", modified.view());
    if (a.status == 200 || a.status == 206) {
      add("Accept-Ranges", "bytes");
    }
    if (a.status == 206 || a.status == 416) {
      add("Content-Range", part.view());
    }
    if (headers.size() > max_headers) {
      begin(500, {}, 0, false);
      return;
    }
    for (const http::header &h : headers) {
      add(h.name, h.value);
    }
    begin(a.status, all.as_span().first(n), a.bytes.length, a.status == 200 || a.status == 206);
  }

#if RELOCO_HAS_COROUTINES
  /** @brief `co_await`: the same, which gives the `result<void>`. */
  [[nodiscard]] auto send(Connection &c RELOCO_LIFETIMEBOUND, const http_file &f RELOCO_LIFETIMEBOUND,
                          span<const http::header> headers RELOCO_LIFETIMEBOUND = {}) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(
        *this, [&c, &f, headers](http_file_sender &s, auto handler) noexcept { s.start(c, f, headers, handler); });
  }
#endif

  /** @brief Stops everything; the handler does not run any more. */
  void abandon() noexcept {
    if (std::exchange(busy_, false)) {
      RELOCO_UNSAFE("connection_ is what start() was given, borrowed until the handler runs") {
        connection_->abandon();
      }
    }
  }

private:
  using self_type = detail::pinned_self<http_file_sender>;

  void begin(unsigned status, span<const http::header> headers, std::uint64_t length, bool with_body) noexcept {
    RELOCO_UNSAFE("a sender does not move, and stops what it started when it dies; connection_ is borrowed") {
      const self_type self(this);
      const auto went = [self](result<void> r) noexcept { self->step(r); };
      if (with_body) {
        connection_->start_response(status, headers, length, went);
      } else {
        connection_->start_respond(status, headers, {}, [self](result<void> r) noexcept { self->end(r); });
      }
    }
  }
  /** @brief Reads the next piece, or finishes. */
  void step(result<void> r) noexcept {
    if (!r) {
      end(r);
      return;
    }
    RELOCO_UNSAFE("as in begin(), also for file_") {
      const self_type self(this);
      if (left_ == 0) {
        connection_->start_finish([self](result<void> done) noexcept { self->end(done); });
        return;
      }
      const auto most = left_ < buffer_.size() ? static_cast<std::size_t>(left_) : buffer_.size();
      async_read_at(read_, file_->content(), offset_, buffer_.first(most),
                    [self](result<std::size_t> n) noexcept { self->got(n); });
    }
  }
  void got(result<std::size_t> n) noexcept {
    if (!n || *n == 0 || *n > left_) {
      end(reloco::unexpected(n ? error::io_error : n.error()));
      return;
    }
    offset_ += *n;
    left_ -= *n;
    RELOCO_UNSAFE("as in begin()") {
      const self_type self(this);
      connection_->start_write(span<const std::byte>(buffer_).first(*n),
                               [self](result<void> r) noexcept { self->step(r); });
    }
  }
  /** @brief Nothing of *this is touched after the handler is called. */
  void end(result<void> r) noexcept {
    busy_ = false;
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(r);
  }

  value_ptr<Connection> connection_{};
  value_ptr<const http_file> file_{};
  span<std::byte> buffer_;
  std::uint64_t offset_{0};
  std::uint64_t left_{0};
  handler_type handler_{};
  bool busy_{false};
  read_at_operation<reactor_type> read_; // destroyed first
};

/** @brief How a download stands: keep it to go on after an error. */
struct http_download_state {
  std::uint64_t size{0};           ///< The bytes that are in the file.
  optional<std::uint64_t> total{}; ///< Those there will be, if the server said so.
  unsigned status{0};              ///< Of the last response.
  bool complete{false};            ///< All is there.
  array<char, 128> validator{};    ///< The server's name for this version of it: the `ETag`, or its date.
  std::size_t validator_size{0};   ///< 0: it has none, and a download starts over.

  [[nodiscard]] string_view version() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(validator.as_span().first(validator_size));
  }
};

/**
 * @brief Gets something over HTTP and writes it to a file. After an error, `start` it again on another connection with
 * the same state: it asks for the rest, if the server still has the same version, and starts over if not.
 *
 * @code
 * io::http_download_state state;                               // where the last one stopped, for one that goes on
 * io::http_download<stream> get(r, pool);
 * get.start(connection, "example.com", "/big.iso", file, state, [](result<void> r) noexcept { ... });
 * @endcode
 *
 * `state.status` is what the server answered. Whatever is not a success is `not_found` (404 and 410),
 * `permission_denied` (401 and 403) or `protocol_error`, and nothing is written. The limit of the connection's bodies
 * (`max_body`) does not count here; @p most is the one for the file: `file_too_large`.
 */
template <typename Stream, std::size_t MaxHeaders = 64> class RELOCO_POINTER http_download {
public:
  using connection = http_client_connection<Stream, MaxHeaders>;
  using reactor_type = typename Stream::reactor_type;
  using handler_type = inplace_function<void(result<void>), RELOCO_IO_HANDLER_CAPACITY>;

  http_download(const reactor_type &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                std::uint64_t most = UINT64_MAX) noexcept
      : most_(most), write_(r, pool), resize_(r, pool) {}
  http_download(const http_download &) = delete;
  http_download &operator=(const http_download &) = delete;
  ~http_download() { abandon(); }

  /** @brief Downloads @p target of @p host over @p c into @p to. Everything is borrowed until the handler runs. */
  template <typename Handler>
  void start(connection &c RELOCO_LIFETIME_CAPTURE_BY_THIS, string_view host, string_view target,
             const file &to RELOCO_LIFETIME_CAPTURE_BY_THIS, http_download_state &state RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<reactor_type>)) noexcept {
    RELOCO_ASSERT(!busy_, "io: one download at a time");
    busy_ = true;
    connection_ = std::addressof(c);
    file_ = std::addressof(to);
    state_ = std::addressof(state);
    handler_ = std::forward<Handler>(handler);
    if (state.validator_size == 0) {
      state.size = 0; // the rest of another version would not fit
    }
    state.complete = false;
    http::content_range_text range;
    range.put("bytes=");
    range.number(state.size, 10);
    range.put('-');
    // Ranges are those of the bytes as they are, so nothing may be compressed on the way.
    const array<http::header, 3> headers{
        {{"Accept-Encoding", "identity"}, {"Range", range.view()}, {"If-Range", state.version()}}};
    RELOCO_UNSAFE("a download does not move, and stops what it started when it dies") {
      const self_type self(this);
      c.start_send("GET", host, target, headers.as_span().first(state.size == 0 ? 1U : 3U), {},
                   [self](result<void> r) noexcept { self->asked(r); });
    }
  }

#if RELOCO_HAS_COROUTINES
  /** @brief `co_await`: the same, which gives the `result<void>`. */
  [[nodiscard]] auto get(connection &c RELOCO_LIFETIMEBOUND, string_view host RELOCO_LIFETIMEBOUND,
                         string_view target RELOCO_LIFETIMEBOUND, const file &to RELOCO_LIFETIMEBOUND,
                         http_download_state &state RELOCO_LIFETIMEBOUND) noexcept RELOCO_LIFETIMEBOUND {
    return detail::await_http<void>(*this, [&c, host, target, &to, &state](http_download &d, auto handler) noexcept {
      d.start(c, host, target, to, state, handler);
    });
  }
#endif

  /** @brief Stops everything; the handler does not run any more. */
  void abandon() noexcept {
    if (std::exchange(busy_, false)) {
      RELOCO_UNSAFE("connection_ is what start() was given, borrowed until the handler runs") {
        connection_->abandon();
      }
    }
  }

private:
  using self_type = detail::pinned_self<http_download>;

  void asked(result<void> r) noexcept {
    if (!r) {
      end(r);
      return;
    }
    RELOCO_UNSAFE("as in start(); connection_ is borrowed") {
      const self_type self(this);
      connection_->start_receive([self](result<void> got) noexcept { self->answered(got); });
    }
  }
  void answered(result<void> r) noexcept {
    if (!r) {
      end(r);
      return;
    }
    RELOCO_UNSAFE("connection_, file_ and state_ are what start() was given, borrowed until the handler runs") {
      const http::response_head &head = connection_->response();
      http_download_state &s = *state_;
      s.status = head.status;
      connection_->set_max_body(UINT64_MAX);
      if (head.status == 206) {
        const auto value = head.headers.find("content-range");
        const auto part = http::parse_content_range(value.value_or(string_view()));
        if (!part || !part->bytes.has_value() || part->bytes->offset != s.size || s.size == 0) {
          end(reloco::unexpected(error::protocol_error));
          return;
        }
        if (part->size.has_value()) {
          s.total = part->size;
        }
        read();
        return;
      }
      if (head.status == 416 && s.size != 0) { // was it all there already?
        const auto part = http::parse_content_range(head.headers.find("content-range").value_or(string_view()));
        if (part && part->size.has_value() && *part->size == s.size) {
          s.total = part->size;
          s.complete = true;
          end({});
          return;
        }
        s.validator_size = 0;
      }
      if (head.status != 200) {
        end(reloco::unexpected(head.status == 404 || head.status == 410   ? error::not_found
                               : head.status == 401 || head.status == 403 ? error::permission_denied
                                                                          : error::protocol_error));
        return;
      }
      s.size = 0;
      s.total = http::detail::range::digits(head.headers.find("content-length").value_or(string_view()));
      keep_version(head.headers);
      const self_type self(this);
      async_set_file_size(resize_, *file_, 0, [self](result<void> cut) noexcept {
        if (!cut) {
          self->end(cut);
        } else {
          self->read();
        }
      });
    }
  }
  /** @brief Only what `If-Range` takes: a strong tag, or else a date. */
  void keep_version(const http::header_list &headers) noexcept {
    RELOCO_UNSAFE("state_ is borrowed until the handler runs") {
      auto version = headers.find("etag");
      if (!version.has_value() || version->starts_with("W/")) {
        version = headers.find("last-modified");
      }
      const string_view text = version.value_or(string_view());
      const bool fits = text.size() <= state_->validator.size();
      state_->validator_size = fits ? text.size() : 0;
      if (fits) {
        state_->validator.as_span().first(text.size()).copy_from(text);
      }
    }
  }
  void read() noexcept {
    RELOCO_UNSAFE("as in start(); connection_ is borrowed") {
      const self_type self(this);
      connection_->start_read_body([self](result<span<const std::byte>> part) noexcept { self->got(part); });
    }
  }
  void got(const result<span<const std::byte>> &part) noexcept {
    if (!part) {
      end(reloco::unexpected(part.error()));
      return;
    }
    RELOCO_UNSAFE("as in answered(); the piece is valid until the connection reads again") {
      http_download_state &s = *state_;
      if (part->empty()) {
        s.complete = !s.total.has_value() || *s.total == s.size;
        end(s.complete ? result<void>() : reloco::unexpected(error::protocol_error));
        return;
      }
      if (s.size > most_ || part->size() > most_ - s.size) {
        end(reloco::unexpected(error::file_too_large));
        return;
      }
      const self_type self(this);
      async_write_at(write_, *file_, s.size, *part, [self](result<std::size_t> n) noexcept { self->wrote(n); });
    }
  }
  void wrote(result<std::size_t> n) noexcept {
    if (!n) {
      end(reloco::unexpected(n.error()));
      return;
    }
    RELOCO_UNSAFE("state_ is borrowed until the handler runs") { state_->size += *n; }
    read();
  }
  /** @brief Nothing of *this is touched after the handler is called. */
  void end(result<void> r) noexcept {
    busy_ = false;
    handler_type handler = std::exchange(handler_, handler_type{});
    handler(r);
  }

  value_ptr<connection> connection_{};
  value_ptr<const file> file_{};
  value_ptr<http_download_state> state_{};
  std::uint64_t most_;
  handler_type handler_{};
  bool busy_{false};
  write_at_operation<reactor_type> write_; // destroyed first
  set_file_size_operation<reactor_type> resize_;
};

} // namespace reloco::io

namespace reloco {
template <typename Connection>
struct RELOCO_UNSAFE("its steps run one after another, each begun by the one before; the handler is Send, and what it "
                     "borrows is used by one step at a time")
    is_send<io::http_file_sender<Connection>> : is_send<Connection> {};
template <typename Stream, std::size_t MaxHeaders>
struct RELOCO_UNSAFE("as http_file_sender")
    is_send<io::http_download<Stream, MaxHeaders>> : is_send<io::http_client_connection<Stream, MaxHeaders>> {};
} // namespace reloco

#if RELOCO_IO_HAS_POSIX && RELOCO_HAS_COROUTINES && RELOCO_IO_HAS_SOCKETS

namespace reloco::io {

/** @brief How `http_files` answers. The texts are borrowed, usually literals. */
struct RELOCO_POINTER http_files_options {
  string_view index{"index.html"};            ///< Sent for a directory; empty: those are not found.
  string_view cache_control{};                ///< Of every file, such as `max-age=3600`; empty for none.
  bool hidden{false};                         ///< Also files and directories whose names begin with a point.
  std::size_t buffer{std::size_t{64} * 1024}; ///< Allocated for each request.
};

/** @brief Serves the files below a directory (see the file comment). One serves any number of connections. */
template <typename Reactor> class RELOCO_POINTER http_files {
public:
  using task_type = reloco::task<void, !handlers_cross_threads<Reactor>>;

  http_files(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
             const posix::confined_directory &root RELOCO_LIFETIMEBOUND, const http_files_options &options = {},
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept
      : reactor_(std::addressof(r)), pool_(std::addressof(pool)), root_(std::addressof(root)), options_(options),
        alloc_(alloc) {}

  /** @brief Answers the request that @p c is at with the file at @p path, which is still percent-encoded and may begin
   * with `/`. For GET and HEAD; others get 405. */
  template <typename Connection> task_type serve(Connection &c, string_view path) const {
    const http::request_head &q = c.request();
    if (q.method != string_view("GET") && q.method != string_view("HEAD")) {
      const array<http::header, 1> allow{{{"Allow", "GET, HEAD"}}};
      co_await co_await c.respond(405, allow.as_span());
      co_return;
    }
    auto name = decoded(path);
    if (!name) {
      co_await co_await c.respond(name.error() == error::allocation_failed ? 500U : 404U);
      co_return;
    }
    RELOCO_UNSAFE("the constructor's reactor, pool and directory, which outlive this") {
      auto found = co_await run_blocking(*reactor_, *pool_, [&root = *root_, &options = options_, &name]() noexcept {
        return find(root, options, *name);
      });
      if (!found) {
        co_await co_await c.respond(status_of(found.error()));
        co_return;
      }
      if (!found->has_value()) {
        co_await co_await redirect(c);
        co_return;
      }
      auto buffer = vector<std::byte>::try_allocate_sized(alloc_, options_.buffer);
      if (!buffer) {
        co_await result<void>(reloco::unexpected(buffer.error()));
      }
      const array<http::header, 2> headers{
          {{"Content-Type", http::media_type_of(name->view())}, {"Cache-Control", options_.cache_control}}};
      http_file_sender<Connection> sender(*reactor_, *pool_, span<std::byte>(*buffer));
      co_await co_await sender.send(c, **found, headers.as_span());
    }
  }
  /** @brief The same for the path of the request, as a handler of `serve_http`. */
  template <typename Connection> task_type operator()(Connection &c) const {
    co_await co_await serve(c, http::path_of(c.request().target));
  }

private:
  /** @brief The name below the root; `not_found` for one that is not to be served. */
  [[nodiscard]] result<string> decoded(string_view path) const noexcept {
    auto name = percent_decode(path, alloc_);
    if (!name) {
      return name;
    }
    const string_view text = name->view();
    bool begins = true;
    for (const char c : text) {
      if (c == '\0' || (begins && c == '.' && !options_.hidden)) {
        return reloco::unexpected(error::not_found);
      }
      begins = c == '/';
    }
    std::size_t slashes = 0;
    while (slashes < text.size() && text[slashes] == '/') {
      ++slashes;
    }
    auto below = string::try_allocate(alloc_, slashes == text.size() ? string_view("./") : text.substr(slashes));
    return below;
  }
  /** @brief The file, on a thread of the pool: nothing if it is a directory that was asked for without a `/`. */
  [[nodiscard]] static result<optional<http_file>> find(const posix::confined_directory &root,
                                                        const http_files_options &options, string &name) noexcept {
    const auto what = root.metadata(name.view());
    if (!what) {
      return reloco::unexpected(what.error());
    }
    if (what->kind == file_kind::directory) {
      if (options.index.empty()) {
        return reloco::unexpected(error::not_found);
      }
      if (!name.view().ends_with('/')) {
        return optional<http_file>();
      }
      RELOCO_RETURN_IF_ERROR(name.try_append(options.index));
      const auto index = root.metadata(name.view());
      if (!index || index->kind != file_kind::regular) {
        return reloco::unexpected(index ? error::not_found : index.error());
      }
    } else if (what->kind != file_kind::regular) { // opening a pipe could wait forever
      return reloco::unexpected(error::not_found);
    }
    auto fd = root.open_file(name.view(), fd_open_options::read_only());
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    auto file = http_file::from(io::file(std::move(*fd)));
    if (!file) {
      return reloco::unexpected(file.error());
    }
    return optional<http_file>(std::move(*file));
  }
  [[nodiscard]] static constexpr unsigned status_of(error e) noexcept {
    switch (e) {
    case error::not_found:
    case error::security_violation: // it would lead out of the root
    case error::not_a_directory:
    case error::is_a_directory:
    case error::symlink_loop:
    case error::name_too_long:
    case error::invalid_argument:
      return 404;
    case error::permission_denied:
      return 403;
    default:
      return 500;
    }
  }
  /** @brief To the same with a `/` at the end, so that the links in the index work. Only the last name is given: a
   * path that begins with `//` would lead to another host. */
  template <typename Connection> task_type redirect(Connection &c) const {
    const string_view path = http::path_of(c.request().target);
    const string_view query = http::query_of(c.request().target);
    std::size_t begin = path.size();
    while (begin != 0 && path[begin - 1] != '/') {
      --begin;
    }
    auto to = string::try_allocate(alloc_, "./");
    for (const string_view piece :
         {path.substr(begin), string_view("/"), string_view(query.empty() ? "" : "?"), query}) {
      if (to) {
        if (const auto r = to->try_append(piece); !r) {
          to = reloco::unexpected(r.error());
        }
      }
    }
    if (!to) {
      co_await result<void>(reloco::unexpected(to.error()));
    }
    const array<http::header, 1> location{{{"Location", to->view()}}};
    co_await co_await c.respond(308, location.as_span());
  }

  value_ptr<const Reactor> reactor_;
  value_ptr<const blocking_pool> pool_;
  value_ptr<const posix::confined_directory> root_;
  http_files_options options_;
  allocator_ref alloc_;
};

} // namespace reloco::io

namespace reloco {
template <typename Reactor>
struct RELOCO_UNSAFE("borrows of a reactor, a pool and a directory, which are Sync, and constants")
    is_send<io::http_files<Reactor>> : is_sync<Reactor> {};
template <typename Reactor>
struct RELOCO_UNSAFE("as above: its functions change nothing") is_sync<io::http_files<Reactor>> : is_sync<Reactor> {};
} // namespace reloco

#endif

#endif // RELOCO_IO_HAS_FILES
