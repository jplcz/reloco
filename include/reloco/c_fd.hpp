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
  result<std::size_t> read(span<std::byte> out) const noexcept { return System::read(fd_, out); }

  /**
   * @brief Reads to the end, appending to @p out (Rust's `Read::read_to_end`); the bytes appended. Each read goes
   * straight into @p out's spare capacity, which doubles when full. What was read stays in @p out on an error.
   */
  template <typename T> result<std::size_t> read_to_end(vector<T> &out) const noexcept {
    return detail::read_to_end(out, [this](span<std::byte> to) noexcept { return read(to); });
  }

  /** @brief Writes up to `bytes.size()` bytes; returns how many were written. */
  result<std::size_t> write(span<const std::byte> bytes) const noexcept { return System::write(fd_, bytes); }

  /**
   * @brief Writes all of @p bytes, trying again after `error::interrupted`; `error::io_error` when a write takes
   * nothing.
   */
  result<void> write_all(span<const std::byte> bytes) const noexcept {
    while (!bytes.empty()) {
      const result<std::size_t> n = System::write(fd_, bytes);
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
    RELOCO_ASSERT(fd >= 0, "owned_c_fd::from_raw: negative descriptor");
    return basic_owned_c_fd(fd);
  }

  basic_owned_c_fd(basic_owned_c_fd &&other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
  basic_owned_c_fd &operator=(basic_owned_c_fd &&other) noexcept {
    if (this != &other) {
      (void)close();
      fd_ = std::exchange(other.fd_, -1);
    }
    return *this;
  }
  basic_owned_c_fd(const basic_owned_c_fd &) = delete;
  basic_owned_c_fd &operator=(const basic_owned_c_fd &) = delete;
  ~basic_owned_c_fd() { (void)close(); }

  /** @brief Whether it still owns a descriptor (not moved from or closed). */
  [[nodiscard]] explicit operator bool() const noexcept { return fd_ >= 0; }

  /** @brief Lends the descriptor out; the handle, and sinks made from it, must not outlive this object's descriptor. */
  [[nodiscard]] borrowed_type borrow() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(fd_ >= 0, "owned_c_fd::borrow: no descriptor");
    return borrowed_type(fd_, *this);
  }

  /** @brief Closes the descriptor, reporting what `System::close` reports; a no-op without one. */
  result<void> close() noexcept {
    const int fd = std::exchange(fd_, -1);
    if (fd < 0) {
      return {};
    }
    return System::close(fd);
  }

private:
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

  RELOCO_UNSAFE("callers pass a NUL-terminated path")
  static result<int> open(const char *path, const fd_open_options &options) noexcept {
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

  static result<void> close(int fd) noexcept {
    // The descriptor is released even when close fails; EINTR is not a failure (retrying could close another one).
    if (::close(fd) != 0 && errno != EINTR) {
      return reloco::unexpected(from_errno(errno));
    }
    return {};
  }
};

/** @brief A borrowed POSIX file descriptor. */
using c_fd = basic_c_fd<posix_fd_system>;
/** @brief A POSIX file descriptor that closes itself. */
using owned_c_fd = basic_owned_c_fd<posix_fd_system>;

#endif // RELOCO_HAS_POSIX_FD

} // namespace reloco
