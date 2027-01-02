// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file filesystem.hpp
 * @brief Directories and paths: listing, creating, renaming and removing. Empty unless `RELOCO_HAS_POSIX_OS`.
 *
 * Every function has an `_at` form that resolves a relative path from an open directory. Use it to work inside a
 * directory that others may rename or replace meanwhile: the descriptor keeps naming the same one. An absolute path,
 * `..` or a symbolic link can still lead out of it.
 *
 * Paths that are empty or hold a NUL give `error::invalid_argument`.
 *
 * @code
 * auto dir = reloco::posix::directory::open(path);
 * for (;;) {
 *   auto entry = dir->next();       // result<optional<directory_entry>>
 *   if (!entry || !*entry) break;   // an error, or the end
 *   use((*entry)->name());          // valid until the next call of next()
 * }
 * @endcode
 */

#include "syscall.hpp"

#if RELOCO_HAS_POSIX_OS

#include "../optional.hpp"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <utility>

namespace reloco::posix {

namespace detail {

[[nodiscard]] inline result<owned_c_fd> open_from(int dir, const string &path, int flags,
                                                  unsigned permissions) noexcept {
  if (!is_c_text(path.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::path_open, error::permission_denied);
  RELOCO_UNSAFE("the path is NUL-terminated and outlives the call, and the descriptor is new") {
    return adopt(retry([&]() noexcept {
      return ::openat(dir, path.unsafe_c_str(), flags | O_CLOEXEC, static_cast<mode_t>(permissions));
    }));
  }
}

[[nodiscard]] inline result<file_metadata> metadata_from(int dir, const string &path, int flags) noexcept {
  if (!is_c_text(path.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::path_metadata, error::permission_denied);
  struct stat info = {};
  RELOCO_UNSAFE("the path is NUL-terminated and outlives the call, which fills info") {
    if (::fstatat(dir, path.unsafe_c_str(), &info, flags) != 0) {
      return reloco::unexpected(from_errno(errno));
    }
  }
  return posix_fd_system::to_metadata(info);
}

inline result<void> create_directory_from(int dir, const string &path, unsigned permissions) noexcept {
  if (!is_c_text(path.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::path_create, error::no_space);
  RELOCO_UNSAFE("the path is NUL-terminated and outlives the call") {
    return check(::mkdirat(dir, path.unsafe_c_str(), static_cast<mode_t>(permissions)));
  }
}

inline result<void> remove_from(int dir, const string &path, int flags) noexcept {
  if (!is_c_text(path.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::path_remove, error::permission_denied);
  RELOCO_UNSAFE("the path is NUL-terminated and outlives the call") {
    return check(::unlinkat(dir, path.unsafe_c_str(), flags));
  }
}

inline result<void> rename_from(int from_dir, const string &from, int to_dir, const string &to) noexcept {
  if (!is_c_text(from.view()) || !is_c_text(to.view())) {
    return reloco::unexpected(error::invalid_argument);
  }
  RELOCO_FAULT_FAIL(fault::path_rename, error::no_space);
  RELOCO_UNSAFE("both paths are NUL-terminated and outlive the call") {
    return check(::renameat(from_dir, from.unsafe_c_str(), to_dir, to.unsafe_c_str()));
  }
}

} // namespace detail

/** @brief Opens @p path relative to @p dir; as `owned_c_fd::open` otherwise. */
[[nodiscard]] inline result<owned_c_fd> open_at(c_fd dir, const string &path, const fd_open_options &options) noexcept {
  if (!options.valid()) {
    return reloco::unexpected(error::invalid_argument);
  }
  return detail::open_from(dir.as_raw(), path, posix_fd_system::open_flags(options), options.permissions);
}

/** @brief Opens a directory, as the starting point for the `_at` functions; `error::not_a_directory` otherwise. */
[[nodiscard]] inline result<owned_c_fd> open_directory(const string &path) noexcept {
  return detail::open_from(AT_FDCWD, path, O_RDONLY | O_DIRECTORY, 0);
}
[[nodiscard]] inline result<owned_c_fd> open_directory_at(c_fd dir, const string &path) noexcept {
  return detail::open_from(dir.as_raw(), path, O_RDONLY | O_DIRECTORY, 0);
}

/** @brief What the system knows about the file at @p path, following symbolic links. */
[[nodiscard]] inline result<file_metadata> metadata(const string &path) noexcept {
  return detail::metadata_from(AT_FDCWD, path, 0);
}
[[nodiscard]] inline result<file_metadata> metadata_at(c_fd dir, const string &path) noexcept {
  return detail::metadata_from(dir.as_raw(), path, 0);
}

/** @brief As `metadata`, but about a symbolic link itself if @p path is one. */
[[nodiscard]] inline result<file_metadata> symlink_metadata(const string &path) noexcept {
  return detail::metadata_from(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW);
}
[[nodiscard]] inline result<file_metadata> symlink_metadata_at(c_fd dir, const string &path) noexcept {
  return detail::metadata_from(dir.as_raw(), path, AT_SYMLINK_NOFOLLOW);
}

/** @brief Creates one directory; its parent must exist. */
inline result<void> create_directory(const string &path, unsigned permissions = 0777) noexcept {
  return detail::create_directory_from(AT_FDCWD, path, permissions);
}
inline result<void> create_directory_at(c_fd dir, const string &path, unsigned permissions = 0777) noexcept {
  return detail::create_directory_from(dir.as_raw(), path, permissions);
}

/** @brief Removes an empty directory. */
inline result<void> remove_directory(const string &path) noexcept {
  return detail::remove_from(AT_FDCWD, path, AT_REMOVEDIR);
}
inline result<void> remove_directory_at(c_fd dir, const string &path) noexcept {
  return detail::remove_from(dir.as_raw(), path, AT_REMOVEDIR);
}

/** @brief Removes a file's name (a symbolic link's own); its contents go with the last name and open descriptor. */
inline result<void> remove_file(const string &path) noexcept { return detail::remove_from(AT_FDCWD, path, 0); }
inline result<void> remove_file_at(c_fd dir, const string &path) noexcept {
  return detail::remove_from(dir.as_raw(), path, 0);
}

/** @brief Renames @p from to @p to, replacing a file there in one step; both must be on one filesystem. */
inline result<void> rename(const string &from, const string &to) noexcept {
  return detail::rename_from(AT_FDCWD, from, AT_FDCWD, to);
}
inline result<void> rename_at(c_fd from_dir, const string &from, c_fd to_dir, const string &to) noexcept {
  return detail::rename_from(from_dir.as_raw(), from, to_dir.as_raw(), to);
}

/** @brief One name in a directory. It borrows the `directory`, whose next `next()` invalidates it. */
class RELOCO_POINTER directory_entry {
public:
  /** @brief The name alone, without the directory's path. */
  [[nodiscard]] string_view name() const noexcept { return name_; }
  /** @brief What it names, a symbolic link not being followed; `unknown` where the filesystem does not say. */
  [[nodiscard]] file_kind kind() const noexcept { return kind_; }
  [[nodiscard]] std::uint64_t inode() const noexcept { return inode_; }

private:
  friend class directory;
  directory_entry(string_view name RELOCO_LIFETIMEBOUND, file_kind kind, std::uint64_t inode) noexcept
      : name_(name), kind_(kind), inode_(inode) {}

  string_view name_;
  file_kind kind_;
  std::uint64_t inode_;
};

/** @brief Lists a directory, matching Rust's `ReadDir`: in no particular order, without `.` and `..`. Move-only. */
class RELOCO_OWNER directory {
public:
  [[nodiscard]] static result<directory> open(const string &path) noexcept { return from(open_directory(path)); }
  [[nodiscard]] static result<directory> open_at(c_fd dir, const string &path) noexcept {
    return from(open_directory_at(dir, path));
  }

  directory(directory &&other) noexcept : stream_(std::exchange(other.stream_, nullptr)) {}
  directory &operator=(directory &&other) noexcept {
    if (this != &other) {
      close();
      stream_ = std::exchange(other.stream_, nullptr);
    }
    return *this;
  }
  directory(const directory &) = delete;
  directory &operator=(const directory &) = delete;
  ~directory() { close(); }

  /** @brief The next entry, or nothing at the end (and when moved from). It is valid until this is called again. */
  [[nodiscard]] result<optional<directory_entry>> next() noexcept RELOCO_LIFETIMEBOUND {
    while (stream_ != nullptr) {
      RELOCO_UNSAFE("stream_ is open and used only through this object; the entry readdir returns stays valid until "
                    "the next call, which needs this object again") {
        errno = 0; // the only way to tell an error from the end
        const struct dirent *const found = ::readdir(stream_);
        if (found == nullptr) {
          if (errno != 0) {
            return reloco::unexpected(from_errno(errno));
          }
          break;
        }
        const char *const text = found->d_name;
        const string_view name(text, std::strlen(text));
        if (name == string_view(".") || name == string_view("..")) {
          continue;
        }
        return optional<directory_entry>(
            directory_entry(name, kind_of(*found), static_cast<std::uint64_t>(found->d_ino)));
      }
    }
    return optional<directory_entry>();
  }

private:
  RELOCO_UNSAFE("adopts stream: callers pass an open one that nothing else closes")
  explicit directory(DIR *stream) noexcept : stream_(stream) {}

  static result<directory> from(result<owned_c_fd> fd) noexcept {
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    RELOCO_FAULT_FAIL(fault::fd_duplicate, error::too_many_open_files);
    // fdopendir takes over a descriptor, but only when it succeeds; it gets a copy, so fd always closes itself.
    const result<int> copy = posix_fd_system::duplicate(fd->borrow().as_raw());
    if (!copy) {
      return reloco::unexpected(copy.error());
    }
    RELOCO_UNSAFE("copy is a new descriptor, owned by the stream, or closed here if there is none") {
      DIR *const stream = ::fdopendir(*copy);
      if (stream == nullptr) {
        const error e = from_errno(errno);
        (void)posix_fd_system::close(*copy);
        return reloco::unexpected(e);
      }
      return directory(stream);
    }
  }

  static file_kind kind_of(const struct dirent &entry) noexcept {
#if defined(DT_UNKNOWN)
    switch (entry.d_type) {
    case DT_REG:
      return file_kind::regular;
    case DT_DIR:
      return file_kind::directory;
    case DT_LNK:
      return file_kind::symlink;
    case DT_BLK:
      return file_kind::block_device;
    case DT_CHR:
      return file_kind::character_device;
    case DT_FIFO:
      return file_kind::fifo;
    case DT_SOCK:
      return file_kind::socket;
    default:
      return file_kind::unknown;
    }
#else
    (void)entry;
    return file_kind::unknown;
#endif
  }

  void close() noexcept {
    DIR *const stream = std::exchange(stream_, nullptr);
    if (stream != nullptr) {
      RELOCO_UNSAFE("stream is open, and this object no longer refers to it") { (void)::closedir(stream); }
    }
  }

  DIR *stream_; // null once moved from
};

} // namespace reloco::posix

#endif // RELOCO_HAS_POSIX_OS
