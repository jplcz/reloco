// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// The Windows half of fd_ops.hpp, which includes this: fd_arg and fd_operation on iocp_platform's requests.
//
// What an operation (Op) has is described in stepped_operation.hpp.

#include "../../expected.hpp"
#include "../../lifetime.hpp"
#include "../../optional.hpp"
#include "../../phantom_borrow.hpp"
#include "../../span.hpp"
#include "../iocp_platform.hpp"
#include "stepped_operation.hpp"
#include "stream_step.hpp"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace reloco::io {

namespace detail {
/** @brief The borrow of whatever owns a socket, which a number does not show (see `phantom_borrow`). */
class RELOCO_POINTER RELOCO_PHANTOM_BORROW fd_owner_borrow {
public:
  constexpr fd_owner_borrow() noexcept = default;
  template <typename Owner>
  constexpr explicit fd_owner_borrow(const Owner &owner RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    (void)owner;
  }
};
} // namespace detail

/** @brief The socket an operation works on: a `SOCKET`, a `windows::socket_ref`, or anything with `borrow()`, such as a
 * socket of `windows/socket.hpp`. It is borrowed until the operation ends. */
class RELOCO_POINTER fd_arg {
public:
  constexpr fd_arg(SOCKET s) noexcept : socket_(s) {}
  template <typename Handle,
            std::enable_if_t<std::is_same_v<decltype(std::declval<const Handle &>().as_raw()), SOCKET>, int> = 0>
  fd_arg(const Handle &handle RELOCO_LIFETIMEBOUND) noexcept : socket_(handle.as_raw()), owner_(handle) {}
  template <
      typename Owner,
      std::enable_if_t<std::is_same_v<decltype(std::declval<const Owner &>().borrow().as_raw()), SOCKET>, long> = 0>
  fd_arg(const Owner &owner RELOCO_LIFETIMEBOUND) noexcept : socket_(owner.borrow().as_raw()), owner_(owner) {}

  [[nodiscard]] constexpr operator SOCKET() const noexcept { return socket_; }

private:
  SOCKET socket_;
  [[maybe_unused]] RELOCO_NO_UNIQUE_ADDRESS detail::fd_owner_borrow owner_{};
};

namespace detail::fd {

template <typename Reactor> constexpr void check_reactor() noexcept {
  static_assert(std::is_same_v<typename Reactor::platform_type::source_type, iocp_source>,
                "io: on Windows these operations need iocp_platform");
}

/** @brief An operation made of a step (`stream_step.hpp`), on a socket. */
template <typename Step> class RELOCO_POINTER stream_op : public stepper<Step> {
public:
  stream_op(SOCKET s, Step step RELOCO_LIFETIMEBOUND) noexcept : stepper<Step>(std::move(step)), socket_(s) {}

  [[nodiscard]] iocp_request next() noexcept {
    if constexpr (Step::reads) {
      return iocp_request::recv(socket_, this->bytes());
    } else {
      return iocp_request::send(socket_, this->bytes());
    }
  }

private:
  SOCKET socket_;
};

} // namespace detail::fd

/** @brief Runs one kind of socket operation (@p Op) at a time. Use the aliases (`read_some_operation<Reactor>`, ...)
 * and the `async_*` functions. */
template <typename Reactor, typename Op> using fd_operation = detail::stepped_operation<Reactor, Op>;

} // namespace reloco::io
