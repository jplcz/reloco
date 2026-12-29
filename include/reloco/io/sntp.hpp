// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file sntp.hpp
 * @brief Asks a time server on a reactor (`sntp.hpp`).
 *
 * @code
 * auto socket = io::udp_bind(...);                         // any not blocking udp_socket, also a shared one
 * io::sntp_query<io::reactor> query(r);
 * query.start(*socket, server, random, [](reloco::result<reloco::sntp::answer> a) noexcept {
 *   if (a) { reloco::sntp::clock clock(*a); ... }
 * });
 * auto a = co_await io::sntp_ask(r, *socket, server, random);              // C++20
 * @endcode
 *
 * - `server` has port 123 (`sntp::port`): of a machine of your own, or one that `net::resolve` finds.
 * - `random` has to be unpredictable, 64 bits from the system or from a hardware generator: it is all that keeps
 *   strangers from answering.
 * - The time is right when the handler runs, less what the program takes until it reads it: use `sntp::clock` with the
 *   reactor's `now()`.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "../sntp.hpp"
#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../array.hpp"
#include "../duration.hpp"
#include "../expected.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../span.hpp"
#include "detail/operation_awaiter.hpp"
#include "detail/udp_query.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::io {

struct sntp_options {
  duration wait{duration::from_secs(2)}; ///< For an answer; after that long, the question is sent again.
  unsigned attempts{3};
};

namespace detail {
struct sntp_protocol {
  using value_type = sntp::answer;
  using options_type = sntp_options;
  static constexpr std::size_t max_answer = 256; // more than we read: extensions may follow

  [[nodiscard]] span<const std::byte> ask(std::uint64_t random) noexcept RELOCO_LIFETIMEBOUND {
    out = sntp::request(random);
    return out.as_span();
  }
  [[nodiscard]] static duration wait(const sntp_options &options, unsigned) noexcept { return options.wait; }
  [[nodiscard]] static result<sntp::answer> read(span<const std::byte> in, std::uint64_t random, instant asked,
                                                 instant now) noexcept {
    return sntp::read_answer(in, random, asked, now);
  }
  array<std::byte, sntp::message_size> out{};
};
} // namespace detail

/** @brief One question at a time; see the file comment. The handler gets what `sntp::read_answer` makes of the answer:
 * `timed_out` if there is none, `busy` or `permission_denied` if the server does not want to be asked (do not go on
 * asking it), or the error of the socket. */
template <typename Reactor> class sntp_query : public detail::udp_query<Reactor, detail::sntp_protocol> {
public:
  explicit sntp_query(const Reactor &r RELOCO_LIFETIMEBOUND, const sntp_options &options = {}) noexcept
      : detail::udp_query<Reactor, detail::sntp_protocol>(r, options) {}
};

} // namespace reloco::io

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief `co_await`: asks @p server and yields its `sntp::answer` (see `sntp_query::start`). */
template <typename Reactor>
detail::operation_awaiter<Reactor, sntp_query<Reactor>, detail::start_udp_query<sntp_query<Reactor>>>
sntp_ask(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &socket RELOCO_LIFETIMEBOUND,
         const reloco::net::socket_address &server, std::uint64_t random,
         optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt,
         const sntp_options &options = {}) noexcept {
  return {r, options, {socket, server, random}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS
