// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file file_watch.hpp
 * @brief Tells when files and directories change: `file_watcher`, with a handler (C++17) or awaited (C++20).
 *
 * @code
 * io::file_watcher<reactor> w(r);
 * (void)w.open();
 * auto config = w.add(path);                               // result<file_watch_id>
 *
 * w.async_next([](reloco::result<io::file_change> c) noexcept { ... });
 *
 * for (;;) {                                               // C++20
 *   const io::file_change c = co_await co_await io::next(w, stop);
 *   if (c.kinds.any_of(io::file_events::created())) use(c.name);
 * }
 * @endcode
 *
 * It uses inotify on Linux, `EVFILT_VNODE` on the BSDs and macOS, and `ReadDirectoryChangesW` on Windows. They do not
 * tell the same:
 *
 * |                                   | Linux    | BSDs, macOS                              | Windows           |
 * |-----------------------------------|----------|------------------------------------------|-------------------|
 * | can watch                         | anything | anything that opens for reading          | directories       |
 * | an entry of a directory           | its name | the directory is `modified`, no name     | its name          |
 * | contents of a file in a directory | `modified` | not told: watch the file               | `modified`        |
 * | holds for each watch              | nothing  | an open file                             | a handle and 4 KiB|
 *
 * So portable code takes a change as a hint: look at what is there now. Directories below a watched one are never
 * included. Many programs save a file by renaming a new one over it, after which a watch on the file follows the old
 * one: watch its directory instead.
 *
 * Several changes may come as one, and one as several. On Windows the first watch keeps the reactor's `run()` going
 * until the watcher has none; elsewhere only a pending wait does.
 *
 * Empty unless `RELOCO_IO_HAS_IOCP`, or `RELOCO_IO_HAS_POSIX` and `RELOCO_HAS_POSIX_FD`.
 */

#include "../c_fd.hpp"
#include "iocp_platform.hpp"
#include "posix.hpp"

#if RELOCO_IO_HAS_IOCP || (RELOCO_IO_HAS_POSIX && RELOCO_HAS_POSIX_FD)
#define RELOCO_IO_HAS_FILE_WATCH 1
#else
#define RELOCO_IO_HAS_FILE_WATCH 0
#endif

#if RELOCO_IO_HAS_FILE_WATCH

#include "../allocator.hpp"
#include "../array.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../send_sync.hpp"
#include "../span.hpp"
#include "../string.hpp"
#include "../string_view.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "reactor.hpp"

#if RELOCO_IO_HAS_IOCP
#include "../unique_ptr.hpp"
#include "detail/item_wait.hpp"
#include "op.hpp"
#else
#include "fd_ops.hpp"
#endif

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

/** @brief Kinds of changes, as a set. */
class file_events {
public:
  using bits_type = std::uint32_t;

  constexpr file_events() noexcept = default;

  /** @brief A new entry in a directory. */
  [[nodiscard]] static constexpr file_events created() noexcept { return file_events(1U << 0U); }
  /** @brief An entry of a directory, or (without a name) the watched file itself, is gone. */
  [[nodiscard]] static constexpr file_events removed() noexcept { return file_events(1U << 1U); }
  /** @brief The contents changed. */
  [[nodiscard]] static constexpr file_events modified() noexcept { return file_events(1U << 2U); }
  /** @brief Permissions, times, owner, ... changed. Windows does not tell it from `modified`: whichever of the two
   * was asked for is reported, or both. */
  [[nodiscard]] static constexpr file_events metadata() noexcept { return file_events(1U << 3U); }
  /** @brief An entry was renamed: this is its old name. Without a name, the watched file itself was renamed. */
  [[nodiscard]] static constexpr file_events renamed_from() noexcept { return file_events(1U << 4U); }
  /** @brief An entry was renamed: this is its new name. */
  [[nodiscard]] static constexpr file_events renamed_to() noexcept { return file_events(1U << 5U); }
  /** @brief Changes came faster than they were read, and some were lost: look at everything again. Always reported. */
  [[nodiscard]] static constexpr file_events overflow() noexcept { return file_events(1U << 6U); }
  [[nodiscard]] static constexpr file_events all() noexcept { return file_events(0x7FU); }

  [[nodiscard]] constexpr bits_type bits() const noexcept { return bits_; }
  [[nodiscard]] constexpr bool empty() const noexcept { return bits_ == 0; }
  /** @brief Whether any of @p other is set. */
  [[nodiscard]] constexpr bool any_of(file_events other) const noexcept { return (bits_ & other.bits_) != 0; }

  [[nodiscard]] friend constexpr file_events operator|(file_events a, file_events b) noexcept {
    return file_events(a.bits_ | b.bits_);
  }
  [[nodiscard]] friend constexpr file_events operator&(file_events a, file_events b) noexcept {
    return file_events(a.bits_ & b.bits_);
  }
  constexpr file_events &operator|=(file_events other) & noexcept {
    bits_ |= other.bits_;
    return *this;
  }
  [[nodiscard]] friend constexpr bool operator==(file_events a, file_events b) noexcept { return a.bits_ == b.bits_; }
  [[nodiscard]] friend constexpr bool operator!=(file_events a, file_events b) noexcept { return a.bits_ != b.bits_; }

private:
  constexpr explicit file_events(bits_type bits) noexcept : bits_(bits) {}
  bits_type bits_{0};
};

/** @brief Names a watch of one `file_watcher`. The number of a removed watch may be used again. */
enum class file_watch_id : int {};

/** @brief What a `file_watcher` tells. */
struct RELOCO_POINTER file_change {
  /** @brief The watch it is for. Means nothing in an `overflow` on Linux, which is for all of them. */
  file_watch_id watch{-1};
  file_events kinds{};
  /** @brief The entry's name in the watched directory (UTF-8 on Windows); empty if it is about the watched file or
   * directory itself. Valid until the watcher's next wait starts. */
  string_view name{};
};

#if RELOCO_IO_HAS_IOCP

namespace detail::windows {

/** @brief Changes of one directory as Windows reports them, gone through one at a time. */
class directory_changes {
public:
  directory_changes(file_watch_id id, file_events wanted) noexcept : wanted_(wanted), id_(id) {}
  directory_changes(const directory_changes &) = delete;
  directory_changes &operator=(const directory_changes &) = delete;
  RELOCO_API ~directory_changes();

  [[nodiscard]] RELOCO_API result<void> open(const string &path, allocator_ref alloc) noexcept;
  [[nodiscard]] iocp_request request() & noexcept RELOCO_LIFETIMEBOUND {
    return iocp_request::watch_directory(dir_, buffer_.as_span(), filter());
  }
  /** @brief The request ended. */
  RELOCO_API void take(const result<std::size_t> &outcome) noexcept;
  /** @brief There is something for `pop`. */
  [[nodiscard]] bool ready() const noexcept { return state_ == state::changes || state_ == state::failed; }
  /** @brief Everything was taken, and the directory is still there: make the next request. */
  [[nodiscard]] bool wants_request() const noexcept { return state_ == state::idle; }
  void requested() noexcept { state_ = state::waiting; }
  /** @brief The next change. @p name keeps its name. */
  [[nodiscard]] RELOCO_API result<file_change> pop(span<char> name RELOCO_LIFETIMEBOUND) noexcept;
  [[nodiscard]] file_watch_id id() const noexcept { return id_; }

private:
  enum class state : std::uint8_t { idle, waiting, changes, failed, dead };

  [[nodiscard]] RELOCO_API DWORD filter() const noexcept;
  /** @brief The kinds, of those wanted, that the record at `at_` tells. */
  [[nodiscard]] RELOCO_API file_events kinds_here() const noexcept;
  /** @brief Goes to the first record from `at_` on that tells something wanted. */
  RELOCO_API void settle() noexcept;
  /** @brief Goes to the next record. @return Whether there is one. */
  RELOCO_API bool advance() noexcept;
  [[nodiscard]] RELOCO_API DWORD field(std::size_t offset) const noexcept;

  HANDLE dir_{INVALID_HANDLE_VALUE};
  std::size_t at_{0};
  std::size_t filled_{0};
  error error_{};
  file_events wanted_;
  file_watch_id id_;
  bool lost_{false};
  state state_{state::idle};
  alignas(DWORD) array<std::byte, 4096> buffer_{};
};

} // namespace detail::windows

/** @brief Watches files and directories, and hands out what changes one at a time. Used by one thread at a time; its
 * handlers run on the reactor. */
template <typename Reactor> class file_watcher {
public:
  using reactor_type = Reactor;
  using item_type = file_change;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit file_watcher(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept
      : reactor_(std::addressof(r)), wait_(r, *this) {}
  ~file_watcher() {
    while (!entries_.empty()) {
      drop(entries_.size() - 1);
    }
  }
  file_watcher(const file_watcher &) = delete;
  file_watcher &operator=(const file_watcher &) = delete;

  /** @brief Gets ready to watch, taking memory from @p alloc. `busy` if it was called before. */
  [[nodiscard]] result<void> open(allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS = default_allocator()) noexcept {
    if (alloc_.has_value()) {
      return reloco::unexpected(error::busy);
    }
    alloc_.emplace(alloc);
    return {};
  }

  /** @brief Watches directory @p path (UTF-8) for @p kinds. */
  [[nodiscard]] result<file_watch_id> add(const string &path, file_events kinds = file_events::all()) noexcept {
    if (!alloc_.has_value()) {
      return reloco::unexpected(error::not_initialized);
    }
    const auto id = static_cast<file_watch_id>(next_id_);
    result<unique_ptr<entry>> made = make_entry(id, kinds);
    if (!made) {
      return reloco::unexpected(made.error());
    }
    if (auto opened = (*made)->changes.open(path, *alloc_); !opened) {
      return reloco::unexpected(opened.error());
    }
    {
      const guard g(wait_.lock());
      if (auto r = entries_.try_push_back(std::move(*made)); !r) {
        return reloco::unexpected(r.error());
      }
    }
    ++next_id_;
    entries_[entries_.size() - 1]->request();
    return id;
  }

  /** @brief Ends watch @p id; `not_found` if there is none. */
  result<void> remove(file_watch_id id) noexcept {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
      if (entries_[i]->changes.id() == id) {
        drop(i);
        return {};
      }
    }
    return reloco::unexpected(error::not_found);
  }

  /** @brief Waits for the next change: @p handler gets it, on the reactor. One wait at a time. */
  template <typename Handler>
  void async_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    prepare();
    wait_.start(std::forward<Handler>(handler), nullptr);
  }
  /** @brief `async_next` that ends with `operation_canceled` when @p cancel is emitted. No change is lost: the next
   * wait gets it. */
  template <typename Handler>
  void async_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    prepare();
    wait_.start(std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Ends a pending wait with `operation_canceled`, unless a change is there. Any thread. */
  void cancel() noexcept { wait_.cancel(); }
  /** @brief A wait is pending. */
  [[nodiscard]] bool busy() const noexcept { return wait_.busy(); }

  /** @brief For `next`'s awaiter: ends the wait without calling its handler. */
  void abandon_next() noexcept {
    wait_.abandon();
    keep_running_ = nullopt;
  }

private:
  using wait_type = detail::item_wait<Reactor, file_change, file_watcher>;
  friend wait_type;
  using guard = typename wait_type::guard;

  struct entry {
    entry(const Reactor &r RELOCO_LIFETIMEBOUND, file_watcher &w RELOCO_LIFETIMEBOUND, file_watch_id id,
          file_events kinds) noexcept
        : watcher(std::addressof(w)), changes(id, kinds), op(r) {}
    entry(const entry &) = delete;
    entry &operator=(const entry &) = delete;
    ~entry() = default;

    /** @brief Hands the buffer to Windows, unless the watch is being removed. Not with the watcher's lock held. */
    void request() noexcept {
      const guard g(control);
      if (removed) {
        return;
      }
      changes.requested();
      RELOCO_UNSAFE("an entry does not move, and op, destroyed first, dies with it, so its handler never runs on a "
                    "dead entry") {
        const detail::pinned_self<entry> self(this);
        op.start(changes.request(), [self](result<std::size_t> r) noexcept { self->on_end(r); });
      }
    }

    void on_end(const result<std::size_t> &outcome) noexcept {
      bool again = false;
      RELOCO_UNSAFE("watcher is the watcher that owns this entry") {
        const guard g(watcher->wait_.lock());
        changes.take(outcome);
        again = changes.wants_request();
        if (changes.ready()) {
          watcher->wait_.arrived();
        }
      }
      if (again) { // nothing that was asked for
        request();
      }
    }

    value_ptr<file_watcher> watcher;
    typename wait_type::mutex_type control{}; // held to start op, so that a removal comes before or after
    bool removed{false};
    detail::windows::directory_changes changes; // under the watcher's lock, except while nothing is requested
    io_op<Reactor> op;
  };

  [[nodiscard]] result<unique_ptr<entry>> make_entry(file_watch_id id, file_events kinds) noexcept {
    RELOCO_UNSAFE("reactor_ is the constructor's reactor, which outlives this watcher") {
      return unique_ptr<entry>::try_allocate(*alloc_, *reactor_, *this, id, kinds);
    }
  }

  void prepare() noexcept {
    RELOCO_ASSERT(!busy(), "io: a wait started while the previous one is still running");
    RELOCO_UNSAFE("reactor_ is the constructor's reactor, which outlives this watcher") {
      keep_running_.emplace(*reactor_);
    }
    for (auto &e : entries_) {
      bool idle = false;
      {
        const guard g(wait_.lock());
        idle = e->changes.wants_request();
      }
      if (idle) {
        e->request();
      }
    }
  }

  void drop(std::size_t i) noexcept {
    {
      entry &e = *entries_[i];
      const guard g(e.control);
      e.removed = true;
    }
    unique_ptr<entry> gone{};
    {
      const guard g(wait_.lock());
      gone = std::exchange(entries_[i], nullptr);
      (void)entries_.try_swap_remove(i);
    }
    // gone waits here, without the lock, until Windows has let go of its buffer
  }

  /** @brief Lock held. */
  [[nodiscard]] optional<result<file_change>> take_item() noexcept {
    const std::size_t n = entries_.size();
    for (std::size_t k = 0; k < n; ++k) {
      const std::size_t i = (turn_ + k) % n;
      if (entries_[i]->changes.ready()) {
        turn_ = i + 1; // the others first next time
        keep_running_ = nullopt;
        return optional<result<file_change>>(entries_[i]->changes.pop(name_.as_span()));
      }
    }
    return nullopt;
  }
  [[nodiscard]] optional<result<file_change>> last_item() noexcept {
    keep_running_ = nullopt;
    return nullopt;
  }

  value_ptr<const Reactor> reactor_;
  optional<allocator_ref> alloc_{};
  optional<typename Reactor::work_guard> keep_running_{};
  std::size_t turn_{0};
  int next_id_{0};
  array<char, 768> name_{}; // 255 UTF-16 units, the longest name, take 765 bytes
  wait_type wait_;
  vector<unique_ptr<entry>> entries_{}; // changed under wait_'s lock; destroyed first: they use wait_
};

#else // RELOCO_IO_HAS_IOCP

// Only a kqueue has something to allocate, the list of its open files, so only there does a watcher keep the allocator.
#if defined(__linux__)
#define RELOCO_DETAIL_WATCHER_KEEPS
#else
#define RELOCO_DETAIL_WATCHER_KEEPS RELOCO_LIFETIME_CAPTURE_BY_THIS
#endif

namespace detail::fd {

/** @brief The descriptor of the system's facility, and what was read from it. */
class file_change_queue {
public:
  file_change_queue() noexcept = default;
  file_change_queue(const file_change_queue &) = delete;
  file_change_queue &operator=(const file_change_queue &) = delete;
  ~file_change_queue() = default;

  [[nodiscard]] RELOCO_API result<void> open(allocator_ref alloc RELOCO_DETAIL_WATCHER_KEEPS) noexcept;
  [[nodiscard]] RELOCO_API result<file_watch_id> add(const string &path, file_events kinds) noexcept;
  RELOCO_API result<void> remove(file_watch_id id) noexcept;

  [[nodiscard]] bool is_open() const noexcept { return queue_.has_value(); }
  [[nodiscard]] int fd() const noexcept { return queue_.has_value() ? queue_->borrow().as_raw() : -1; }
  /** @brief The next change, or nothing if there is none now. */
  [[nodiscard]] RELOCO_API optional<result<file_change>> read_next() noexcept RELOCO_LIFETIMEBOUND;

private:
  optional<owned_c_fd> queue_{};
#if defined(__linux__)
  std::size_t at_{0};
  std::size_t filled_{0};
  alignas(std::uint64_t) array<std::byte, 1024> buffer_{}; // an event with the longest name takes 272 bytes
#else
  optional<vector<owned_c_fd>> files_{}; // a watch's id is the number of its descriptor
#endif
};

template <typename Reactor> struct watcher_access;

class RELOCO_POINTER next_change_op {
public:
  using value_type = file_change;
  static constexpr io_events wanted = io_events::readable();

  explicit next_change_op(file_change_queue &q RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : queue_(std::addressof(q)) {}

  [[nodiscard]] int fd() const noexcept {
    RELOCO_UNSAFE("queue_ is the watcher's queue, captured, so it outlives the operation") { return queue_->fd(); }
  }
  [[nodiscard]] optional<result<file_change>> attempt() noexcept {
    RELOCO_UNSAFE("queue_ is the watcher's queue, captured, so it outlives the operation") {
      return queue_->read_next();
    }
  }

private:
  value_ptr<file_change_queue> queue_;
};

} // namespace detail::fd

/** @brief Watches files and directories, and hands out what changes one at a time. Used by one thread at a time; its
 * handlers run on the reactor. */
template <typename Reactor> class file_watcher {
public:
  using reactor_type = Reactor;
  using item_type = file_change;
  using cancel_signal = typename Reactor::cancel_signal;

  explicit file_watcher(const Reactor &r RELOCO_LIFETIMEBOUND) noexcept : reactor_(std::addressof(r)), op_(r) {
    detail::fd::check_reactor<Reactor>();
  }
  ~file_watcher() = default;
  file_watcher(const file_watcher &) = delete;
  file_watcher &operator=(const file_watcher &) = delete;

  /** @brief Gets ready to watch, taking memory from @p alloc. `busy` if it was called before, `unsupported_operation`
   * on a system with neither inotify nor kqueue. */
  [[nodiscard]] result<void> open(allocator_ref alloc RELOCO_DETAIL_WATCHER_KEEPS = default_allocator()) noexcept {
    return queue_.open(alloc);
  }

  /** @brief Watches @p path for @p kinds. On Linux, watching a file again changes its watch, and gives the same id. */
  [[nodiscard]] result<file_watch_id> add(const string &path, file_events kinds = file_events::all()) noexcept {
    return queue_.add(path, kinds);
  }

  /** @brief Ends watch @p id; `not_found` if there is none (on Linux a watch ends with its file). A change noticed
   * before may still come. */
  result<void> remove(file_watch_id id) noexcept { return queue_.remove(id); }

  /** @brief Waits for the next change: @p handler gets it, on the reactor. One wait at a time. */
  template <typename Handler>
  void async_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
    begin(std::forward<Handler>(handler), nullptr);
  }
  /** @brief `async_next` that ends with `operation_canceled` when @p cancel is emitted. No change is lost: the next
   * wait gets it. */
  template <typename Handler>
  void async_next(Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  const cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    begin(std::forward<Handler>(handler), std::addressof(cancel));
  }

  /** @brief Ends a pending wait with `operation_canceled`, unless a change is there. Any thread. */
  void cancel() noexcept { op_.cancel(); }
  /** @brief A wait is pending. */
  [[nodiscard]] bool busy() const noexcept { return op_.busy(); }

private:
  template <typename> friend struct detail::fd::watcher_access;

  template <typename Handler> void begin(Handler &&handler, value_ptr<const cancel_signal> cancel) noexcept {
    if (!queue_.is_open()) {
      op_.fail(std::forward<Handler>(handler), error::not_initialized);
      return;
    }
    op_.start(detail::fd::next_change_op(queue_), std::forward<Handler>(handler), cancel);
  }

  value_ptr<const Reactor> reactor_;
  detail::fd::file_change_queue queue_{};
  fd_operation<Reactor, detail::fd::next_change_op> op_; // destroyed first: it watches the queue's descriptor
};

#undef RELOCO_DETAIL_WATCHER_KEEPS

#endif // RELOCO_IO_HAS_IOCP

} // namespace reloco::io

namespace reloco {

template <typename Platform>
struct RELOCO_UNSAFE("under a multi-threaded reactor the watcher's callbacks run one at a time, what they share with "
                     "its owner is behind its lock or the operation's state, the handler is Send (async_next requires "
                     "it), and the reactor is Sync and outlives it")
    is_send<io::file_watcher<io::basic_reactor<Platform, io::multi_threaded>>> : std::true_type {};

} // namespace reloco

#if !RELOCO_IO_HAS_IOCP

#include "async_fd.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

namespace detail::fd {
/** @brief Builds `next`'s awaiter from a watcher's fields. */
template <typename Reactor> struct watcher_access {
  static fd_awaiter<Reactor, next_change_op>
  next(file_watcher<Reactor> &w RELOCO_LIFETIMEBOUND,
       value_ptr<const typename Reactor::cancel_signal> cancel RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("reactor_ was taken from the constructor's reactor, which is lifetimebound to the watcher") {
      return {*w.reactor_, next_change_op(w.queue_), cancel};
    }
  }
};
} // namespace detail::fd

/** @brief `co_await`: the next change @p w sees. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::next_change_op> next(file_watcher<Reactor> &w RELOCO_LIFETIMEBOUND) noexcept {
  return detail::fd::watcher_access<Reactor>::next(w, nullptr);
}
/** @brief `next` that also ends, with `operation_canceled`, when @p cancel is emitted. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::next_change_op>
next(file_watcher<Reactor> &w RELOCO_LIFETIMEBOUND,
     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  return detail::fd::watcher_access<Reactor>::next(w, std::addressof(cancel));
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // !RELOCO_IO_HAS_IOCP

#if RELOCO_SHARED_PROVIDE_DEFINITIONS
#include "file_watch.ipp"
#endif

#endif // RELOCO_IO_HAS_FILE_WATCH
