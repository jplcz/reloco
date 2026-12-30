// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file buf_io.hpp
 * @brief `buf_reader` and `buf_writer`, after Rust's `BufReader` and `BufWriter`: many small reads or writes through
 * one buffer, so that few of them reach the system.
 *
 * They work on anything with `read(span<std::byte>)` or `write(span<const std::byte>)` returning `result<std::size_t>`:
 * `c_fd`, `posix::tcp_stream`, `posix::unix_stream`. They hold it by value. A handle that borrows, like `c_fd`, stays
 * tied to what it borrows; one that owns, like `tcp_stream`, moves in and comes back out of `into_inner`.
 *
 * @code
 * auto in = reloco::buf_reader<reloco::c_fd>::try_create(file.borrow());
 * reloco::string line;
 * for (;;) {
 *   const auto more = in->next_line(line, 4096);
 *   if (!more) return reloco::unexpected(more.error());
 *   if (!*more) break;                                     // the end
 *   use(line.view());
 * }
 * @endcode
 */

#include "default_allocator.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string.hpp"
#include "string_view.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

/** @brief The buffer size used unless another is given. */
inline constexpr std::size_t default_io_buffer_size = 8 * 1024;

/** @brief Reads from a `Source` through a buffer. What is in the buffer is lost with the reader. */
template <typename Source> class RELOCO_OWNER buf_reader {
  static_assert(std::is_nothrow_move_constructible_v<Source>, "buf_reader: Source must be nothrow move constructible");

public:
  /** @brief Reads @p source through a buffer of @p capacity bytes, `error::invalid_argument` if that is 0. */
  [[nodiscard]] static result<buf_reader>
  try_create(Source source RELOCO_LIFETIMEBOUND, std::size_t capacity = default_io_buffer_size,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto buffer = vector<std::byte>::try_allocate_sized(alloc, capacity);
    if (!buffer) {
      return reloco::unexpected(buffer.error());
    }
    return buf_reader(std::move(source), std::move(*buffer));
  }

  buf_reader(buf_reader &&other) noexcept
      : source_(std::move(other.source_)), buffer_(std::move(other.buffer_)), at_(std::exchange(other.at_, 0)),
        end_(std::exchange(other.end_, 0)) {}
  buf_reader(const buf_reader &) = delete;
  buf_reader &operator=(const buf_reader &) = delete;
  buf_reader &operator=(buf_reader &&) = delete;
  ~buf_reader() = default;

  /** @brief The bytes already read from the source but not from here. */
  [[nodiscard]] span<const std::byte> buffered() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(buffer_).subspan(at_, end_ - at_);
  }

  /** @brief `buffered()`, after reading more if that is empty. Nothing means the end. Take them with `consume`. */
  [[nodiscard]] result<span<const std::byte>> fill_buf() & noexcept RELOCO_LIFETIMEBOUND {
    if (const auto r = refill(); !r) {
      return reloco::unexpected(r.error());
    }
    return buffered();
  }
  /** @brief Marks @p count bytes of `buffered()` as read; all of them if there are fewer. */
  void consume(std::size_t count) & noexcept { at_ += std::min(count, end_ - at_); }

  /** @brief Reads up to `out.size()` bytes and returns how many: 0 at the end, or if @p out is empty. */
  [[nodiscard]] result<std::size_t> read(span<std::byte> out) & noexcept {
    if (at_ == end_ && out.size() >= buffer_.size()) {
      return read_source(source_, out); // the buffer would only add a copy
    }
    if (out.empty()) {
      return std::size_t{0};
    }
    if (const auto r = refill(); !r) {
      return reloco::unexpected(r.error());
    }
    const std::size_t count = std::min(out.size(), end_ - at_);
    const auto from = buffered().first(count);
    std::copy(from.begin(), from.end(), out.begin());
    consume(count);
    return count;
  }

  /** @brief Fills @p out; `error::out_of_bounds` if the source ends first, having read an unspecified part. */
  [[nodiscard]] result<void> read_exact(span<std::byte> out) & noexcept {
    while (!out.empty()) {
      const auto n = read(out);
      if (!n) {
        return reloco::unexpected(n.error());
      }
      if (*n == 0) {
        return reloco::unexpected(error::out_of_bounds);
      }
      out = out.subspan(*n);
    }
    return {};
  }

  /**
   * @brief Appends to @p out up to and including the next @p delimiter, or to the end, and returns the number of bytes.
   * `error::capacity_exceeded` if they would be more than @p max: then @p max bytes were appended, and the next read
   * goes on from there.
   */
  [[nodiscard]] result<std::size_t> read_until(std::byte delimiter, vector<std::byte> &out,
                                               std::size_t max = std::numeric_limits<std::size_t>::max()) & noexcept {
    const auto r = take_until(
        delimiter, max, [&out](span<const std::byte> part) noexcept -> result<void> { return out.try_append(part); });
    if (!r) {
      return reloco::unexpected(r.error());
    }
    return r->count;
  }

  /**
   * @brief Replaces @p line with the next line, without its `\n` or `\r\n`; false, with @p line empty, at the end.
   *
   * The bytes are not checked to be UTF-8. Give a @p max when the source is not trusted, or it can fill all memory
   * with one line: a longer one is `error::capacity_exceeded`, and the next call goes on in the middle of it.
   */
  [[nodiscard]] result<bool> next_line(string &line,
                                       std::size_t max = std::numeric_limits<std::size_t>::max()) & noexcept {
    line.clear();
    const auto r = take_until(std::byte{'\n'}, max, [&line](span<const std::byte> part) noexcept -> result<void> {
      RELOCO_UNSAFE("char may alias any bytes, and the view ends before part does") {
        return line.try_append(string_view(reinterpret_cast<const char *>(part.data()), part.size()));
      }
    });
    if (!r) {
      return reloco::unexpected(r.error());
    }
    if (r->found) {
      (void)line.pop_back();
      if (!line.empty() && line.view().back() == '\r') {
        (void)line.pop_back();
      }
    }
    return r->count != 0;
  }

  [[nodiscard]] const Source &source() const & noexcept RELOCO_LIFETIMEBOUND { return source_; }
  /** @brief The source again. What was `buffered()` is lost. */
  [[nodiscard]] Source into_inner() && noexcept { return std::move(source_); }

private:
  struct taken {
    std::size_t count;
    bool found;
  };

  buf_reader(Source source RELOCO_LIFETIMEBOUND, vector<std::byte> buffer) noexcept
      : source_(std::move(source)), buffer_(std::move(buffer)) {}

  static result<std::size_t> read_source(const Source &source, span<std::byte> out) noexcept {
    for (;;) {
      const result<std::size_t> n = source.read(out);
      if (n || n.error() != error::interrupted) {
        return n;
      }
    }
  }

  result<void> refill() noexcept {
    if (at_ != end_) {
      return {};
    }
    const auto n = read_source(source_, buffer_);
    if (!n) {
      return reloco::unexpected(n.error());
    }
    at_ = 0;
    end_ = std::min(*n, buffer_.size());
    return {};
  }

  // Hands the bytes up to and including delimiter to append, part by part.
  template <typename Append> result<taken> take_until(std::byte delimiter, std::size_t max, Append append) noexcept {
    std::size_t count = 0;
    for (;;) {
      if (const auto r = refill(); !r) {
        return reloco::unexpected(r.error());
      }
      const span<const std::byte> have = buffered();
      if (have.empty()) {
        return taken{count, false};
      }
      const auto end = std::find(have.begin(), have.end(), delimiter);
      const bool found = end != have.end();
      const std::size_t wanted = std::min(static_cast<std::size_t>(end - have.begin()), have.size()) + (found ? 1 : 0);
      const std::size_t part = std::min(wanted, max - count);
      if (const auto r = append(have.first(part)); !r) {
        return reloco::unexpected(r.error());
      }
      consume(part);
      count += part;
      if (part < wanted) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      if (found) {
        return taken{count, true};
      }
    }
  }

  Source source_;
  vector<std::byte> buffer_;
  std::size_t at_ = 0;
  std::size_t end_ = 0;
};

/**
 * @brief Writes to a `Sink` through a buffer.
 *
 * Call `flush` when done and look at its result. The destructor writes what is left too, but nobody hears of an error
 * there.
 */
template <typename Sink> class RELOCO_OWNER buf_writer {
  static_assert(std::is_nothrow_move_constructible_v<Sink>, "buf_writer: Sink must be nothrow move constructible");

public:
  /** @brief Writes to @p sink through a buffer of @p capacity bytes, `error::invalid_argument` if that is 0. */
  [[nodiscard]] static result<buf_writer>
  try_create(Sink sink RELOCO_LIFETIMEBOUND, std::size_t capacity = default_io_buffer_size,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto buffer = vector<std::byte>::try_allocate_sized(alloc, capacity);
    if (!buffer) {
      return reloco::unexpected(buffer.error());
    }
    return buf_writer(std::move(sink), std::move(*buffer));
  }

  buf_writer(buf_writer &&other) noexcept
      : sink_(std::move(other.sink_)), buffer_(std::move(other.buffer_)), at_(std::exchange(other.at_, 0)),
        end_(std::exchange(other.end_, 0)) {}
  buf_writer(const buf_writer &) = delete;
  buf_writer &operator=(const buf_writer &) = delete;
  buf_writer &operator=(buf_writer &&) = delete;
  ~buf_writer() { (void)flush(); }

  /**
   * @brief Writes all of @p bytes, now or later. An error may be about bytes written earlier; how many of @p bytes
   * were taken is then unspecified.
   */
  result<void> write_all(span<const std::byte> bytes) & noexcept {
    if (bytes.size() > buffer_.size() - end_) {
      if (const auto r = flush(); !r) {
        return r;
      }
    }
    if (bytes.size() >= buffer_.size()) { // the buffer, now empty, would only add a copy
      while (!bytes.empty()) {
        const auto n = write_sink(bytes);
        if (!n) {
          return reloco::unexpected(n.error());
        }
        bytes = bytes.subspan(*n);
      }
      return {};
    }
    std::copy(bytes.begin(), bytes.end(), span<std::byte>(buffer_).subspan(end_).begin());
    end_ += bytes.size();
    return {};
  }
  result<void> write_all(string_view text) & noexcept { return write_all(span<const char>(text).as_bytes()); }

  /**
   * @brief Writes what is in the buffer. After an error, such as `error::try_again` from a descriptor that does not
   * block, the bytes not yet written are still there for the next call.
   */
  result<void> flush() & noexcept {
    while (at_ != end_) {
      const auto n = write_sink(span<const std::byte>(buffer_).subspan(at_, end_ - at_));
      if (!n) {
        return reloco::unexpected(n.error());
      }
      at_ += *n;
    }
    at_ = 0;
    end_ = 0;
    return {};
  }

  /** @brief How many bytes wait in the buffer. */
  [[nodiscard]] std::size_t buffered() const noexcept { return end_ - at_; }

  [[nodiscard]] const Sink &sink() const & noexcept RELOCO_LIFETIMEBOUND { return sink_; }
  /** @brief The sink again, after `flush`, whose error is passed on. */
  [[nodiscard]] result<Sink> into_inner() && noexcept {
    if (const auto r = flush(); !r) {
      return reloco::unexpected(r.error());
    }
    return std::move(sink_);
  }

private:
  buf_writer(Sink sink RELOCO_LIFETIMEBOUND, vector<std::byte> buffer) noexcept
      : sink_(std::move(sink)), buffer_(std::move(buffer)) {}

  // Writes at least one byte.
  result<std::size_t> write_sink(span<const std::byte> bytes) const noexcept {
    for (;;) {
      const result<std::size_t> n = sink_.write(bytes);
      if (n) {
        if (*n == 0) {
          return reloco::unexpected(error::io_error); // it would never end
        }
        return std::min(*n, bytes.size());
      }
      if (n.error() != error::interrupted) {
        return n;
      }
    }
  }

  Sink sink_;
  vector<std::byte> buffer_;
  std::size_t at_ = 0; // bytes [at_, end_) are not written yet
  std::size_t end_ = 0;
};

} // namespace reloco
