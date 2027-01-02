// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file c_fd.hpp
 * @brief `basic_c_fd`, a borrowed file descriptor, and `basic_owned_c_fd`, one that closes itself, over a system
 * traits struct; `c_fd`/`owned_c_fd` use POSIX.
 *
 * Every system call goes through `System`, a traits struct with static functions that report failure in their
 * `result`, so a kernel can plug in its own calls (`_kern_open`, ...) without `errno`:
 *
 * @code
 * struct my_fd_system {
 *   // Opens the NUL-terminated path; returns the new descriptor. May be RELOCO_UNSAFE (it takes a raw pointer).
 *   static reloco::result<int> open(const char *path, const reloco::fd_open_options &options) noexcept;
 *   // Reads or writes at most the span's size; 0 from read is the end of the file.
 *   static reloco::result<std::size_t> read(int fd, reloco::span<std::byte> out) noexcept;
 *   static reloco::result<std::size_t> write(int fd, reloco::span<const std::byte> bytes) noexcept;
 *   // Closes the descriptor; it is gone afterwards even when this fails.
 *   static reloco::result<void> close(int fd) noexcept;
 *   // Optional, each needed only by the member of basic_c_fd that calls it; all may fail with error::interrupted.
 *   static reloco::result<std::size_t> read_at(int fd, std::uint64_t offset, reloco::span<std::byte> out) noexcept;
 *   static reloco::result<std::size_t> write_at(int fd, std::uint64_t offset,
 *                                               reloco::span<const std::byte> bytes) noexcept;
 *   static reloco::result<std::uint64_t> seek(int fd, reloco::seek_from position) noexcept;
 *   static reloco::result<reloco::file_metadata> metadata(int fd) noexcept;
 *   static reloco::result<void> set_size(int fd, std::uint64_t size) noexcept;
 *   static reloco::result<void> sync(int fd, bool metadata_too) noexcept;
 *   static reloco::result<int> duplicate(int fd) noexcept; // a new descriptor for the same open file
 *   // Optional: standard_input, standard_output and standard_error (static constexpr int), for in(), out(), err().
 * };
 * @endcode
 *
 * `read` and `write` may fail with `error::interrupted`; `write_all` tries again then, as Rust's does.
 *
 * `posix_fd_system`, `c_fd` and `owned_c_fd` exist only with `RELOCO_HAS_POSIX_FD` (see `detail/compat.hpp`).
 */

#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "detail/read_to_end.hpp"
#include "error.hpp"
#include "fault_points.hpp"
#include "fmt.hpp"
#include "lifetime.hpp"
#include "phantom_borrow.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include <cstddef>
#include <cstdint>
#include <utility>

#if RELOCO_HAS_POSIX_FD
#include "error_errno.hpp"
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace reloco {

/**
 * @brief How `basic_owned_c_fd::open` opens a file, matching Rust's `OpenOptions`.
 *
 * At least one of `read`, `write` and `append` must be set; `truncate`, `create` and `create_new` need `write` or
 * `append` (not `truncate` with `append`). `create_new` fails if the file exists. `permissions` applies to a file
 * that is created.
 */
struct fd_open_options {
  bool read = false;
  bool write = false;
  bool append = false;
  bool truncate = false;
  bool create = false;
  bool create_new = false;
  unsigned permissions = 0666;

  /** @brief Reading an existing file (Rust's `File::open`). */
  [[nodiscard]] static constexpr fd_open_options read_only() noexcept {
    fd_open_options o;
    o.read = true;
    return o;
  }

  /** @brief Writing a file, created or truncated (Rust's `File::create`). */
  [[nodiscard]] static constexpr fd_open_options create_truncate() noexcept {
    fd_open_options o;
    o.write = true;
    o.create = true;
    o.truncate = true;
    return o;
  }

  /** @brief Whether the combination is one `open` accepts. */
  [[nodiscard]] constexpr bool valid() const noexcept {
    if (!read && !write && !append) {
      return false;
    }
    if ((truncate || create || create_new) && !write && !append) {
      return false;
    }
    return !(truncate && append);
  }
};

/** @brief A position in a file, matching Rust's `SeekFrom`. */
class seek_from {
public:
  enum class origin : unsigned char { start, current, end };

  /** @brief @p offset bytes from the start of the file. */
  [[nodiscard]] static constexpr seek_from start(std::int64_t offset) noexcept { return {origin::start, offset}; }
  /** @brief @p offset bytes from the current position; may be negative. */
  [[nodiscard]] static constexpr seek_from current(std::int64_t offset) noexcept { return {origin::current, offset}; }
  /** @brief @p offset bytes from the end; negative for positions inside the file. */
  [[nodiscard]] static constexpr seek_from end(std::int64_t offset) noexcept { return {origin::end, offset}; }

  [[nodiscard]] constexpr origin whence() const noexcept { return whence_; }
  [[nodiscard]] constexpr std::int64_t offset() const noexcept { return offset_; }

private:
  constexpr seek_from(origin whence, std::int64_t offset) noexcept : offset_(offset), whence_(whence) {}

  std::int64_t offset_;
  origin whence_;
};

/** @brief What a descriptor or a directory entry names. */
enum class file_kind : unsigned char {
  unknown,
  regular,
  directory,
  symlink,
  block_device,
  character_device,
  fifo,
  socket
};

/** @brief What the system knows about a file, matching Rust's `Metadata`. */
struct file_metadata {
  std::uint64_t size = 0;
  file_kind kind = file_kind::unknown;
  unsigned permissions = 0; ///< The lower 12 mode bits.
  std::uint64_t device = 0; ///< With `inode`, identifies the file.
  std::uint64_t inode = 0;
  std::uint64_t links = 0;
  unsigned user = 0;
  unsigned group = 0;
  std::int64_t modified_seconds = 0; ///< Since 1970-01-01 UTC.
  std::uint32_t modified_nanoseconds = 0;
};

template <typename System> class basic_owned_c_fd;

/**
 * @brief A borrowed, open file descriptor, matching Rust's `BorrowedFd`.
 *
 * Copying it copies the borrow. `from_raw` is unsafe: nothing proves a number names an open descriptor, or that it
 * stays open while the handle is used. Get one safely from `basic_owned_c_fd::borrow()`, or `in()`, `out()` and
 * `err()` where the system has standard descriptors.
 */
template <typename System> class RELOCO_POINTER basic_c_fd {
public:
  using system_type = System;

  /** @brief Borrows @p fd, which must not be negative. */
  RELOCO_UNSAFE("callers pass an open descriptor that stays open while the handle, and every sink made from it, is "
                "used")
  [[nodiscard]] static basic_c_fd from_raw(int fd) noexcept {
    RELOCO_ASSERT(fd >= 0, "c_fd::from_raw: negative descriptor");
    return basic_c_fd(fd);
  }

  /** @brief Standard input; needs `System::standard_input`. */
  template <typename S = System> [[nodiscard]] static basic_c_fd in() noexcept { return basic_c_fd(S::standard_input); }
  /** @brief Standard output; needs `System::standard_output`. */
  template <typename S = System> [[nodiscard]] static basic_c_fd out() noexcept {
    return basic_c_fd(S::standard_output);
  }
  /** @brief Standard error; needs `System::standard_error`. */
  template <typename S = System> [[nodiscard]] static basic_c_fd err() noexcept {
    return basic_c_fd(S::standard_error);
  }

  /** @brief The descriptor number, for system calls; using it is up to the caller, as with Rust's `as_raw_fd`. */
  [[nodiscard]] int as_raw() const noexcept { return fd_; }

  /** @brief Reads up to `out.size()` bytes into @p out; 0 at the end of the file. */
  result<std::size_t> read(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_read, error::io_error);
    return System::read(fd_, out);
  }

  /**
   * @brief Reads to the end, appending to @p out (Rust's `Read::read_to_end`); the bytes appended. Each read goes
   * straight into @p out's spare capacity, which doubles when full. What was read stays in @p out on an error.
   */
  template <typename T> result<std::size_t> read_to_end(vector<T> &out) const noexcept {
    return detail::read_to_end(out, [this](span<std::byte> to) noexcept { return read(to); });
  }

  /** @brief Writes up to `bytes.size()` bytes; returns how many were written. */
  result<std::size_t> write(span<const std::byte> bytes) const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_write, error::no_space);
    return System::write(fd_, bytes);
  }

  /**
   * @brief Writes all of @p bytes, trying again after `error::interrupted`; `error::io_error` when a write takes
   * nothing.
   */
  result<void> write_all(span<const std::byte> bytes) const noexcept {
    while (!bytes.empty()) {
      const result<std::size_t> n = write(bytes);
      if (!n) {
        if (n.error() == error::interrupted) {
          continue;
        }
        return reloco::unexpected(n.error());
      }
      if (*n == 0 || *n > bytes.size()) {
        return reloco::unexpected(error::io_error);
      }
      bytes = bytes.subspan(*n);
    }
    return {};
  }

  /** @brief Writes all of @p text (see the byte overload). */
  result<void> write_all(string_view text) const noexcept { return write_all(span<const char>(text).as_bytes()); }

  /**
   * @brief Reads up to `out.size()` bytes from @p offset, leaving the file position alone (`pread`; Rust's
   * `FileExt::read_at`); 0 at the end of the file.
   */
  result<std::size_t> read_at(std::uint64_t offset, span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_read, error::io_error);
    return uninterrupted([&]() noexcept { return System::read_at(fd_, offset, out); });
  }

  /** @brief Fills @p out from @p offset; `error::out_of_range` if the file ends first. */
  result<void> read_exact_at(std::uint64_t offset, span<std::byte> out) const noexcept {
    while (!out.empty()) {
      const result<std::size_t> n = read_at(offset, out);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) {
        return reloco::unexpected(error::out_of_range);
      }
      if (*n > out.size()) {
        return reloco::unexpected(error::io_error);
      }
      out = out.subspan(*n);
      offset += *n;
    }
    return {};
  }

  /** @brief Writes up to `bytes.size()` bytes at @p offset, leaving the file position alone (`pwrite`). */
  result<std::size_t> write_at(std::uint64_t offset, span<const std::byte> bytes) const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_write, error::no_space);
    return uninterrupted([&]() noexcept { return System::write_at(fd_, offset, bytes); });
  }

  /** @brief Writes all of @p bytes at @p offset; `error::io_error` when a write takes nothing. */
  result<void> write_all_at(std::uint64_t offset, span<const std::byte> bytes) const noexcept {
    while (!bytes.empty()) {
      const result<std::size_t> n = write_at(offset, bytes);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0 || *n > bytes.size()) {
        return reloco::unexpected(error::io_error);
      }
      bytes = bytes.subspan(*n);
      offset += *n;
    }
    return {};
  }

  /** @brief Moves the file position, which duplicates of the descriptor share; the new position from the start. */
  result<std::uint64_t> seek(seek_from position) const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_seek, error::io_error);
    return System::seek(fd_, position);
  }

  /** @brief The size, kind, permissions, ... of the open file. */
  [[nodiscard]] result<file_metadata> metadata() const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_metadata, error::io_error);
    return System::metadata(fd_);
  }

  /**
   * @brief Truncates the file to @p size bytes or extends it with zeros (Rust's `File::set_len`). Shrinking a file
   * that is mapped makes touching the lost pages raise `SIGBUS` (see memory_map.hpp).
   */
  result<void> set_size(std::uint64_t size) const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_resize, error::no_space);
    return uninterrupted([&]() noexcept { return System::set_size(fd_, size); });
  }

  /** @brief Waits until the file's contents and metadata are on the storage device. */
  result<void> sync_all() const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_sync, error::io_error);
    return uninterrupted([&]() noexcept { return System::sync(fd_, true); });
  }

  /** @brief As `sync_all`, but may skip metadata not needed to read the contents back. */
  result<void> sync_data() const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_sync, error::io_error);
    return uninterrupted([&]() noexcept { return System::sync(fd_, false); });
  }

  /** @brief A new descriptor for the same open file, sharing its position (Rust's `File::try_clone`). */
  [[nodiscard]] result<basic_owned_c_fd<System>> try_clone() const noexcept {
    RELOCO_FAULT_FAIL(fault::fd_duplicate, error::too_many_open_files);
    const result<int> fd = System::duplicate(fd_);
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    RELOCO_UNSAFE("System::duplicate returned a new descriptor that only the result will close") {
      return basic_owned_c_fd<System>::from_raw(*fd);
    }
  }

  /**
   * @brief A sink that writes to the descriptor with `write_all`; write errors are dropped, as `sink` has no way to
   * report them.
   *
   * The sink keeps the descriptor, not this handle: it may outlive the handle, but not the descriptor being open.
   */
  [[nodiscard]] sink as_sink() const noexcept {
    RELOCO_UNSAFE("the context holds the descriptor number, not an address; write_text turns it back into an int") {
      // NOLINTNEXTLINE(performance-no-int-to-ptr): the descriptor is stored in the context, never dereferenced
      return sink{reinterpret_cast<void *>(static_cast<std::intptr_t>(fd_)), &write_text};
    }
  }

private:
  friend class basic_owned_c_fd<System>;

  explicit basic_c_fd(int fd) noexcept : fd_(fd) {}
  basic_c_fd(int fd, const basic_owned_c_fd<System> &owner RELOCO_LIFETIMEBOUND) noexcept : fd_(fd), owner_(owner) {}

  // Calls f again for as long as a signal interrupts it.
  template <typename F> static auto uninterrupted(F f) noexcept {
    for (;;) {
      auto r = f();
      if (r || r.error() != error::interrupted) {
        return r;
      }
    }
  }

  RELOCO_UNSAFE("only as_sink stores this trampoline, beside the number of an open descriptor")
  static void write_text(void *ctx, string_view text) noexcept {
    (void)basic_c_fd(static_cast<int>(reinterpret_cast<std::intptr_t>(ctx))).write_all(text);
  }

  int fd_;
  // The owner this handle borrows, when it came from one (Rust's BorrowedFd<'fd>); empty for from_raw and the
  // standard descriptors.
  RELOCO_NO_UNIQUE_ADDRESS phantom_borrow<basic_owned_c_fd<System>> owner_{};
};

/**
 * @brief An open file descriptor that this object owns and closes, matching Rust's `OwnedFd` (and `File`).
 *
 * Move-only. `borrow()` lends it out as a `basic_c_fd`. The destructor closes the descriptor and drops any error;
 * call `close()` to see it.
 */
template <typename System> class RELOCO_OWNER basic_owned_c_fd {
public:
  using system_type = System;
  using borrowed_type = basic_c_fd<System>;

  /**
   * @brief Opens @p path. `error::invalid_argument` for options `valid()` rejects or a path holding a NUL;
   * otherwise what `System::open` reports.
   */
  template <typename TraitsT>
  [[nodiscard]] static result<basic_owned_c_fd> open(const basic_string<char, TraitsT> &path,
                                                     const fd_open_options &options) noexcept {
    if (!options.valid()) {
      return reloco::unexpected(error::invalid_argument);
    }
    for (char c : path) {
      if (c == '\0') {
        return reloco::unexpected(error::invalid_argument); // the system would see a shorter path
      }
    }
    RELOCO_FAULT_FAIL(fault::fd_open, error::permission_denied);
    result<int> fd = reloco::unexpected(error::io_error);
    RELOCO_UNSAFE("unsafe_c_str is NUL-terminated, and path outlives the call") {
      fd = System::open(path.unsafe_c_str(), options);
    }
    if (!fd) {
      return reloco::unexpected(fd.error());
    }
    RELOCO_UNSAFE("System::open returned a new descriptor that only this object will close") {
      return basic_owned_c_fd(*fd);
    }
  }

  /** @brief Takes ownership of @p fd, which must not be negative. */
  RELOCO_UNSAFE("callers pass an open descriptor that nothing else closes")
  [[nodiscard]] static basic_owned_c_fd from_raw(int fd) noexcept {
    RELOCO_UNSAFE("callers pass an open descriptor that nothing else closes") {
      RELOCO_ASSERT(fd >= 0, "owned_c_fd::from_raw: negative descriptor");
      return basic_owned_c_fd(fd);
    }
  }

  basic_owned_c_fd(basic_owned_c_fd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  basic_owned_c_fd &operator=(basic_owned_c_fd &&other) noexcept {
    if (this != &other) {
      (void)release();
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  basic_owned_c_fd(const basic_owned_c_fd &) = delete;
  basic_owned_c_fd &operator=(const basic_owned_c_fd &) = delete;
  ~basic_owned_c_fd() { (void)release(); }

  /** @brief Whether it still owns a descriptor (not moved from or closed). */
  [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }

  /** @brief Lends the descriptor out; the handle, and sinks made from it, must not outlive this object's descriptor. */
  [[nodiscard]] borrowed_type borrow() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(fd_ >= 0, "owned_c_fd::borrow: no descriptor");
    return borrowed_type(fd_, *this);
  }

  /** @brief Closes the descriptor, reporting what `System::close` reports; a no-op without one. */
  result<void> close() noexcept {
    const result<void> closed = release();
    RELOCO_FAULT_FAIL(fault::fd_close, error::io_error);
    return closed;
  }

private:
  /** Closes it. What ends without `close` has nobody to tell of an error, so there is no fault point here. */
  result<void> release() noexcept {
    const int fd = std::exchange(fd_, -1);
    if (fd < 0) {
      return {};
    }
    return System::close(fd);
  }

  RELOCO_UNSAFE("adopts fd: callers pass an open descriptor that nothing else closes")
  explicit basic_owned_c_fd(int fd) noexcept : fd_(fd) {}

  int fd_;
};

#if RELOCO_HAS_POSIX_FD

/** @brief `System` for `basic_c_fd` over POSIX `open`, `read`, `write` and `close`; descriptors are close-on-exec. */
struct posix_fd_system {
  static constexpr int standard_input = 0;
  static constexpr int standard_output = 1;
  static constexpr int standard_error = 2;

  /** @brief The `open` flags for @p options, which must be `valid()`; always with `O_CLOEXEC`. */
  [[nodiscard]] static int open_flags(const fd_open_options &options) noexcept {
    int flags = O_CLOEXEC;
    if (options.read && !options.write && !options.append) {
      flags |= O_RDONLY;
    } else if (!options.read) {
      flags |= O_WRONLY;
    } else {
      flags |= O_RDWR;
    }
    if (options.append) {
      flags |= O_APPEND;
    }
    if (options.truncate) {
      flags |= O_TRUNC;
    }
    if (options.create_new) {
      flags |= O_CREAT | O_EXCL;
    } else if (options.create) {
      flags |= O_CREAT;
    }
    return flags;
  }

  RELOCO_UNSAFE("callers pass a NUL-terminated path")
  static result<int> open(const char *path, const fd_open_options &options) noexcept {
    RELOCO_UNSAFE("callers pass a NUL-terminated path") {
      const int flags = open_flags(options);
      for (;;) {
        const int fd = ::open(path, flags, static_cast<mode_t>(options.permissions));
        if (fd >= 0) {
          return fd;
        }
        if (errno != EINTR) {
          return reloco::unexpected(from_errno(errno));
        }
      }
    }
  }

  static result<std::size_t> read(int fd, span<std::byte> out) noexcept {
    ssize_t n = 0;
    RELOCO_UNSAFE("read writes at most out.size() bytes of out") { n = ::read(fd, out.data(), out.size()); }
    if (n < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return static_cast<std::size_t>(n);
  }

  static result<std::size_t> write(int fd, span<const std::byte> bytes) noexcept {
    ssize_t n = 0;
    RELOCO_UNSAFE("write reads at most bytes.size() bytes of bytes") { n = ::write(fd, bytes.data(), bytes.size()); }
    if (n < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return static_cast<std::size_t>(n);
  }

  static result<std::size_t> read_at(int fd, std::uint64_t offset, span<std::byte> out) noexcept {
    if (offset > max_offset) {
      return reloco::unexpected(error::out_of_range);
    }
    ssize_t n = 0;
    RELOCO_UNSAFE("pread writes at most out.size() bytes of out") {
      n = ::pread(fd, out.data(), out.size(), static_cast<off_t>(offset));
    }
    if (n < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return static_cast<std::size_t>(n);
  }

  static result<std::size_t> write_at(int fd, std::uint64_t offset, span<const std::byte> bytes) noexcept {
    if (offset > max_offset) {
      return reloco::unexpected(error::out_of_range);
    }
    ssize_t n = 0;
    RELOCO_UNSAFE("pwrite reads at most bytes.size() bytes of bytes") {
      n = ::pwrite(fd, bytes.data(), bytes.size(), static_cast<off_t>(offset));
    }
    if (n < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return static_cast<std::size_t>(n);
  }

  static result<std::uint64_t> seek(int fd, seek_from position) noexcept {
    if (position.offset() > std::numeric_limits<off_t>::max() ||
        position.offset() < std::numeric_limits<off_t>::min()) {
      return reloco::unexpected(error::out_of_range);
    }
    const int whence = position.whence() == seek_from::origin::start     ? SEEK_SET
                       : position.whence() == seek_from::origin::current ? SEEK_CUR
                                                                         : SEEK_END;
    const off_t at = ::lseek(fd, static_cast<off_t>(position.offset()), whence);
    if (at < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return static_cast<std::uint64_t>(at);
  }

  static result<file_metadata> metadata(int fd) noexcept {
    struct stat info = {};
    RELOCO_UNSAFE("fstat fills info") {
      if (::fstat(fd, &info) != 0) {
        return reloco::unexpected(from_errno(errno));
      }
    }
    return to_metadata(info);
  }

  /** @brief A `stat` result as `file_metadata`. */
  [[nodiscard]] static file_metadata to_metadata(const struct stat &info) noexcept {
    file_metadata m;
    m.size = static_cast<std::uint64_t>(info.st_size);
    m.kind = kind_of(info.st_mode);
    m.permissions = static_cast<unsigned>(info.st_mode) & 07777U;
    m.device = static_cast<std::uint64_t>(info.st_dev);
    m.inode = static_cast<std::uint64_t>(info.st_ino);
    m.links = static_cast<std::uint64_t>(info.st_nlink);
    m.user = info.st_uid;
    m.group = info.st_gid;
#if defined(__APPLE__)
    const struct timespec modified = info.st_mtimespec;
#else
    const struct timespec modified = info.st_mtim;
#endif
    m.modified_seconds = static_cast<std::int64_t>(modified.tv_sec);
    m.modified_nanoseconds = static_cast<std::uint32_t>(modified.tv_nsec);
    return m;
  }

  static result<void> set_size(int fd, std::uint64_t size) noexcept {
    if (size > max_offset) {
      return reloco::unexpected(error::out_of_range);
    }
    return check(::ftruncate(fd, static_cast<off_t>(size)));
  }

  static result<void> sync(int fd, bool metadata_too) noexcept {
#if defined(__APPLE__)
    // fsync leaves the data in the drive's cache on macOS.
    (void)metadata_too;
    return check(::fcntl(fd, F_FULLFSYNC));
#else
    return check(metadata_too ? ::fsync(fd) : ::fdatasync(fd));
#endif
  }

  static result<int> duplicate(int fd) noexcept {
    // Not below 3, so the copy never becomes a standard descriptor.
    const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (copy < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return copy;
  }

  static result<void> close(int fd) noexcept {
    // The descriptor is released even when close fails; EINTR is not a failure (retrying could close another one).
    if (::close(fd) != 0 && errno != EINTR) {
      return reloco::unexpected(from_errno(errno));
    }
    return {};
  }

private:
  static constexpr auto max_offset = static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());

  static result<void> check(int r) noexcept {
    if (r < 0) {
      return reloco::unexpected(from_errno(errno));
    }
    return {};
  }

  static file_kind kind_of(mode_t mode) noexcept {
    switch (mode & S_IFMT) {
    case S_IFREG:
      return file_kind::regular;
    case S_IFDIR:
      return file_kind::directory;
    case S_IFLNK:
      return file_kind::symlink;
    case S_IFBLK:
      return file_kind::block_device;
    case S_IFCHR:
      return file_kind::character_device;
    case S_IFIFO:
      return file_kind::fifo;
    case S_IFSOCK:
      return file_kind::socket;
    default:
      return file_kind::unknown;
    }
  }
};

/** @brief A borrowed POSIX file descriptor. */
using c_fd = basic_c_fd<posix_fd_system>;
/** @brief A POSIX file descriptor that closes itself. */
using owned_c_fd = basic_owned_c_fd<posix_fd_system>;

#endif // RELOCO_HAS_POSIX_FD

} // namespace reloco
