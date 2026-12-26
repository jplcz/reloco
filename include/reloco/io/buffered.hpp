// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file buffered.hpp
 * @brief Buffered reads and writes on a reactor, and messages: lines, length-prefixed frames, or a format of your own.
 * The non-blocking counterpart of `buf_io.hpp` (tokio's `BufReader`, `BufWriter` and `codec`). On descriptors, and on
 * Windows on sockets.
 *
 * @code
 * reloco::task<void> serve(const reactor &r, const reloco::net::tcp_stream &peer) {
 *   auto in = co_await io::read_buffer::try_create(4096);     // also the longest line
 *   auto out = co_await io::write_buffer::try_create(4096);
 *   for (;;) {
 *     auto line = co_await io::async_read_line(r, peer, in);  // result<optional<string_view>>
 *     if (!line || !line->has_value()) co_return;             // an error, or the end
 *     (void)co_await io::async_write_buffered(r, peer, out, (**line).as_bytes());
 *     if (in.buffered().empty()) (void)co_await io::async_flush(r, peer, out);
 *   }
 * }
 * @endcode
 *
 * The buffers belong to the caller and are not tied to a descriptor. Their size is fixed, so a peer cannot make them
 * grow, and reading allocates nothing: a line or frame is a view into the buffer, valid until the next operation on it.
 *
 * - `async_read_line`, `async_read_until`, `async_read_frame`: the next message. Nothing at the end of the stream;
 *   `out_of_bounds` if it ends inside a frame (a last line without its `\n` is still a line). `capacity_exceeded` if it
 *   does not fit in the buffer, which is then left as it is.
 * - `async_fill`: waits until so many bytes are in the buffer, to look at them before taking them with `consume`.
 * - `async_read_exact`: fills a span of the caller's.
 * - `async_write_buffered`, `async_flush`.
 *
 * Each exists with a handler, run through an operation object (C++17), and as an awaitable (C++20), as in `fd_ops.hpp`
 * and `async_fd.hpp`, whose rules on descriptors hold here too. Cancelling a read loses nothing: what was read stays in
 * the buffer. `async_read_exact` is the exception, as is `async_write_buffered` with more data than the buffer holds.
 *
 * A format for `async_read_frame` is a class with a `value_type`, `parse` and `view`; see `length_prefix`.
 *
 * What works on descriptors exists only where `RELOCO_IO_HAS_FD_OPS`; the rest also takes streams (`stream.hpp`).
 */

#include "../allocator.hpp"
#include "../array.hpp"
#include "../default_allocator.hpp"
#include "../error.hpp"
#include "../expected.hpp"
#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "../string_view.hpp"
#include "../value_ptr.hpp"
#include "../vector.hpp"
#include "detail/stream_step.hpp"
#include "fd_ops.hpp"
#include "stream.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail::fd {
struct buffer_access;
} // namespace detail::fd

/** @brief Bytes read from a descriptor but not yet used. See the file comment. */
class RELOCO_OWNER read_buffer {
public:
  /** @brief A buffer of @p capacity bytes; `invalid_argument` if that is 0. */
  [[nodiscard]] static result<read_buffer>
  try_create(std::size_t capacity = std::size_t{8} * 1024,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto bytes = vector<std::byte>::try_allocate_sized(alloc, capacity);
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    return read_buffer(std::move(*bytes));
  }
  read_buffer(read_buffer &&other) noexcept
      : bytes_(std::move(other.bytes_)), at_(std::exchange(other.at_, 0)), end_(std::exchange(other.end_, 0)) {}
  read_buffer &operator=(read_buffer &&) = delete;
  read_buffer(const read_buffer &) = delete;
  read_buffer &operator=(const read_buffer &) = delete;
  ~read_buffer() = default;

  /** @brief What was read and not yet used. */
  [[nodiscard]] span<const std::byte> buffered() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_).subspan(at_, end_ - at_);
  }
  /** @brief Marks the first @p count bytes of `buffered()` as used; all of them if there are fewer. */
  void consume(std::size_t count) noexcept { at_ += std::min(count, end_ - at_); }
  [[nodiscard]] std::size_t capacity() const noexcept { return bytes_.size(); }

private:
  friend struct detail::fd::buffer_access;
  explicit read_buffer(vector<std::byte> bytes) noexcept : bytes_(std::move(bytes)) {}

  /** @brief The free part, after moving what is buffered to the front if that is needed to have one. */
  [[nodiscard]] span<std::byte> space() noexcept RELOCO_LIFETIMEBOUND {
    const span<std::byte> all(bytes_);
    if (at_ == end_) {
      at_ = 0;
      end_ = 0;
    } else if (end_ == all.size() && at_ != 0) {
      const auto used = all.subspan(at_, end_ - at_);
      std::copy(used.begin(), used.end(), all.begin());
      end_ -= at_;
      at_ = 0;
    }
    return all.subspan(end_);
  }
  void added(std::size_t count) noexcept { end_ += count; }

  vector<std::byte> bytes_;
  std::size_t at_{0};
  std::size_t end_{0};
};

/** @brief What a format's `parse` gets. */
struct RELOCO_POINTER frame_input {
  span<const std::byte> bytes; ///< Everything buffered, from the beginning of a message.
  std::size_t searched;        ///< How many of them an earlier `parse` of the same message has already seen.
  std::size_t capacity;        ///< The most that can ever be buffered.
  bool ended;                  ///< The stream has ended: there will be no more.
};

/** @brief A complete message: `size` bytes from `begin` on, which with its framing takes up `total` bytes. */
struct frame_position {
  std::size_t begin;
  std::size_t size;
  std::size_t total;
};

/** @brief The format of `async_read_until`: messages that end with one byte, which is not part of them. */
class delimiter_format {
public:
  using value_type = span<const std::byte>;
  explicit constexpr delimiter_format(std::byte delimiter) noexcept : delimiter_(delimiter) {}

  [[nodiscard]] result<optional<frame_position>> parse(const frame_input &in) const noexcept {
    const auto fresh = in.bytes.subspan(in.searched);
    const auto found = std::find(fresh.begin(), fresh.end(), delimiter_);
    const std::size_t size = in.searched + static_cast<std::size_t>(found - fresh.begin());
    if (found != fresh.end()) {
      return optional<frame_position>(frame_position{0, size, size + 1U});
    }
    if (in.ended && size != 0) {
      return optional<frame_position>(frame_position{0, size, size});
    }
    return optional<frame_position>();
  }
  [[nodiscard]] static value_type view(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept { return bytes; }

private:
  std::byte delimiter_;
};

/** @brief The format of `async_read_line`: lines that end with `\n` or `\r\n`, without it. Not checked to be UTF-8. */
class line_format {
public:
  using value_type = string_view;

  [[nodiscard]] result<optional<frame_position>> parse(const frame_input &in) const noexcept {
    result<optional<frame_position>> line = delimiter_format(std::byte{'\n'}).parse(in);
    if (line && line->has_value()) {
      frame_position &at = **line;
      if (at.total != at.size && at.size != 0 && in.bytes[at.size - 1U] == std::byte{'\r'}) {
        --at.size;
      }
    }
    return line;
  }
  [[nodiscard]] static value_type view(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept {
    return string_view::from_bytes(bytes);
  }
};

/** @brief Frames that begin with their length, a number of 1 to 8 bytes that does not count itself. */
class length_prefix {
public:
  using value_type = span<const std::byte>;
  enum class byte_order : unsigned char { big, little };

  /** @brief @p bytes is the size of the number; frames longer than @p max bytes are `message_too_large`. */
  explicit constexpr length_prefix(unsigned bytes = 4, byte_order order = byte_order::big,
                                   std::uint64_t max = ~std::uint64_t{0}) noexcept
      : bytes_(bytes), order_(order), max_(max) {
    RELOCO_ASSERT(bytes >= 1 && bytes <= 8, "io: a length prefix has 1 to 8 bytes");
  }

  [[nodiscard]] result<optional<frame_position>> parse(const frame_input &in) const noexcept {
    if (in.bytes.size() < bytes_) {
      return optional<frame_position>();
    }
    std::uint64_t size = 0;
    for (unsigned i = 0; i < bytes_; ++i) {
      size |= static_cast<std::uint64_t>(in.bytes[i]) << shift_of(i);
    }
    if (size > max_ || in.capacity < bytes_ || size > in.capacity - bytes_) {
      return reloco::unexpected(error::message_too_large);
    }
    const auto length = static_cast<std::size_t>(size);
    if (in.bytes.size() - bytes_ < length) {
      return optional<frame_position>();
    }
    return optional<frame_position>(frame_position{bytes_, length, bytes_ + length});
  }
  [[nodiscard]] static value_type view(span<const std::byte> bytes RELOCO_LIFETIMEBOUND) noexcept { return bytes; }

  /** @brief The number's size. */
  [[nodiscard]] constexpr std::size_t size() const noexcept { return bytes_; }
  /** @brief Writes the number for a frame of @p length bytes to the first `size()` bytes of @p out.
   * `message_too_large` if the number or the limit is too small for it. */
  [[nodiscard]] result<void> encode(std::uint64_t length, span<std::byte> out) const noexcept {
    if (length > max_ || (bytes_ < 8 && (length >> (8U * bytes_)) != 0)) {
      return reloco::unexpected(error::message_too_large);
    }
    if (out.size() < bytes_) {
      return reloco::unexpected(error::out_of_bounds);
    }
    for (unsigned i = 0; i < bytes_; ++i) {
      out[i] = static_cast<std::byte>((length >> shift_of(i)) & 0xFFU);
    }
    return {};
  }

private:
  [[nodiscard]] constexpr unsigned shift_of(unsigned i) const noexcept {
    return 8U * (order_ == byte_order::big ? bytes_ - 1U - i : i);
  }
  unsigned bytes_;
  byte_order order_;
  std::uint64_t max_;
};

/** @brief Bytes to be written to a descriptor. What is in it when it dies is not written. See the file comment. */
class RELOCO_OWNER write_buffer {
public:
  /** @brief A buffer of @p capacity bytes; `invalid_argument` if that is 0. */
  [[nodiscard]] static result<write_buffer>
  try_create(std::size_t capacity = std::size_t{8} * 1024,
             allocator_ref alloc RELOCO_LIFETIMEBOUND = default_allocator()) noexcept {
    if (capacity == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    auto bytes = vector<std::byte>::try_allocate_sized(alloc, capacity);
    if (!bytes) {
      return reloco::unexpected(bytes.error());
    }
    return write_buffer(std::move(*bytes));
  }
  write_buffer(write_buffer &&other) noexcept
      : bytes_(std::move(other.bytes_)), at_(std::exchange(other.at_, 0)), end_(std::exchange(other.end_, 0)) {}
  write_buffer &operator=(write_buffer &&) = delete;
  write_buffer(const write_buffer &) = delete;
  write_buffer &operator=(const write_buffer &) = delete;
  ~write_buffer() = default;

  /** @brief What is still to be written. */
  [[nodiscard]] span<const std::byte> pending() const noexcept RELOCO_LIFETIMEBOUND {
    return span<const std::byte>(bytes_).subspan(at_, end_ - at_);
  }
  [[nodiscard]] std::size_t capacity() const noexcept { return bytes_.size(); }
  /** @brief How many more bytes fit now. */
  [[nodiscard]] std::size_t available() const noexcept { return bytes_.size() - (end_ - at_); }

  /** @brief Adds @p bytes, all of them or, with `capacity_exceeded`, none. Not while an operation uses the buffer. */
  [[nodiscard]] result<void> append(span<const std::byte> bytes) noexcept {
    if (bytes.size() > available()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if (bytes.size() > bytes_.size() - end_) {
      const span<std::byte> all(bytes_);
      const auto used = all.subspan(at_, end_ - at_);
      std::copy(used.begin(), used.end(), all.begin());
      end_ -= at_;
      at_ = 0;
    }
    std::copy(bytes.begin(), bytes.end(), span<std::byte>(bytes_).subspan(end_).begin());
    end_ += bytes.size();
    return {};
  }
  [[nodiscard]] result<void> append(string_view text) noexcept { return append(text.as_bytes()); }

  /** @brief Adds @p bytes as one frame of @p format, all of it or, with an error, nothing. */
  [[nodiscard]] result<void> append_frame(const length_prefix &format, span<const std::byte> bytes) noexcept {
    array<std::byte, 8> number{};
    if (auto r = format.encode(bytes.size(), span<std::byte>(number)); !r) {
      return r;
    }
    if (available() < format.size() || available() - format.size() < bytes.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    (void)append(span<const std::byte>(number).first(format.size()));
    return append(bytes);
  }

private:
  friend struct detail::fd::buffer_access;
  explicit write_buffer(vector<std::byte> bytes) noexcept : bytes_(std::move(bytes)) {}
  void written(std::size_t count) noexcept {
    at_ += count;
    if (at_ == end_) {
      at_ = 0;
      end_ = 0;
    }
  }

  vector<std::byte> bytes_;
  std::size_t at_{0};
  std::size_t end_{0};
};

namespace detail::fd {

/** @brief What the operations do with a buffer's insides. */
struct buffer_access {
  [[nodiscard]] static span<std::byte> space(read_buffer &in RELOCO_LIFETIMEBOUND) noexcept { return in.space(); }
  static void added(read_buffer &in, std::size_t n) noexcept { in.added(n); }
  static void written(write_buffer &out, std::size_t n) noexcept { out.written(n); }
};

template <typename Format> class RELOCO_POINTER read_frame_step {
public:
  using value_type = optional<typename Format::value_type>;
  static constexpr bool reads = true;

  read_frame_step(read_buffer &in RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, Format format) noexcept
      : in_(std::addressof(in)), format_(std::move(format)) {}

  [[nodiscard]] optional<result<value_type>> check() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") {
      const auto bytes = in_->buffered();
      const result<optional<frame_position>> found =
          format_.parse(frame_input{bytes, searched_, in_->capacity(), ended_});
      if (!found) {
        return result<value_type>(reloco::unexpected(found.error()));
      }
      if (found->has_value()) {
        const frame_position at = **found;
        RELOCO_ASSERT(at.total <= bytes.size() && at.begin <= at.total && at.size <= at.total - at.begin,
                      "io: a format gave a message outside of the bytes it got");
        in_->consume(at.total);
        return result<value_type>(value_type(Format::view(bytes.subspan(at.begin, at.size))));
      }
      if (ended_) {
        if (bytes.empty()) {
          return result<value_type>(value_type());
        }
        return result<value_type>(reloco::unexpected(error::out_of_bounds));
      }
      searched_ = bytes.size();
      if (searched_ == in_->capacity()) {
        return result<value_type>(reloco::unexpected(error::capacity_exceeded));
      }
      return nullopt;
    }
  }
  [[nodiscard]] span<std::byte> room() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { return buffer_access::space(*in_); }
  }
  void moved(std::size_t n) noexcept {
    ended_ = n == 0;
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { buffer_access::added(*in_, n); }
  }

private:
  value_ptr<read_buffer> in_;
  Format format_;
  std::size_t searched_{0};
  bool ended_{false};
};

class RELOCO_POINTER fill_step {
public:
  using value_type = span<const std::byte>;
  static constexpr bool reads = true;

  fill_step(read_buffer &in RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, std::size_t count) noexcept
      : in_(std::addressof(in)), count_(count) {}

  [[nodiscard]] optional<result<value_type>> check() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") {
      if (count_ > in_->capacity()) {
        return result<value_type>(reloco::unexpected(error::capacity_exceeded));
      }
      if (ended_ || in_->buffered().size() >= count_) {
        return result<value_type>(in_->buffered());
      }
      return nullopt;
    }
  }
  [[nodiscard]] span<std::byte> room() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { return buffer_access::space(*in_); }
  }
  void moved(std::size_t n) noexcept {
    ended_ = n == 0;
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { buffer_access::added(*in_, n); }
  }

private:
  value_ptr<read_buffer> in_;
  std::size_t count_;
  bool ended_{false};
};

class RELOCO_POINTER read_exact_step {
public:
  using value_type = void;
  static constexpr bool reads = true;

  read_exact_step(read_buffer &in RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                  span<std::byte> out RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept
      : in_(std::addressof(in)), out_(out) {}

  [[nodiscard]] optional<result<void>> check() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") {
      const auto from = in_->buffered().first(std::min(in_->buffered().size(), out_.size()));
      std::copy(from.begin(), from.end(), out_.begin());
      out_ = out_.subspan(from.size());
      in_->consume(from.size());
    }
    if (out_.empty()) {
      return result<void>();
    }
    if (ended_) {
      return result<void>(reloco::unexpected(error::out_of_bounds));
    }
    return nullopt;
  }
  /** @brief The rest of a large read goes straight to its place; a small one takes along what comes after it. */
  [[nodiscard]] span<std::byte> room() noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") {
      return direct() ? out_ : buffer_access::space(*in_);
    }
  }
  void moved(std::size_t n) noexcept {
    ended_ = n == 0;
    if (direct()) {
      out_ = out_.subspan(n);
    } else {
      RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { buffer_access::added(*in_, n); }
    }
  }

private:
  [[nodiscard]] bool direct() const noexcept {
    RELOCO_UNSAFE("in_ is the caller's buffer, borrowed for the operation") { return out_.size() >= in_->capacity(); }
  }
  value_ptr<read_buffer> in_;
  span<std::byte> out_;
  bool ended_{false};
};

/** @brief Takes `data` into the buffer, writing what the buffer holds when it does not fit; or only writes that. */
class RELOCO_POINTER write_buffered_step {
public:
  using value_type = void;
  static constexpr bool reads = false;

  write_buffered_step(write_buffer &out RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                      span<const std::byte> data RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS,
                      bool flush) noexcept
      : out_(std::addressof(out)), data_(data), flush_(flush) {}

  [[nodiscard]] optional<result<void>> check() noexcept {
    RELOCO_UNSAFE("out_ is the caller's buffer, borrowed for the operation") {
      if (flush_ ? out_->pending().empty() : out_->append(data_).has_value()) {
        data_ = {}; // taken: adding nothing again does no harm
        return result<void>();
      }
      return nullopt;
    }
  }
  /** @brief What is pending; once that is written, data too large for the buffer, which would only add a copy. */
  [[nodiscard]] span<const std::byte> data() noexcept {
    RELOCO_UNSAFE("out_ is the caller's buffer, borrowed for the operation") {
      return out_->pending().empty() ? data_ : out_->pending();
    }
  }
  void moved(std::size_t n) noexcept {
    RELOCO_UNSAFE("out_ is the caller's buffer, borrowed for the operation") {
      if (out_->pending().empty()) {
        data_ = data_.subspan(n);
      } else {
        buffer_access::written(*out_, n);
      }
    }
  }

private:
  value_ptr<write_buffer> out_;
  span<const std::byte> data_;
  bool flush_;
};

} // namespace detail::fd

} // namespace reloco::io

#if RELOCO_IO_HAS_FD_OPS

namespace reloco::io {

/** @brief Runs `async_read_frame` for frames of @p Format. */
template <typename Reactor, typename Format>
using read_frame_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<Format>>>;
/** @brief Runs `async_read_line`. */
template <typename Reactor> using read_line_operation = read_frame_operation<Reactor, line_format>;
/** @brief Runs `async_read_until`. */
template <typename Reactor> using read_until_operation = read_frame_operation<Reactor, delimiter_format>;
/** @brief Runs `async_fill`. */
template <typename Reactor> using fill_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::fill_step>>;
/** @brief Runs `async_read_exact`. */
template <typename Reactor>
using read_exact_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::read_exact_step>>;
/** @brief Runs `async_write_buffered` and `async_flush`. */
template <typename Reactor>
using write_buffered_operation = fd_operation<Reactor, detail::fd::stream_op<detail::fd::write_buffered_step>>;

// ---- the operations ---------------------------------------------------------------------------------------------
// The handler is `void(result<T>) noexcept`. Each takes an optional cancel_signal after the handler.

/** @brief The next message of @p format: an `optional<Format::value_type>`, nothing at the end of the stream. */
template <typename Reactor, typename Format, typename Handler>
void async_read_frame(read_frame_operation<Reactor, Format> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), Format format RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_frame_step<Format>(in, std::move(format))),
           std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Format, typename Handler>
void async_read_frame(read_frame_operation<Reactor, Format> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), Format format RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                      const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_frame_step<Format>(in, std::move(format))),
           std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief The next line, without its `\n` or `\r\n`: an `optional<string_view>`, nothing at the end of the stream. */
template <typename Reactor, typename Handler>
void async_read_line(read_line_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                     read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_frame_step<line_format>(in, line_format())),
           std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_read_line(read_line_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                     read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_frame_step<line_format>(in, line_format())),
           std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief The bytes up to the next @p delimiter, without it: an `optional<span<const std::byte>>`, nothing at the end.
 */
template <typename Reactor, typename Handler>
void async_read_until(read_until_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), std::byte delimiter,
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_frame_step<delimiter_format>(in, delimiter_format(delimiter))),
           std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_read_until(read_until_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), std::byte delimiter,
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                      const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_frame_step<delimiter_format>(in, delimiter_format(delimiter))),
           std::forward<Handler>(handler), std::addressof(cancel));
}

/** @brief Waits until at least @p count bytes are buffered, and gives all that are, without consuming them; fewer only
 * at the end of the stream. */
template <typename Reactor, typename Handler>
void async_fill(fill_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), std::size_t count,
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::fill_step(in, count)), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_fill(fill_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), std::size_t count,
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::fill_step(in, count)), std::forward<Handler>(handler),
           std::addressof(cancel));
}

/** @brief Fills @p to, from the buffer first; `out_of_bounds` if the stream ends before. */
template <typename Reactor, typename Handler>
void async_read_exact(read_exact_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), span<std::byte> to RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_exact_step(in, to)), std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_read_exact(read_exact_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), span<std::byte> to RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                      const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::read_exact_step(in, to)), std::forward<Handler>(handler),
           std::addressof(cancel));
}

/** @brief Adds @p data to the buffer, writing out what was in it if there is no room. */
template <typename Reactor, typename Handler>
void async_write_buffered(write_buffered_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                          write_buffer &out RELOCO_LIFETIME_CAPTURE_BY(op),
                          span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                          Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, data, false)), std::forward<Handler>(handler),
           nullptr);
}
template <typename Reactor, typename Handler>
void async_write_buffered(write_buffered_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                          write_buffer &out RELOCO_LIFETIME_CAPTURE_BY(op),
                          span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                          Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                          const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, data, false)), std::forward<Handler>(handler),
           std::addressof(cancel));
}

/** @brief Writes what is in the buffer. If it is cancelled or fails, what was not written is still there. */
template <typename Reactor, typename Handler>
void async_flush(write_buffered_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                 write_buffer &out RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, span<const std::byte>(), true)),
           std::forward<Handler>(handler), nullptr);
}
template <typename Reactor, typename Handler>
void async_flush(write_buffered_operation<Reactor> &op, fd_arg fd RELOCO_LIFETIME_CAPTURE_BY(op),
                 write_buffer &out RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIME_CAPTURE_BY(op)) noexcept {
  detail::fd::check_reactor<Reactor>();
  op.start(detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, span<const std::byte>(), true)),
           std::forward<Handler>(handler), std::addressof(cancel));
}

} // namespace reloco::io

#include "async_fd.hpp"

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

// The same as awaitables: `co_await` yields the `result<T>` that the handler above gets.

/** @brief The next message of @p format: an `optional<Format::value_type>`, nothing at the end of the stream. */
template <typename Reactor, typename Format>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<Format>>>
async_read_frame(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                 Format format RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_frame_step<Format>(in, std::move(format))), nullptr};
}
template <typename Reactor, typename Format>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<Format>>>
async_read_frame(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                 Format format RELOCO_LIFETIMEBOUND,
                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_frame_step<Format>(in, std::move(format))),
          std::addressof(cancel)};
}

/** @brief The next line, without its `\n` or `\r\n`: an `optional<string_view>`, nothing at the end of the stream. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<line_format>>>
async_read_line(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_frame_step<line_format>(in, line_format())), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<line_format>>>
async_read_line(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_frame_step<line_format>(in, line_format())),
          std::addressof(cancel)};
}

/** @brief The bytes up to the next @p delimiter, without it: an `optional<span<const std::byte>>`, nothing at the end.
 */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<delimiter_format>>>
async_read_until(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                 std::byte delimiter) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_frame_step<delimiter_format>(in, delimiter_format(delimiter))),
          nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_frame_step<delimiter_format>>>
async_read_until(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                 std::byte delimiter, const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_frame_step<delimiter_format>(in, delimiter_format(delimiter))),
          std::addressof(cancel)};
}

/** @brief Waits until at least @p count bytes are buffered, and gives all that are, without consuming them; fewer only
 * at the end of the stream. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::fill_step>>
async_fill(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
           std::size_t count) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::fill_step(in, count)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::fill_step>>
async_fill(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND, std::size_t count,
           const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::fill_step(in, count)), std::addressof(cancel)};
}

/** @brief Fills @p to, from the buffer first; `out_of_bounds` if the stream ends before. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_exact_step>>
async_read_exact(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                 span<std::byte> to RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_exact_step(in, to)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::read_exact_step>>
async_read_exact(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, read_buffer &in RELOCO_LIFETIMEBOUND,
                 span<std::byte> to RELOCO_LIFETIMEBOUND,
                 const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::read_exact_step(in, to)), std::addressof(cancel)};
}

/** @brief Adds @p data to the buffer, writing out what was in it if there is no room. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_buffered_step>>
async_write_buffered(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, write_buffer &out RELOCO_LIFETIMEBOUND,
                     span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, data, false)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_buffered_step>>
async_write_buffered(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, write_buffer &out RELOCO_LIFETIMEBOUND,
                     span<const std::byte> data RELOCO_LIFETIMEBOUND,
                     const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, data, false)), std::addressof(cancel)};
}

/** @brief Writes what is in the buffer. If it is cancelled or fails, what was not written is still there. */
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_buffered_step>>
async_flush(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, write_buffer &out RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, span<const std::byte>(), true)), nullptr};
}
template <typename Reactor>
fd_awaiter<Reactor, detail::fd::stream_op<detail::fd::write_buffered_step>>
async_flush(const Reactor &r RELOCO_LIFETIMEBOUND, fd_arg fd, write_buffer &out RELOCO_LIFETIMEBOUND,
            const typename Reactor::cancel_signal &cancel RELOCO_LIFETIMEBOUND) noexcept {
  detail::fd::check_reactor<Reactor>();
  return {r, detail::fd::stream_op(fd, detail::fd::write_buffered_step(out, span<const std::byte>(), true)),
          std::addressof(cancel)};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_FD_OPS

// ---- on streams (stream.hpp) ------------------------------------------------------------------------------------

namespace reloco::io {

/** @brief Runs `async_read_frame` on a stream. */
template <typename Stream, typename Format>
using stream_read_frame_operation = stream_operation<Stream, detail::fd::read_frame_step<Format>>;
/** @brief Runs `async_read_line` on a stream. */
template <typename Stream>
using stream_read_line_operation = stream_operation<Stream, detail::fd::read_frame_step<line_format>>;
/** @brief Runs `async_read_until` on a stream. */
template <typename Stream>
using stream_read_until_operation = stream_operation<Stream, detail::fd::read_frame_step<delimiter_format>>;
/** @brief Runs `async_fill` on a stream. */
template <typename Stream> using stream_fill_operation = stream_operation<Stream, detail::fd::fill_step>;
/** @brief Runs `async_read_exact` on a stream. */
template <typename Stream> using stream_read_exact_operation = stream_operation<Stream, detail::fd::read_exact_step>;
/** @brief Runs `async_write_buffered` and `async_flush` on a stream. */
template <typename Stream>
using stream_write_buffered_operation = stream_operation<Stream, detail::fd::write_buffered_step>;

/** @brief The next message of @p format, an `optional<Format::value_type>`: nothing at the end of the stream. */
template <typename Stream, typename Format, typename Handler>
void async_read_frame(stream_read_frame_operation<Stream, Format> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), Format format RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                      optional<const typename Stream::reactor_type::cancel_signal &> cancel
                          RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({s, detail::fd::read_frame_step<Format>(in, std::move(format))}, std::forward<Handler>(handler),
           cancel.as_ptr());
}

/** @brief The next line, without its `\n` or `\r\n`: an `optional<string_view>`, nothing at the end of the stream. */
template <typename Stream, typename Handler>
void async_read_line(stream_read_line_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                     read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op),
                     Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                     optional<const typename Stream::reactor_type::cancel_signal &> cancel
                         RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({s, detail::fd::read_frame_step<line_format>(in, line_format())}, std::forward<Handler>(handler),
           cancel.as_ptr());
}

/** @brief The bytes up to the next @p delimiter, without it: an `optional<span<const std::byte>>`, nothing at the end.
 */
template <typename Stream, typename Handler>
void async_read_until(stream_read_until_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), std::byte delimiter,
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                      optional<const typename Stream::reactor_type::cancel_signal &> cancel
                          RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({s, detail::fd::read_frame_step<delimiter_format>(in, delimiter_format(delimiter))},
           std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Waits until at least @p count bytes are buffered, and gives all that are, without consuming them; fewer only
 * at the end. */
template <typename Stream, typename Handler>
void async_fill(stream_fill_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), std::size_t count,
                Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) =
                    nullopt) noexcept {
  op.start({s, detail::fd::fill_step(in, count)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Fills @p to, from the buffer first; `out_of_bounds` if the stream ends before. */
template <typename Stream, typename Handler>
void async_read_exact(stream_read_exact_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                      read_buffer &in RELOCO_LIFETIME_CAPTURE_BY(op), span<std::byte> to RELOCO_LIFETIME_CAPTURE_BY(op),
                      Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                      optional<const typename Stream::reactor_type::cancel_signal &> cancel
                          RELOCO_LIFETIME_CAPTURE_BY(op) = nullopt) noexcept {
  op.start({s, detail::fd::read_exact_step(in, to)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Adds @p data to the buffer, writing out what was in it if there is no room. */
template <typename Stream, typename Handler>
void async_write_buffered(
    stream_write_buffered_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
    write_buffer &out RELOCO_LIFETIME_CAPTURE_BY(op), span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
    Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) =
        nullopt) noexcept {
  op.start({s, detail::fd::write_buffered_step(out, data, false)}, std::forward<Handler>(handler), cancel.as_ptr());
}

/** @brief Writes what is in the buffer. If it is cancelled or fails, what was not written is still there. */
template <typename Stream, typename Handler>
void async_flush(stream_write_buffered_operation<Stream> &op, const Stream &s RELOCO_LIFETIME_CAPTURE_BY(op),
                 write_buffer &out RELOCO_LIFETIME_CAPTURE_BY(op),
                 Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<typename Stream::reactor_type>),
                 optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIME_CAPTURE_BY(op) =
                     nullopt) noexcept {
  op.start({s, detail::fd::write_buffered_step(out, span<const std::byte>(), true)}, std::forward<Handler>(handler),
           cancel.as_ptr());
}

} // namespace reloco::io

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief The next message of @p format, an `optional<Format::value_type>`: nothing at the end of the stream. */
template <typename Stream, typename Format, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_frame_step<Format>> async_read_frame(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND, Format format RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::read_frame_step<Format>(in, std::move(format))}}, cancel.as_ptr()};
}

/** @brief The next line, without its `\n` or `\r\n`: an `optional<string_view>`, nothing at the end of the stream. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_frame_step<line_format>> async_read_line(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::read_frame_step<line_format>(in, line_format())}}, cancel.as_ptr()};
}

/** @brief The bytes up to the next @p delimiter, without it: an `optional<span<const std::byte>>`, nothing at the end.
 */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_frame_step<delimiter_format>> async_read_until(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND, std::byte delimiter,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::read_frame_step<delimiter_format>(in, delimiter_format(delimiter))}}, cancel.as_ptr()};
}

/** @brief Waits until at least @p count bytes are buffered, and gives all that are, without consuming them; fewer only
 * at the end. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::fill_step> async_fill(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND, std::size_t count,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::fill_step(in, count)}}, cancel.as_ptr()};
}

/** @brief Fills @p to, from the buffer first; `out_of_bounds` if the stream ends before. */
template <typename Stream, std::enable_if_t<is_async_reader_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::read_exact_step> async_read_exact(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    read_buffer &in RELOCO_LIFETIMEBOUND, span<std::byte> to RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::read_exact_step(in, to)}}, cancel.as_ptr()};
}

/** @brief Adds @p data to the buffer, writing out what was in it if there is no room. */
template <typename Stream, std::enable_if_t<is_async_writer_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::write_buffered_step> async_write_buffered(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    write_buffer &out RELOCO_LIFETIMEBOUND, span<const std::byte> data RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::write_buffered_step(out, data, false)}}, cancel.as_ptr()};
}

/** @brief Writes what is in the buffer. If it is cancelled or fails, what was not written is still there. */
template <typename Stream, std::enable_if_t<is_async_writer_v<Stream>, int> = 0>
stream_awaiter<Stream, detail::fd::write_buffered_step> async_flush(
    const typename Stream::reactor_type &r RELOCO_LIFETIMEBOUND, const Stream &s RELOCO_LIFETIMEBOUND,
    write_buffer &out RELOCO_LIFETIMEBOUND,
    optional<const typename Stream::reactor_type::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt) noexcept {
  return {r, {{s, detail::fd::write_buffered_step(out, span<const std::byte>(), true)}}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES
