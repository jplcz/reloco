// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// The stream operations of fd_ops.hpp and buffered.hpp, without the system calls: a step says what to read or write
// next and whether it is finished. fd_ops.hpp runs them on readiness (POSIX), request_ops.hpp on requests (Windows).
//
//   value_type                                    what the operation yields
//   static constexpr bool reads                   whether it reads or writes
//   optional<result<value_type>> check()          the outcome, once there is one; may be asked again
//   span<std::byte> room()                        reading: where the next bytes go
//   span<const std::byte> data()                  writing: the next bytes
//   void moved(std::size_t n)                     n of them were read (0: the end) or written

#include "../../expected.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../span.hpp"

#include <cstddef>
#include <utility>

namespace reloco::io::detail::fd {

class RELOCO_POINTER read_some_step {
public:
  using value_type = std::size_t;
  static constexpr bool reads = true;

  explicit read_some_step(span<std::byte> buf RELOCO_LIFETIMEBOUND) noexcept : buf_(buf) {}
  [[nodiscard]] optional<result<value_type>> check() const noexcept {
    return got_.has_value() ? optional<result<value_type>>(result<value_type>(*got_)) : nullopt;
  }
  [[nodiscard]] span<std::byte> room() const noexcept { return buf_; }
  void moved(std::size_t n) noexcept { got_ = n; }

private:
  span<std::byte> buf_;
  optional<std::size_t> got_{};
};

/** @brief Reads until the buffer is full or the stream ends; yields the bytes read. */
class RELOCO_POINTER read_all_step {
public:
  using value_type = std::size_t;
  static constexpr bool reads = true;

  explicit read_all_step(span<std::byte> buf RELOCO_LIFETIMEBOUND) noexcept : buf_(buf) {}
  [[nodiscard]] optional<result<value_type>> check() const noexcept {
    return ended_ || done_ == buf_.size() ? optional<result<value_type>>(result<value_type>(done_)) : nullopt;
  }
  [[nodiscard]] span<std::byte> room() const noexcept { return buf_.subspan(done_); }
  void moved(std::size_t n) noexcept {
    done_ += n;
    ended_ = n == 0;
  }

private:
  span<std::byte> buf_;
  std::size_t done_{0};
  bool ended_{false};
};

class RELOCO_POINTER write_some_step {
public:
  using value_type = std::size_t;
  static constexpr bool reads = false;

  explicit write_some_step(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept : data_(data) {}
  [[nodiscard]] optional<result<value_type>> check() const noexcept {
    return put_.has_value() ? optional<result<value_type>>(result<value_type>(*put_)) : nullopt;
  }
  [[nodiscard]] span<const std::byte> data() const noexcept { return data_; }
  void moved(std::size_t n) noexcept { put_ = n; }

private:
  span<const std::byte> data_;
  optional<std::size_t> put_{};
};

/** @brief Writes everything; yields its size. */
class RELOCO_POINTER write_all_step {
public:
  using value_type = std::size_t;
  static constexpr bool reads = false;

  explicit write_all_step(span<const std::byte> data RELOCO_LIFETIMEBOUND) noexcept : data_(data) {}
  [[nodiscard]] optional<result<value_type>> check() const noexcept {
    return done_ == data_.size() ? optional<result<value_type>>(result<value_type>(done_)) : nullopt;
  }
  [[nodiscard]] span<const std::byte> data() const noexcept { return data_.subspan(done_); }
  void moved(std::size_t n) noexcept { done_ += n; }

private:
  span<const std::byte> data_;
  std::size_t done_{0};
};

/** @brief Runs a step in parts, as `stepped_operation` wants it (its `advance`). */
template <typename Step> class RELOCO_POINTER stepper {
public:
  using value_type = typename Step::value_type;

  explicit stepper(Step step RELOCO_LIFETIMEBOUND) noexcept : step_(std::move(step)) {}

  [[nodiscard]] optional<result<value_type>> advance(optional<result<std::size_t>> last) noexcept {
    if (last.has_value()) {
      if (!*last) {
        return optional<result<value_type>>(reloco::unexpected(last->error()));
      }
      step_.moved(**last);
    }
    for (;;) {
      if (optional<result<value_type>> done = step_.check(); done.has_value() || !bytes().empty()) {
        return done;
      }
      step_.moved(0); // no room, or nothing to write: a part of 0 bytes would wait all the same
    }
  }
  /** @brief Where the next part reads to, or what it writes. */
  [[nodiscard]] auto bytes() noexcept {
    if constexpr (Step::reads) {
      return step_.room();
    } else {
      return step_.data();
    }
  }

private:
  Step step_;
};

} // namespace reloco::io::detail::fd
