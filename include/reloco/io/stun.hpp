// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file io/stun.hpp
 * @brief Asks a STUN server on a reactor by which address others see a socket (`net/stun.hpp`).
 *
 * @code
 * io::stun_query<io::reactor> query(r);
 * query.start(socket, server, random, [](reloco::result<reloco::net::socket_address> me) noexcept { ... });
 * auto me = co_await io::stun_ask(r, socket, server, random);              // C++20
 * @endcode
 *
 * - `socket` is the one that others will talk to: the address is good for no other. Nobody else may receive from it
 *   meanwhile, so ask before a `dtls_socket` has it.
 * - `server` has port 3478 (`net::stun::port`).
 * - `random` has to be unpredictable, 64 bits from the system or from a hardware generator: it is all that keeps
 *   strangers from answering.
 *
 * Empty unless `RELOCO_IO_HAS_SOCKETS`.
 */

#include "../net/stun.hpp"
#include "sockets.hpp"

#if RELOCO_IO_HAS_SOCKETS

#include "../array.hpp"
#include "../duration.hpp"
#include "../expected.hpp"
#include "../instant.hpp"
#include "../lifetime.hpp"
#include "../net/address.hpp"
#include "../optional.hpp"
#include "../random.hpp"
#include "../span.hpp"
#include "detail/operation_awaiter.hpp"
#include "detail/udp_query.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::io {

struct stun_options {
  duration wait{duration::from_millis(500)}; ///< For the first answer; twice as long each time that it is asked again.
  unsigned attempts{6};                      ///< So it gives up after half a minute.
};

namespace detail {
struct stun_protocol {
  using value_type = reloco::net::socket_address;
  using options_type = stun_options;
  static constexpr std::size_t max_answer = 548;

  [[nodiscard]] span<const std::byte> ask(std::uint64_t random) noexcept RELOCO_LIFETIMEBOUND {
    const auto written = reloco::net::stun::write_request(out.as_span(), id_of(random));
    const std::size_t size = written ? written->size() : 0; // it has room enough
    return out.as_span().first(size);
  }
  [[nodiscard]] static duration wait(const stun_options &options, unsigned n) noexcept {
    return duration::from_nanos(options.wait.as_nanos() << std::min(n, 16U));
  }
  [[nodiscard]] static result<reloco::net::socket_address> read(span<const std::byte> in, std::uint64_t random, instant,
                                                                instant) noexcept {
    return reloco::net::stun::read_response(in, id_of(random));
  }
  [[nodiscard]] static reloco::net::stun::transaction_id id_of(std::uint64_t random) noexcept {
    splitmix64 more(random);
    const array<std::uint64_t, 2> words{{more(), more()}};
    reloco::net::stun::transaction_id id{};
    for (std::size_t i = 0; i < id.size(); ++i) {
      id[i] = static_cast<std::byte>(words[i / 8] >> (i % 8 * 8) & 0xFFU);
    }
    return id;
  }
  array<std::byte, 28> out{};
};
} // namespace detail

/** @brief One question at a time; see the file comment. The handler gets the address, or `timed_out`, an error of
 * `net::stun::read_response`, or that of the socket. */
template <typename Reactor> class stun_query : public detail::udp_query<Reactor, detail::stun_protocol> {
public:
  explicit stun_query(const Reactor &r RELOCO_LIFETIMEBOUND, const stun_options &options = {}) noexcept
      : detail::udp_query<Reactor, detail::stun_protocol>(r, options) {}
};

} // namespace reloco::io

#if RELOCO_HAS_COROUTINES

namespace reloco::io {

/** @brief `co_await`: asks @p server and yields the address of @p socket that it sees. */
template <typename Reactor>
detail::operation_awaiter<Reactor, stun_query<Reactor>, detail::start_udp_query<stun_query<Reactor>>>
stun_ask(const Reactor &r RELOCO_LIFETIMEBOUND, const reloco::net::udp_socket &socket RELOCO_LIFETIMEBOUND,
         const reloco::net::socket_address &server, std::uint64_t random,
         optional<const typename Reactor::cancel_signal &> cancel RELOCO_LIFETIMEBOUND = nullopt,
         const stun_options &options = {}) noexcept {
  return {r, options, {socket, server, random}, cancel.as_ptr()};
}

} // namespace reloco::io

#endif // RELOCO_HAS_COROUTINES

#endif // RELOCO_IO_HAS_SOCKETS
