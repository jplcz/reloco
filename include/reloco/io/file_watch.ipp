// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

#include "file_watch.hpp"

#include <cstring>

#if RELOCO_IO_HAS_IOCP

#include "../mem.hpp"
#include "../utf.hpp"

namespace reloco::io::detail::windows {

RELOCO_API directory_changes::~directory_changes() {
  if (dir_ != INVALID_HANDLE_VALUE) {
    RELOCO_UNSAFE("dir_ is the handle open() made, closed once here") { (void)::CloseHandle(dir_); }
  }
}

RELOCO_API result<void> directory_changes::open(const string &path, allocator_ref alloc) noexcept {
  RELOCO_FAULT_FAIL(fault::file_watch_open, error::too_many_open_files);
  const string_view text = path.view();
  if (text.empty()) {
    return reloco::unexpected(error::invalid_argument);
  }
  for (const char c : text) {
    if (c == '\0') {
      return reloco::unexpected(error::invalid_argument);
    }
  }
  const auto units = utf8_to_utf16_length(text);
  if (!units) {
    return reloco::unexpected(units.error());
  }
  vector<wchar_t> wide(alloc);
  if (auto r = wide.try_resize(*units + 1U); !r) { // zeroed: the end of the string
    return r;
  }
  if (auto r = utf8_to_utf16(text, span<wchar_t>(wide)); !r) {
    return reloco::unexpected(r.error());
  }
  RELOCO_UNSAFE("wide ends in a zero and outlives the call; the handle it gives is closed by the destructor") {
    dir_ = unsafe_unbound(::CreateFileW(wide.data(), FILE_LIST_DIRECTORY,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
  }
  if (dir_ == INVALID_HANDLE_VALUE) {
    return reloco::unexpected(from_code(::GetLastError()));
  }
  BY_HANDLE_FILE_INFORMATION info{};
  RELOCO_UNSAFE("dir_ is open, and info is a live local the call fills") {
    if (::GetFileInformationByHandle(dir_, &info) != FALSE &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
      return reloco::unexpected(error::not_a_directory);
    }
  }
  return {};
}

RELOCO_API DWORD directory_changes::filter() const noexcept {
  DWORD f = 0;
  if (wanted_.any_of(file_events::created() | file_events::removed() | file_events::renamed_from() |
                     file_events::renamed_to())) {
    f |= FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME;
  }
  if (wanted_.any_of(file_events::modified())) {
    f |= FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
  }
  if (wanted_.any_of(file_events::metadata())) {
    f |= FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SECURITY;
  }
  return f != 0 ? f : FILE_NOTIFY_CHANGE_DIR_NAME; // none is an error to Windows
}

RELOCO_API DWORD directory_changes::field(std::size_t offset) const noexcept {
  DWORD value = 0;
  RELOCO_ASSERT(filled_ - at_ >= offset + sizeof(value), "io: a directory change record leaves its buffer");
  RELOCO_UNSAFE("the bytes are inside the buffer (asserted above)") {
    std::memcpy(&value, buffer_.data() + at_ + offset, sizeof(value));
  }
  return value;
}

RELOCO_API file_events directory_changes::kinds_here() const noexcept {
  file_events kinds{};
  switch (field(offsetof(FILE_NOTIFY_INFORMATION, Action))) {
  case FILE_ACTION_ADDED:
    kinds = file_events::created();
    break;
  case FILE_ACTION_REMOVED:
    kinds = file_events::removed();
    break;
  case FILE_ACTION_MODIFIED:
    kinds = file_events::modified() | file_events::metadata();
    break;
  case FILE_ACTION_RENAMED_OLD_NAME:
    kinds = file_events::renamed_from();
    break;
  case FILE_ACTION_RENAMED_NEW_NAME:
    kinds = file_events::renamed_to();
    break;
  default:
    break;
  }
  return kinds & wanted_;
}

RELOCO_API bool directory_changes::advance() noexcept {
  const DWORD next = field(offsetof(FILE_NOTIFY_INFORMATION, NextEntryOffset));
  if (next == 0) {
    return false;
  }
  RELOCO_ASSERT(next < filled_ - at_, "io: a directory change record leaves its buffer");
  at_ += next;
  return true;
}

RELOCO_API void directory_changes::settle() noexcept {
  while (kinds_here().empty()) {
    if (!advance()) {
      state_ = state::idle;
      return;
    }
  }
  state_ = state::changes;
}

RELOCO_API void directory_changes::take(const result<std::size_t> &outcome) noexcept {
  at_ = 0;
  if (!outcome) {
    error_ = outcome.error();
    state_ = state::failed;
    return;
  }
  filled_ = *outcome;
  lost_ = filled_ == 0;
  if (lost_) {
    state_ = state::changes;
  } else {
    settle();
  }
}

RELOCO_API result<file_change> directory_changes::pop(span<char> name) noexcept {
  file_change c{};
  c.watch = id_;
  if (state_ == state::failed) {
    state_ = state::dead;
    if (error_ == error::permission_denied) { // how Windows says that the directory was removed
      c.kinds = file_events::removed();
      return c;
    }
    return reloco::unexpected(error_);
  }
  if (lost_) {
    lost_ = false;
    state_ = state::idle;
    c.kinds = file_events::overflow();
    return c;
  }
  c.kinds = kinds_here();
  const std::size_t bytes = field(offsetof(FILE_NOTIFY_INFORMATION, FileNameLength));
  constexpr std::size_t name_at = offsetof(FILE_NOTIFY_INFORMATION, FileName);
  RELOCO_ASSERT(filled_ - at_ >= name_at && bytes <= filled_ - at_ - name_at,
                "io: a directory change record leaves its buffer");
  RELOCO_UNSAFE("the name is inside the buffer (asserted above), where Windows wrote it as WCHARs, aligned for them; "
                "the text made of it is in the caller's name") {
    const auto *units = reinterpret_cast<const wchar_t *>(buffer_.data() + at_ + name_at);
    const auto n = utf16_to_utf8(span<const wchar_t>(units, bytes / sizeof(wchar_t)), name, utf_errors::replace);
    if (n) {
      c.name = string_view(name.data(), *n);
    }
  }
  if (advance()) {
    settle();
  } else {
    state_ = state::idle;
  }
  return c;
}

} // namespace reloco::io::detail::windows

#else // RELOCO_IO_HAS_IOCP

#include <cerrno>

#include <fcntl.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/inotify.h>
#elif RELOCO_HAS_INCLUDE("sys/event.h")
#include <sys/types.h>

#include <sys/event.h>

#include <sys/stat.h>
#endif

namespace reloco::io::detail::fd {

/** @brief Whether @p path survives becoming a C string. */
[[nodiscard]] inline bool is_path(string_view path) noexcept {
  for (const char c : path) {
    if (c == '\0') {
      return false;
    }
  }
  return !path.empty();
}

#if defined(__linux__)

RELOCO_API result<void> file_change_queue::open(allocator_ref) noexcept {
  if (is_open()) {
    return reloco::unexpected(error::busy);
  }
  RELOCO_FAULT_FAIL(fault::file_watch_open, error::too_many_open_files);
  const int fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
  if (fd < 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  RELOCO_UNSAFE("the call has just returned this descriptor, which nothing else closes") {
    queue_.emplace(owned_c_fd::from_raw(fd));
  }
  return {};
}

RELOCO_API result<file_watch_id> file_change_queue::add(const string &path, file_events kinds) noexcept {
  if (!is_open()) {
    return reloco::unexpected(error::not_initialized);
  }
  if (!is_path(path.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  std::uint32_t mask = 0;
  auto map = [&](file_events kind, std::uint32_t bits) noexcept { mask |= kinds.any_of(kind) ? bits : 0U; };
  map(file_events::created(), IN_CREATE);
  map(file_events::removed(), IN_DELETE | IN_DELETE_SELF);
  map(file_events::modified(), IN_MODIFY);
  map(file_events::metadata(), IN_ATTRIB);
  map(file_events::renamed_from(), IN_MOVED_FROM | IN_MOVE_SELF);
  map(file_events::renamed_to(), IN_MOVED_TO);
  if (mask == 0) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::file_watch_add, error::no_space);
  int wd = 0;
  RELOCO_UNSAFE("the path is NUL-terminated and outlives the call") {
    wd = ::inotify_add_watch(fd(), path.unsafe_c_str(), mask);
  }
  if (wd < 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  return static_cast<file_watch_id>(wd);
}

RELOCO_API result<void> file_change_queue::remove(file_watch_id id) noexcept {
  if (!is_open()) {
    return reloco::unexpected(error::not_initialized);
  }
  if (::inotify_rm_watch(fd(), static_cast<int>(id)) != 0) {
    return reloco::unexpected(errno == EINVAL ? error::not_found : detail::posix::last_error());
  }
  return {};
}

RELOCO_API optional<result<file_change>> file_change_queue::read_next() noexcept {
  for (;;) {
    if (at_ == filled_) {
      at_ = 0;
      filled_ = 0;
      ssize_t n = 0;
      do {
        RELOCO_UNSAFE("read writes at most the buffer's size into it") {
          n = ::read(fd(), buffer_.data(), buffer_.size());
        }
      } while (n < 0 && errno == EINTR);
      if (n < 0) {
        if (would_block(errno)) {
          return nullopt;
        }
        return result<file_change>(reloco::unexpected(detail::posix::last_error()));
      }
      filled_ = to_count(n);
      if (filled_ == 0) {
        return result<file_change>(reloco::unexpected(error::io_error)); // inotify has no end
      }
    }

    inotify_event event{};
    RELOCO_ASSERT(filled_ - at_ >= sizeof(event), "io: an inotify event leaves its buffer");
    RELOCO_UNSAFE("the event is inside the buffer (asserted above)") {
      std::memcpy(&event, buffer_.data() + at_, sizeof(event));
    }
    const std::size_t name_at = at_ + sizeof(event);
    RELOCO_ASSERT(event.len <= filled_ - name_at, "io: an inotify event leaves its buffer");
    at_ = name_at + event.len;

    file_change c{};
    c.watch = static_cast<file_watch_id>(event.wd);
    const std::uint32_t mask = event.mask;
    auto map = [&c, mask](std::uint32_t bits, file_events kind) noexcept {
      if ((mask & bits) != 0U) {
        c.kinds |= kind;
      }
    };
    map(IN_CREATE, file_events::created());
    map(IN_DELETE | IN_DELETE_SELF | IN_UNMOUNT, file_events::removed());
    map(IN_MODIFY, file_events::modified());
    map(IN_ATTRIB, file_events::metadata());
    map(IN_MOVED_FROM | IN_MOVE_SELF, file_events::renamed_from());
    map(IN_MOVED_TO, file_events::renamed_to());
    map(IN_Q_OVERFLOW, file_events::overflow());
    if (c.kinds.empty()) {
      continue; // IN_IGNORED: the watch ended
    }
    RELOCO_UNSAFE("the name is inside the buffer (asserted above), padded with zeros to len") {
      const auto *name = reinterpret_cast<const char *>(buffer_.data() + name_at);
      std::size_t length = 0;
      while (length < event.len && name[length] != '\0') {
        ++length;
      }
      c.name = string_view(name, length);
    }
    return result<file_change>(c);
  }
}

#elif defined(EVFILT_VNODE)

RELOCO_API result<void> file_change_queue::open(allocator_ref alloc) noexcept {
  if (is_open()) {
    return reloco::unexpected(error::busy);
  }
  RELOCO_FAULT_FAIL(fault::file_watch_open, error::too_many_open_files);
  const int kq = ::kqueue();
  if (kq < 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  (void)::fcntl(kq, F_SETFD, FD_CLOEXEC);
  RELOCO_UNSAFE("the call has just returned this descriptor, which nothing else closes") {
    queue_.emplace(owned_c_fd::from_raw(kq));
  }
  files_.emplace(alloc);
  return {};
}

RELOCO_API result<file_watch_id> file_change_queue::add(const string &path, file_events kinds) noexcept {
  if (!is_open()) {
    return reloco::unexpected(error::not_initialized);
  }
  if (!is_path(path.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
#if defined(O_EVTONLY)
  constexpr int how = O_EVTONLY | O_CLOEXEC; // does not keep a volume from being unmounted
#else
  constexpr int how = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
#endif
  int raw = -1;
  RELOCO_UNSAFE("the path is NUL-terminated and outlives the call") {
    do {
      raw = ::open(path.unsafe_c_str(), how);
    } while (raw < 0 && errno == EINTR);
  }
  if (raw < 0) {
    return reloco::unexpected(detail::posix::last_error());
  }
  RELOCO_UNSAFE("open has just returned raw, which nothing else closes; info and ev are live locals of the calls") {
    owned_c_fd file = owned_c_fd::from_raw(raw);
    struct ::stat info{};
    const bool directory = ::fstat(raw, &info) == 0 && S_ISDIR(info.st_mode);
    unsigned flags = 0;
    auto map = [&](file_events kind, unsigned bits) noexcept { flags |= kinds.any_of(kind) ? bits : 0U; };
    map(file_events::removed(), NOTE_DELETE | NOTE_REVOKE);
    map(file_events::modified(), NOTE_WRITE | NOTE_EXTEND);
    map(file_events::metadata(), NOTE_ATTRIB);
    map(file_events::renamed_from(), NOTE_RENAME);
    if (directory) { // all it says of entries that come and go
      map(file_events::created() | file_events::removed() | file_events::renamed_from() | file_events::renamed_to(),
          NOTE_WRITE);
    }
    if (flags == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    struct ::kevent ev{};
    ev.ident = static_cast<decltype(ev.ident)>(raw);
    ev.filter = EVFILT_VNODE;
    ev.flags = EV_ADD | EV_CLEAR;
    ev.fflags = flags;
    if (auto r = files_->try_push_back(std::move(file)); !r) {
      return reloco::unexpected(r.error());
    }
    int rc = 0;
    do {
      rc = ::kevent(fd(), &ev, 1, nullptr, 0, nullptr);
    } while (rc < 0 && errno == EINTR);
    if (rc < 0) {
      const error e = detail::posix::last_error();
      (void)files_->try_pop_back();
      return reloco::unexpected(e);
    }
  }
  return static_cast<file_watch_id>(raw);
}

RELOCO_API result<void> file_change_queue::remove(file_watch_id id) noexcept {
  if (!is_open()) {
    return reloco::unexpected(error::not_initialized);
  }
  vector<owned_c_fd> &files = *files_;
  for (std::size_t i = 0; i < files.size(); ++i) {
    if (files[i].borrow().as_raw() == static_cast<int>(id)) {
      return files.try_swap_remove(i); // closing the file ends its watch
    }
  }
  return reloco::unexpected(error::not_found);
}

RELOCO_API optional<result<file_change>> file_change_queue::read_next() noexcept {
  struct ::kevent ev{};
  const struct ::timespec now{};
  int n = 0;
  do {
    RELOCO_UNSAFE("ev has room for the one event asked for, and now is a live local") {
      n = ::kevent(fd(), nullptr, 0, &ev, 1, &now);
    }
  } while (n < 0 && errno == EINTR);
  if (n < 0) {
    return result<file_change>(reloco::unexpected(detail::posix::last_error()));
  }
  if (n == 0) {
    return nullopt;
  }
  file_change c{};
  c.watch = static_cast<file_watch_id>(ev.ident);
  auto map = [&](unsigned bits, file_events kind) noexcept {
    if ((ev.fflags & bits) != 0U) {
      c.kinds |= kind;
    }
  };
  map(NOTE_DELETE | NOTE_REVOKE, file_events::removed());
  map(NOTE_WRITE | NOTE_EXTEND, file_events::modified());
  map(NOTE_ATTRIB, file_events::metadata());
  map(NOTE_RENAME, file_events::renamed_from());
  return result<file_change>(c);
}

#else

RELOCO_API result<void> file_change_queue::open(allocator_ref) noexcept {
  return reloco::unexpected(error::unsupported_operation);
}
RELOCO_API result<file_watch_id> file_change_queue::add(const string &, file_events) noexcept {
  return reloco::unexpected(error::not_initialized);
}
RELOCO_API result<void> file_change_queue::remove(file_watch_id) noexcept {
  return reloco::unexpected(error::not_initialized);
}
RELOCO_API optional<result<file_change>> file_change_queue::read_next() noexcept {
  return result<file_change>(reloco::unexpected(error::not_initialized));
}

#endif

} // namespace reloco::io::detail::fd

#endif // RELOCO_IO_HAS_IOCP
