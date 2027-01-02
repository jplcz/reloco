// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file c_file.hpp
 * @brief `c_file`, a borrowed C stdio stream, and `owned_c_file`, one that closes itself.
 *
 * Only with `RELOCO_HAS_STDIO` (see `detail/compat.hpp`); otherwise the header declares nothing. */

#include "detail/compat.hpp"

#if RELOCO_HAS_STDIO

#include "detail/assert.hpp"
#include "detail/read_to_end.hpp"
#include "error.hpp"
#include "error_errno.hpp"
#include "fault_points.hpp"
#include "fmt.hpp"
#include "lifetime.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "value_ptr.hpp"
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <utility>

namespace reloco {

/**
 * @brief A borrowed, open C stdio stream (`std::FILE`), matching Rust's `Stdout`/`Stderr` and a `File` made with
 * `FromRawFd`.
 *
 * `out()` and `err()` are safe, as Rust's `stdout()`/`stderr()` are: the standard streams stay open for the whole
 * program. Any other stream comes from `from_raw`, which is unsafe: nothing proves a `FILE *` is open, or stays open
 * while the handle is used. Writes go through C stdio, which locks the stream, so a handle can be shared across
 * threads.
 */
class RELOCO_POINTER c_file {
public:
  /** @brief The standard output stream (`stdout`). */
  [[nodiscard]] static c_file out() noexcept {
    RELOCO_UNSAFE("stdout is open for the whole program") { return c_file(stdout); }
  }

  /** @brief The standard error stream (`stderr`). */
  [[nodiscard]] static c_file err() noexcept {
    RELOCO_UNSAFE("stderr is open for the whole program") { return c_file(stderr); }
  }

  /** @brief Borrows @p file, which must not be null. */
  RELOCO_UNSAFE("callers pass an open FILE that stays open while the handle, and every sink made from it, is used")
  [[nodiscard]] static c_file from_raw(std::FILE *file) noexcept {
    RELOCO_ASSERT(file != nullptr, "c_file::from_raw: null FILE");
    return c_file(file);
  }

  /** @brief The stream, for C APIs; using it is up to the caller, as with Rust's `as_raw_fd`. */
  [[nodiscard]] std::FILE *as_raw() const noexcept { return file_.get(); }

  /** @brief Writes all of @p bytes; `error::io_error` when the stream takes fewer. */
  result<void> write(span<const std::byte> bytes) const noexcept {
    RELOCO_FAULT_FAIL(fault::file_write, error::no_space);
    std::size_t written = 0;
    RELOCO_UNSAFE("the stream is open (out, err or from_raw), and fwrite reads bytes.size() bytes of bytes") {
      written = std::fwrite(bytes.data(), 1, bytes.size(), file_.get());
    }
    if (written != bytes.size()) {
      return reloco::unexpected(error::io_error);
    }
    return {};
  }

  /** @brief Writes all of @p text; `error::io_error` when the stream takes fewer bytes. */
  result<void> write(string_view text) const noexcept { return write(span<const char>(text).as_bytes()); }

  /** @brief Writes one character; `error::io_error` when the stream does not take it. */
  result<void> put(char c) const noexcept {
    int status = 0;
    RELOCO_UNSAFE("the stream is open (out, err or from_raw)") {
      status = std::fputc(static_cast<unsigned char>(c), file_.get());
    }
    if (status == EOF) {
      return reloco::unexpected(error::io_error);
    }
    return {};
  }

  /**
   * @brief Reads up to `out.size()` bytes into @p out, returning how many it read: fewer only at the end of the
   * stream. `error::io_error` when the stream reports an error.
   */
  result<std::size_t> read(span<std::byte> out) const noexcept {
    RELOCO_FAULT_FAIL(fault::file_read, error::io_error);
    std::size_t got = 0;
    bool failed = false;
    RELOCO_UNSAFE("the stream is open (out, err or from_raw), and fread writes at most out.size() bytes of out") {
      got = std::fread(out.data(), 1, out.size(), file_.get());
      failed = got < out.size() && std::ferror(file_.get()) != 0;
    }
    if (failed) {
      return reloco::unexpected(error::io_error);
    }
    return got;
  }

  /**
   * @brief Reads to the end, appending to @p out (Rust's `Read::read_to_end`); the bytes appended. Each read goes
   * straight into @p out's spare capacity, which doubles when full. What was read stays in @p out on an error.
   */
  template <typename T> result<std::size_t> read_to_end(vector<T> &out) const noexcept {
    return detail::read_to_end(out, [this](span<std::byte> to) noexcept { return read(to); });
  }

  /** @brief Moves back to the start of the stream and clears its error and end-of-file flags. */
  void rewind() const noexcept {
    RELOCO_UNSAFE("the stream is open (out, err or from_raw)") { std::rewind(file_.get()); }
  }

  /** @brief Flushes buffered output; `error::io_error` when that fails. */
  result<void> flush() const noexcept {
    RELOCO_FAULT_FAIL(fault::file_flush, error::no_space);
    int status = 0;
    RELOCO_UNSAFE("the stream is open (out, err or from_raw)") { status = std::fflush(file_.get()); }
    if (status != 0) {
      return reloco::unexpected(error::io_error);
    }
    return {};
  }

  /**
   * @brief A sink that writes to the stream; write errors are dropped, as `sink` has no way to report them.
   *
   * The sink keeps the stream, not this handle: it may outlive the handle, but not the stream being open.
   */
  [[nodiscard]] sink as_sink() const noexcept {
    RELOCO_UNSAFE("ctx is the open stream this handle borrows, and write_text casts it back to a FILE") {
      return sink{file_.get(), &write_text};
    }
  }

private:
  explicit c_file(std::FILE *file RELOCO_LIFETIMEBOUND) noexcept : file_(file) {}

  RELOCO_UNSAFE("only as_sink stores this trampoline, beside an open FILE")
  static void write_text(void *ctx, string_view text) noexcept {
    RELOCO_UNSAFE("only as_sink stores this trampoline, beside an open FILE") {
      std::fwrite(text.data(), 1, text.size(), static_cast<std::FILE *>(ctx));
    }
  }

  value_ptr<std::FILE> file_;
};

/** @brief How `owned_c_file::open` opens a file; always binary, as Rust's `File` is. */
enum class c_file_mode {
  read,                ///< "rb": reading; the file must exist.
  write,               ///< "wb": writing; creates the file or truncates it.
  append,              ///< "ab": appending; creates the file.
  read_write,          ///< "r+b": reading and writing; the file must exist.
  read_write_truncate, ///< "w+b": reading and writing; creates the file or truncates it.
  read_append,         ///< "a+b": reading and appending; creates the file.
};

/**
 * @brief An open C stdio stream that this object owns and closes, matching Rust's `File` (an `OwnedFd`).
 *
 * Move-only. `borrow()` lends it out as a `c_file`. The destructor closes the stream and drops any error; call
 * `close()` to see it.
 */
class RELOCO_OWNER owned_c_file {
public:
  /** @brief Opens @p path; the errno `fopen` sets, or `error::invalid_argument` for a path holding a NUL. */
  template <typename TraitsT>
  [[nodiscard]] static result<owned_c_file> open(const basic_string<char, TraitsT> &path, c_file_mode mode) noexcept {
    for (char c : path) {
      if (c == '\0') {
        return reloco::unexpected(error::invalid_argument); // C would see a shorter path
      }
    }
    RELOCO_FAULT_FAIL(fault::file_open, error::permission_denied);
    std::FILE *file = nullptr;
    errno = 0;
    RELOCO_UNSAFE("unsafe_c_str is NUL-terminated and path outlives the call; the mode is a literal") {
      file = std::fopen(path.unsafe_c_str(), mode_string(mode));
    }
    if (file == nullptr) {
      return reloco::unexpected(errno != 0 ? from_errno(errno) : error::io_error);
    }
    RELOCO_UNSAFE("the call above returned an open stream that only this object will close") {
      return owned_c_file(file);
    }
  }

  /** @brief A temporary file, removed once closed (`std::tmpfile`). */
  [[nodiscard]] static result<owned_c_file> temporary() noexcept {
    RELOCO_FAULT_FAIL(fault::file_open, error::permission_denied);
    std::FILE *file = nullptr;
    errno = 0;
    RELOCO_UNSAFE("tmpfile returns a stream the caller owns, or null") { file = std::tmpfile(); }
    if (file == nullptr) {
      return reloco::unexpected(errno != 0 ? from_errno(errno) : error::io_error);
    }
    RELOCO_UNSAFE("the call above returned an open stream that only this object will close") {
      return owned_c_file(file);
    }
  }

  /** @brief Takes ownership of @p file, which must not be null. */
  RELOCO_UNSAFE("callers pass an open FILE that nothing else closes")
  [[nodiscard]] static owned_c_file from_raw(std::FILE *file) noexcept {
    RELOCO_UNSAFE("callers pass an open FILE that nothing else closes") {
      RELOCO_ASSERT(file != nullptr, "owned_c_file::from_raw: null FILE");
      return owned_c_file(file);
    }
  }

  owned_c_file(owned_c_file &&other) noexcept : file_(std::exchange(other.file_, nullptr)) {}
  owned_c_file &operator=(owned_c_file &&other) noexcept {
    if (this != &other) {
      (void)release();
      file_ = std::exchange(other.file_, nullptr);
    }
    return *this;
  }
  owned_c_file(const owned_c_file &) = delete;
  owned_c_file &operator=(const owned_c_file &) = delete;
  ~owned_c_file() { (void)release(); }

  /** @brief Whether it still owns a stream (not moved from, closed or released). */
  [[nodiscard]] explicit operator bool() const noexcept { return static_cast<bool>(file_); }

  /** @brief Lends the stream out; the handle, and sinks made from it, must not outlive this object's stream. */
  [[nodiscard]] c_file borrow() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_ASSERT(file_, "owned_c_file::borrow: no stream");
    RELOCO_UNSAFE("this object keeps the stream open for as long as the handle borrows it") {
      return c_file::from_raw(file_.get());
    }
  }

  /** @brief Closes the stream, reporting what `fclose` reports; a no-op without one. */
  result<void> close() noexcept {
    const result<void> closed = release();
    RELOCO_FAULT_FAIL(fault::file_close, error::no_space);
    return closed;
  }

private:
  /** Closes it. What ends without `close` has nobody to tell of an error, so there is no fault point here. */
  result<void> release() noexcept {
    std::FILE *const file = std::exchange(file_, nullptr).get();
    if (file == nullptr) {
      return {};
    }
    int status = 0;
    errno = 0;
    RELOCO_UNSAFE("this object owned the open stream, and no longer refers to it") { status = std::fclose(file); }
    if (status != 0) {
      return reloco::unexpected(errno != 0 ? from_errno(errno) : error::io_error);
    }
    return {};
  }

  RELOCO_UNSAFE("adopts file: callers pass an open FILE that nothing else closes")
  explicit owned_c_file(std::FILE *file) noexcept : file_(file) {}

  [[nodiscard]] static const char *mode_string(c_file_mode mode) noexcept {
    switch (mode) {
    case c_file_mode::read:
      return "rb";
    case c_file_mode::write:
      return "wb";
    case c_file_mode::append:
      return "ab";
    case c_file_mode::read_write:
      return "r+b";
    case c_file_mode::read_write_truncate:
      return "w+b";
    case c_file_mode::read_append:
      return "a+b";
    }
    return "rb";
  }

  value_ptr<std::FILE> file_;
};

} // namespace reloco

#endif // RELOCO_HAS_STDIO
