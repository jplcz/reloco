// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file io/serial_port.hpp
 * @brief A serial port on a reactor, as a stream (`stream.hpp`): for `modbus::rtu`, `serial_link`, and all else that
 * takes one.
 *
 * @code
 * using line = io::serial_transport<io::reactor>;
 * auto port = io::serial_port::open("/dev/ttyUSB0", {19200, 8, reloco::serial_parity::even});    // or "COM3"
 * if (!port) return;
 * line stream(std::move(*port));
 *
 * io::modbus_call<line, modbus::rtu> call(r, client);
 * call.start(stream, 17, modbus::read_holding_registers(100, 4), handler);
 * @endcode
 *
 * - `io::serial_port` is that of `posix/serial_port.hpp` or `windows/serial_port.hpp`. On Windows the reactor needs
 *   `iocp_platform`.
 * - A line has no end that the other side could see, so `async_finish` does nothing. Reading ends, or gives an error,
 *   when an adapter is unplugged.
 *
 * Empty unless `RELOCO_IO_HAS_FD_OPS`.
 */

#include "stream.hpp"

#if RELOCO_IO_HAS_FD_OPS

#include "../lifetime.hpp"
#include "../optional.hpp"
#include "../posix/serial_port.hpp"
#include "../send_sync.hpp"
#include "../serial_settings.hpp"
#include "../span.hpp"
#include "../windows/serial_port.hpp"
#include "detail/post_operation.hpp"
#include "detail/stream_step.hpp"
#include "reactor.hpp"

#include <cstddef>
#include <utility>

namespace reloco::io {

#if RELOCO_IO_HAS_POSIX
using reloco::posix::serial_port;
#else
using reloco::windows::serial_port;
#endif

namespace detail {

#if RELOCO_IO_HAS_POSIX
template <typename Step> using serial_op = fd::stream_op<Step>;
#else
/** @brief An operation made of a step (`stream_step.hpp`), on a serial port. */
template <typename Step> class RELOCO_POINTER serial_op : public fd::stepper<Step> {
public:
  serial_op(HANDLE h RELOCO_LIFETIMEBOUND, Step step RELOCO_LIFETIMEBOUND) noexcept
      : fd::stepper<Step>(std::move(step)), handle_(h) {}

  [[nodiscard]] iocp_request next() noexcept {
    if constexpr (Step::reads) {
      return iocp_request::read(handle_, this->bytes());
    } else {
      return iocp_request::write(handle_, this->bytes());
    }
  }

private:
  HANDLE handle_;
};
#endif

} // namespace detail

/** @brief An open serial port as a stream that owns it; see the file comment. */
template <typename Reactor> class RELOCO_OWNER serial_transport {
public:
  using reactor_type = Reactor;
  using read_operation = fd_operation<Reactor, detail::serial_op<detail::fd::read_some_step>>;
  using write_operation = fd_operation<Reactor, detail::serial_op<detail::fd::write_some_step>>;
  using finish_operation = detail::post_operation<Reactor>;
  using cancel_ref = optional<const typename Reactor::cancel_signal &>;

  explicit serial_transport(serial_port port) noexcept : port_(std::move(port)) {
    detail::fd::check_reactor<Reactor>();
  }
  /** @brief To change its settings, or to see its lines. */
  [[nodiscard]] const serial_port &port() const noexcept RELOCO_LIFETIMEBOUND { return port_; }

  template <typename Handler>
  void start_read(read_operation &op, span<std::byte> buf RELOCO_LIFETIME_CAPTURE_BY(op),
                  Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                  cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    op.start(make_op(detail::fd::read_some_step(buf)), std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_write(write_operation &op, span<const std::byte> data RELOCO_LIFETIME_CAPTURE_BY(op),
                   Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                   cancel_ref cancel RELOCO_LIFETIME_CAPTURE_BY(op)) const noexcept {
    op.start(make_op(detail::fd::write_some_step(data)), std::forward<Handler>(handler), cancel.as_ptr());
  }
  template <typename Handler>
  void start_finish(finish_operation &op, Handler &&handler RELOCO_REQUIRE_SEND_IF(handlers_cross_threads<Reactor>),
                    cancel_ref) const noexcept {
    op.start({}, std::forward<Handler>(handler));
  }

private:
  template <typename Step>
  [[nodiscard]] detail::serial_op<Step> make_op(Step step RELOCO_LIFETIMEBOUND) const noexcept RELOCO_LIFETIMEBOUND {
#if RELOCO_IO_HAS_POSIX
    return {fd_arg(port_), std::move(step)};
#else
    RELOCO_UNSAFE("the port is borrowed for the operation, and only read or written") {
      return {port_.as_raw(), std::move(step)};
    }
#endif
  }

  serial_port port_;
};

} // namespace reloco::io

#endif // RELOCO_IO_HAS_FD_OPS
