// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file file.hpp
 * @brief Files on a reactor (tokio's `fs`): `async_open`, `async_read_at`, `async_write_at`, `async_sync_all`,
 * `async_sync_data`, `async_file_size`, `async_set_file_size` and `async_read_file`.
 *
 * @code
 * io::blocking_pool pool;
 * (void)pool.start(4);
 *
 * auto f = co_await io::async_open(r, pool, std::move(path), reloco::fd_open_options::read_only()); // result<io::file>
 * auto n = co_await io::async_read_at(r, pool, *f, 0, buf);        // buf.size(), or fewer at the end of the file
 *
 * auto all = co_await io::async_read_file(r, pool, std::move(path));                     // result<vector<std::byte>>
 * @endcode
 *
 * Regular files are always "ready", so a reactor that waits for readiness cannot help with them, and reading one can
 * block for as long as the disk takes. Here reading and writing are requests to the kernel where the reactor's platform
 * has those (`uring_platform`, `iocp_platform`; on the former also syncing), and run on a thread of the `blocking_pool`
 * elsewhere. The rest always runs on the pool. The code is the same on all of them.
 *
 * In C++17 each has a form with a handler, run through an operation object that is made with the reactor and the pool:
 *
 * @code
 * io::read_at_operation<reactor> op(r, pool);
 * io::async_read_at(op, f, 0, buf, [](reloco::result<std::size_t> n) noexcept { ... });
 * @endcode
 *
 * Every operation names its offset; a file has no position, and any number of operations may use it at once. The buffer
 * and the file are borrowed until the operation ends, or its object is destroyed, which may wait for the disk.
 * Cancelling only stops what has not begun: work on the pool that has reports its real result.
 *
 * Empty unless `RELOCO_IO_HAS_FILES`.
 */

#include "../c_fd.hpp"
#include "iocp_platform.hpp"

/** @brief Whether `file` and its operations exist: on Windows, and where `c_fd` does. */
#if RELOCO_HAS_POSIX_FD || RELOCO_IO_HAS_IOCP
#define RELOCO_IO_HAS_FILES 1
#else
#define RELOCO_IO_HAS_FILES 0
#endif

#if RELOCO_IO_HAS_FILES

#include "../allocator.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../optional_ref.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "blocking_pool.hpp"
#include "detail/stepped_operation.hpp"
#include "op.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief An open file, closed by the destructor. Its own functions block. All of them name their offset. */
class RELOCO_OWNER file {
public:
#if RELOCO_IO_HAS_IOCP
  /** @brief What a request to the kernel takes. */
  using handle_type = HANDLE;
#else
  /** @brief What a request to the kernel takes. */
  using handle_type = c_fd;
#endif

  /**
   * @brief Opens @p path (UTF-8 on Windows). `error::invalid_argument` for options that make no sense together, and for
   * `append`: write at the file's size instead. Windows ignores the permissions.
   */
  [[nodiscard]] RELOCO_API static result<file> open(const string &path, const fd_open_options &options) noexcept;

#if RELOCO_IO_HAS_IOCP
  /** @brief Takes over @p h. */
  RELOCO_UNSAFE("callers pass an open file that was opened with FILE_FLAG_OVERLAPPED and that nothing else closes")
  [[nodiscard]] static file from_raw(HANDLE h) noexcept { return file(h); }
  file(file &&other) noexcept : handle_(std::exchange(other.handle_, INVALID_HANDLE_VALUE)) {}
  file &operator=(file &&other) noexcept {
    if (this != &other) {
      close();
      handle_ = std::exchange(other.handle_, INVALID_HANDLE_VALUE);
    }
    return *this;
  }
  ~file() { close(); }
  [[nodiscard]] HANDLE borrow() const noexcept RELOCO_LIFETIMEBOUND { return handle_; }
#else
  explicit file(owned_c_fd &&fd) noexcept : fd_(std::move(fd)) {}
  file(file &&) noexcept = default;
  file &operator=(file &&) noexcept = default;
  ~file() = default;
  [[nodiscard]] c_fd borrow() const noexcept RELOCO_LIFETIMEBOUND { return fd_.borrow(); }
  /** @brief Gives up the descriptor. */
  [[nodiscard]] owned_c_fd into_fd() && noexcept { return std::move(fd_); }
#endif
  file(const file &) = delete;
  file &operator=(const file &) = delete;

  /** @brief Reads up to `out.size()` bytes from @p offset on; 0 at the end of the file. */
  [[nodiscard]] RELOCO_API result<std::size_t> read_at(std::uint64_t offset, span<std::byte> out) const noexcept;
  /** @brief Writes up to `bytes.size()` bytes at @p offset. */
  RELOCO_API result<std::size_t> write_at(std::uint64_t offset, span<const std::byte> bytes) const noexcept;
  [[nodiscard]] RELOCO_API result<std::uint64_t> size() const noexcept;
  /** @brief Cuts the file off, or extends it with zeros. */
  RELOCO_API result<void> set_size(std::uint64_t size) const noexcept;
  /** @brief Has the data and metadata written to the disk. */
  RELOCO_API result<void> sync_all() const noexcept;
  /** @brief `sync_all`, without metadata that is not needed to read the data (as `sync_all` on Windows). */
  RELOCO_API result<void> sync_data() const noexcept;

private:
#if RELOCO_IO_HAS_IOCP
  explicit file(HANDLE h) noexcept : handle_(h) {}
  RELOCO_API void close() noexcept;
  HANDLE handle_;
#else
  owned_c_fd fd_;
#endif
};

namespace detail::files {

/** @brief Whether the reactor's platform carries out requests. */
template <typename Reactor, typename = void> struct has_requests : std::false_type {};
template <typename Reactor>
struct has_requests<Reactor, std::void_t<typename Reactor::platform_type::request_type>> : std::true_type {};
template <typename Reactor, typename = void> struct has_sync_requests : std::false_type {};
template <typename Reactor>
struct has_sync_requests<Reactor, std::void_t<decltype(Reactor::platform_type::request_type::sync_all(0))>>
    : std::true_type {};

#if RELOCO_IO_HAS_IOCP
[[nodiscard]] inline HANDLE request_handle(const file &f RELOCO_LIFETIMEBOUND) noexcept { return f.borrow(); }
#else
[[nodiscard]] inline int request_handle(const file &f) noexcept { return f.borrow().as_raw(); }
#endif

// The operations. Called, one does its work at once, for a thread of the pool; advance() and next() are for
// stepped_operation.

class RELOCO_POINTER read_op {
public:
  using value_type = std::size_t;
  template <typename Reactor> static constexpr bool by_request = has_requests<Reactor>::value;

  read_op(const file &f RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint64_t offset,
          span<std::byte> buf RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : file_(std::addressof(f)), offset_(offset), buf_(buf) {}

  [[nodiscard]] result<value_type> operator()() noexcept {
    optional<result<std::size_t>> last = nullopt;
    for (;;) {
      if (auto done = advance(last); done.has_value()) {
        return *done;
      }
      RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") {
        last.emplace(file_->read_at(offset_ + done_, buf_.subspan(done_)));
      }
    }
  }
  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (last.has_value()) {
      if (!*last) {
        return last;
      }
      done_ += **last;
    }
    if (done_ == buf_.size() || (last.has_value() && **last == 0)) {
      return optional<result<value_type>>(result<value_type>(done_));
    }
    return nullopt;
  }
  template <typename Request> [[nodiscard]] Request next_request() const noexcept {
    RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") {
      return Request::read(request_handle(*file_), buf_.subspan(done_), offset_ + done_);
    }
  }

private:
  value_ptr<const file> file_;
  std::uint64_t offset_;
  span<std::byte> buf_;
  std::size_t done_{0};
};

class RELOCO_POINTER write_op {
public:
  using value_type = std::size_t;
  template <typename Reactor> static constexpr bool by_request = has_requests<Reactor>::value;

  write_op(const file &f RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint64_t offset,
           span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : file_(std::addressof(f)), offset_(offset), data_(data) {}

  [[nodiscard]] result<value_type> operator()() noexcept {
    optional<result<std::size_t>> last = nullopt;
    for (;;) {
      if (auto done = advance(last); done.has_value()) {
        return *done;
      }
      RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") {
        last.emplace(file_->write_at(offset_ + done_, data_.subspan(done_)));
      }
    }
  }
  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    if (last.has_value()) {
      if (!*last) {
        return last;
      }
      if (**last == 0) {
        return optional<result<value_type>>(reloco::unexpected(error::io_error));
      }
      done_ += **last;
    }
    return done_ == data_.size() ? optional<result<value_type>>(result<value_type>(done_)) : nullopt;
  }
  template <typename Request> [[nodiscard]] Request next_request() const noexcept {
    RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") {
      return Request::write(request_handle(*file_), data_.subspan(done_), offset_ + done_);
    }
  }

private:
  value_ptr<const file> file_;
  std::uint64_t offset_;
  span<const std::byte> data_;
  std::size_t done_{0};
};

class RELOCO_POINTER sync_op {
public:
  using value_type = void;
  template <typename Reactor> static constexpr bool by_request = has_sync_requests<Reactor>::value;

  sync_op(const file &f RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, bool all) noexcept
      : file_(std::addressof(f)), all_(all) {}

  [[nodiscard]] result<void> operator()() const noexcept {
    RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") {
      return all_ ? file_->sync_all() : file_->sync_data();
    }
  }
  [[nodiscard]] optional<result<void>> advance(const optional<result<std::size_t>> &last) const noexcept {
    if (!last.has_value()) {
      return nullopt;
    }
    return *last ? optional<result<void>>(result<void>()) : optional<result<void>>(reloco::unexpected(last->error()));
  }
  template <typename Request> [[nodiscard]] Request next_request() const noexcept {
    RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") {
      return all_ ? Request::sync_all(request_handle(*file_)) : Request::sync_data(request_handle(*file_));
    }
  }

private:
  value_ptr<const file> file_;
  bool all_;
};

class RELOCO_POINTER size_op {
public:
  using value_type = std::uint64_t;
  template <typename Reactor> static constexpr bool by_request = false;
  explicit size_op(const file &f RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : file_(std::addressof(f)) {}
  [[nodiscard]] result<value_type> operator()() const noexcept {
    RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") { return file_->size(); }
  }

private:
  value_ptr<const file> file_;
};

class RELOCO_POINTER set_size_op {
public:
  using value_type = void;
  template <typename Reactor> static constexpr bool by_request = false;
  set_size_op(const file &f RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, std::uint64_t size) noexcept
      : file_(std::addressof(f)), size_(size) {}
  [[nodiscard]] result<void> operator()() const noexcept {
    RELOCO_UNSAFE("file_ is the caller's file, borrowed for the operation") { return file_->set_size(size_); }
  }

private:
  value_ptr<const file> file_;
  std::uint64_t size_;
};

class open_op {
public:
  using value_type = file;
  template <typename Reactor> static constexpr bool by_request = false;
  open_op(string path, const fd_open_options &options) noexcept : path_(std::move(path)), options_(options) {}
  [[nodiscard]] result<file> operator()() const noexcept { return file::open(path_, options_); }

private:
  string path_;
  fd_open_options options_;
};

class RELOCO_OWNER read_file_op {
public:
  using value_type = vector<std::byte>;
  template <typename Reactor> static constexpr bool by_request = false;
  read_file_op(string path, std::size_t most, allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : path_(std::move(path)), most_(most), alloc_(alloc) {}
  [[nodiscard]] RELOCO_LT_RETURN(alloc) RELOCO_API result<value_type> operator()() const noexcept;

private:
  string path_;
  std::size_t most_;
  RELOCO_LT(alloc) allocator_ref alloc_;
};

/** @brief @p Op as `stepped_operation` takes it. */
template <typename Reactor, typename Op> class RELOCO_POINTER by_request {
public:
  using value_type = typename Op::value_type;
  explicit by_request(Op op RELOCO_LIFETIMEBOUND) noexcept : op_(std::move(op)) {}
  [[nodiscard]] optional<result<value_type>> advance(const optional<result<std::size_t>> &last) noexcept {
    return op_.advance(last);
  }
  [[nodiscard]] auto next() const noexcept {
    return op_.template next_request<typename Reactor::platform_type::request_type>();
  }

private:
  Op op_;
};

/** @brief Runs @p Op on requests to the kernel. */
template <typename Reactor, typename Op> class on_requests {
public:
  on_requests(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &) noexcept : run_(r) {}
  template <typename Handler>
  void start(Op op RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    run_.start(by_request<Reactor, Op>(std::move(op)), std::forward<Handler>(handler), cancel);
  }
  void cancel() noexcept { run_.cancel(); }
  [[nodiscard]] bool busy() const noexcept { return run_.busy(); }

private:
  stepped_operation<Reactor, by_request<Reactor, Op>> run_;
};

/** @brief Runs @p Op on a thread of the pool. */
template <typename Reactor, typename Op> class on_pool {
public:
  on_pool(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND) noexcept
      : run_(r, pool) {}
  template <typename Handler>
  void start(Op op RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    RELOCO_ASSERT(!busy(), "io: operation started while the previous one is still running");
    op_.emplace(std::move(op));
    const awaited_work<Op> work{std::addressof(*op_)}; // run_, destroyed first, takes it back or waits for it
    if (cancel) {
      RELOCO_UNSAFE("cancel is not null (checked above) and is the signal the async_* caller passed, which outlives "
                    "the operation") {
        run_.start(work, std::forward<Handler>(handler), *cancel);
      }
    } else {
      run_.start(work, std::forward<Handler>(handler));
    }
  }
  void cancel() noexcept { (void)run_.cancel(); }
  [[nodiscard]] bool busy() const noexcept { return run_.busy(); }

private:
  optional<Op> op_{};
  blocking_op<Reactor, typename Op::value_type> run_; // destroyed first
};

} // namespace detail::files

/**
 * @brief Runs one kind of file operation (@p Op) at a time, ending each with a call to its handler on the reactor. Use
 * the aliases (`read_at_operation<Reactor>`, ...) and the `async_*` functions.
 */
template <typename Reactor, typename Op> class RELOCO_POINTER file_operation {
public:
  using value_type = typename Op::value_type;
  using cancel_signal = typename Reactor::cancel_signal;

  /** @brief @p pool runs what the reactor's platform has no request for. */
  file_operation(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND) noexcept
      : run_(r, pool) {}
  file_operation(const file_operation &) = delete;
  file_operation &operator=(const file_operation &) = delete;
  ~file_operation() = default;

  /** @brief Whether an operation was started and its handler has not run yet. */
  [[nodiscard]] bool busy() const noexcept { return run_.busy(); }
  /** @brief Ends the operation with `operation_canceled`, unless it is too far along. */
  void cancel() noexcept { run_.cancel(); }

  /** @brief Starts @p op; the `async_*` functions call this. */
  template <typename Handler>
  void start(Op op RELOCO_LIFETIME_CAPTURE_BY_THIS,
             Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
             value_ptr<const cancel_signal> cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    run_.start(std::move(op), std::forward<Handler>(handler), cancel);
  }

private:
  std::conditional_t<Op::template by_request<Reactor>, detail::files::on_requests<Reactor, Op>,
                     detail::files::on_pool<Reactor, Op>>
      run_;
};

/** @brief Runs `async_open`. */
template <typename Reactor> using open_operation = file_operation<Reactor, detail::files::open_op>;
/** @brief Runs `async_read_at`. */
template <typename Reactor> using read_at_operation = file_operation<Reactor, detail::files::read_op>;
/** @brief Runs `async_write_at`. */
template <typename Reactor> using write_at_operation = file_operation<Reactor, detail::files::write_op>;
/** @brief Runs `async_sync_all` and `async_sync_data`. */
template <typename Reactor> using sync_operation = file_operation<Reactor, detail::files::sync_op>;
/** @brief Runs `async_file_size`. */
template <typename Reactor> using file_size_operation = file_operation<Reactor, detail::files::size_op>;
/** @brief Runs `async_set_file_size`. */
template <typename Reactor> using set_file_size_operation = file_operation<Reactor, detail::files::set_size_op>;
/** @brief Runs `async_read_file`. */
template <typename Reactor> using read_file_operation = file_operation<Reactor, detail::files::read_file_op>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`.

/** @brief Opens the file @p path (see `file::open`): a `file`. */
template <typename Reactor, typename Handler>
void async_open(
    open_operation<Reactor> &op, string path RELOCO_LIFETIME_CAPTURE_BY(op), const fd_open_options &options,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::open_op(std::move(path), options), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Reads into @p buf from @p offset on: `buf.size()`, or fewer at the end of the file. */
template <typename Reactor, typename Handler>
void async_read_at(
    read_at_operation<Reactor> &op, const file &f RELOCO_LIFETIME_CAPTURE_BY(op), std::uint64_t offset,
    span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::read_op(f, offset, buf), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Writes all of @p data at @p offset: its size. */
template <typename Reactor, typename Handler>
void async_write_at(
    write_at_operation<Reactor> &op, const file &f RELOCO_LIFETIME_CAPTURE_BY(op), std::uint64_t offset,
    span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::write_op(f, offset, data), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Has what was written, and the metadata, written to the disk. */
template <typename Reactor, typename Handler>
void async_sync_all(
    sync_operation<Reactor> &op, const file &f RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::sync_op(f, true), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief `async_sync_all`, without metadata that is not needed to read the data. */
template <typename Reactor, typename Handler>
void async_sync_data(
    sync_operation<Reactor> &op, const file &f RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::sync_op(f, false), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief The size of the file: a `std::uint64_t`. */
template <typename Reactor, typename Handler>
void async_file_size(
    file_size_operation<Reactor> &op, const file &f RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::size_op(f), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Cuts the file off, or extends it with zeros. */
template <typename Reactor, typename Handler>
void async_set_file_size(
    set_file_size_operation<Reactor> &op, const file &f RELOCO_LIFETIME_CAPTURE_BY(op), std::uint64_t size,
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::set_size_op(f, size), std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Reads the whole file @p path: a `vector<std::byte>` from @p alloc; `file_too_large` beyond @p most bytes. */
template <typename Reactor, typename Handler>
void async_read_file(
    read_file_operation<Reactor> &op, string path RELOCO_LIFETIME_CAPTURE_BY(op), std::size_t most,
    allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start(detail::files::read_file_op(std::move(path), most, alloc), std::forward<Handler>(handler), cancel.as_ptr());
}

} // namespace reloco::io

namespace reloco {

template <typename Platform, typename Op>
struct RELOCO_UNSAFE("the operation's steps run one after another, ordered by the reactor and the pool's queue; the "
                     "handler is Send (start requires it), and the file, the pool and the multi-threaded reactor are "
                     "Sync and outlive it")
    is_send<io::file_operation<io::basic_reactor<Platform, io::multi_threaded>, Op>> : std::true_type {};
template <typename Platform, typename Op>
struct RELOCO_UNSAFE("shared access only reads busy(), an atomic")
    is_sync<io::file_operation<io::basic_reactor<Platform, io::multi_threaded>, Op>> : std::true_type {};
template <>
struct RELOCO_UNSAFE("an open file belongs to the process, not to a thread") is_send<io::file> : std::true_type {};
template <>
struct RELOCO_UNSAFE("every operation names its offset, and the kernel serializes what it has to")
    is_sync<io::file> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a borrow of the file, which is Sync, and exclusive use of the buffer")
    is_send<io::detail::files::read_op> : std::true_type {};
template <>
struct RELOCO_UNSAFE("borrows of the file, which is Sync, and of bytes that are only read")
    is_send<io::detail::files::write_op> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a borrow of the file, which is Sync") is_send<io::detail::files::sync_op> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a borrow of the file, which is Sync") is_send<io::detail::files::size_op> : std::true_type {};
template <>
struct RELOCO_UNSAFE("a borrow of the file, which is Sync") is_send<io::detail::files::set_size_op> : std::true_type {};

} // namespace reloco

#include "detail/operation_awaiter.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail::files {
/** @brief Starts @p Op, which it holds until then. */
template <typename Op> struct start_op {
  optional<Op> op;
  template <typename Operation, typename Handler, typename Cancel>
  void operator()(Operation &on, Handler handler, Cancel cancel) noexcept {
    optional<Op> what = std::exchange(op, nullopt);
    on.start(std::move(*what), handler, cancel);
  }
};
} // namespace detail::files

/** @brief The awaitable of a file operation. */
template <typename Reactor, typename Op>
using file_awaiter = detail::operation_awaiter<Reactor, file_operation<Reactor, Op>, detail::files::start_op<Op>>;

// The same as awaitables: `co_await` yields the `result<T>` that the handler above gets.

/** @brief Opens the file @p path (see `file::open`): a `file`. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::open_op>
async_open(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND, string path,
           const fd_open_options &options,
           optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::open_op(std::move(path), options)}, cancel.as_ptr()};
}

/** @brief Reads into @p buf from @p offset on: `buf.size()`, or fewer at the end of the file. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::read_op>
async_read_at(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
              const file &f RELOCO_LIFETIMEBOUND, std::uint64_t offset, span<std::byte> buf RELOCO_LIFETIMEBOUND,
              optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::read_op(f, offset, buf)}, cancel.as_ptr()};
}

/** @brief Writes all of @p data at @p offset: its size. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::write_op>
async_write_at(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
               const file &f RELOCO_LIFETIMEBOUND, std::uint64_t offset,
               span<const std::byte> data RELOCO_LIFETIMEBOUND,
               optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::write_op(f, offset, data)}, cancel.as_ptr()};
}

/** @brief Has what was written, and the metadata, written to the disk. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::sync_op>
async_sync_all(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
               const file &f RELOCO_LIFETIMEBOUND,
               optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::sync_op(f, true)}, cancel.as_ptr()};
}

/** @brief `async_sync_all`, without metadata that is not needed to read the data. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::sync_op>
async_sync_data(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                const file &f RELOCO_LIFETIMEBOUND,
                optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::sync_op(f, false)}, cancel.as_ptr()};
}

/** @brief The size of the file: a `std::uint64_t`. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::size_op>
async_file_size(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                const file &f RELOCO_LIFETIMEBOUND,
                optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::size_op(f)}, cancel.as_ptr()};
}

/** @brief Cuts the file off, or extends it with zeros. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::set_size_op>
async_set_file_size(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                    const file &f RELOCO_LIFETIMEBOUND, std::uint64_t size,
                    optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::set_size_op(f, size)}, cancel.as_ptr()};
}

/** @brief Reads the whole file @p path: a `vector<std::byte>` from @p alloc; `file_too_large` beyond @p most bytes. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::read_file_op>
async_read_file(const Reactor &r RELOCO_LIFETIMEBOUND, const blocking_pool &pool RELOCO_LIFETIMEBOUND, string path,
                std::size_t most, allocator_ref alloc RELOCO_LIFETIMEBOUND,
                optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, pool, {detail::files::read_file_op(std::move(path), most, alloc)}, cancel.as_ptr()};
}

/** @brief Reads the whole file @p path, of any size, into memory from `default_allocator()`. */
template <typename Reactor>
file_awaiter<Reactor, detail::files::read_file_op> async_read_file(const Reactor &r RELOCO_LIFETIMEBOUND,
                                                                   const blocking_pool &pool RELOCO_LIFETIMEBOUND,
                                                                   string path) noexcept {
  return {r, pool, {detail::files::read_file_op(std::move(path), ~std::size_t{0}, default_allocator())}, nullptr};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "file.ipp"
#endif

#endif // RELOCO_IO_HAS_FILES
