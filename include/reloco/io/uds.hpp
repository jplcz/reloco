// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uds.hpp
 * @brief Vehicle diagnostics on a reactor: a tester's requests (`uds.hpp`) over a CAN bus (`io/can.hpp`), on Linux.
 *
 * @code
 * io::uds_options options;
 * options.link.send_id = 0x7E0;                            // the engine, on most cars
 * options.link.receive_id = 0x7E8;
 * io::uds_exchange<io::reactor> ask(r, options);
 * const auto question = uds::read_data(room, 0xF190);
 * ask.start(*bus, *question, buffer, [&](reloco::result<reloco::span<const std::byte>> answer) noexcept {
 *   if (answer) { auto vin = uds::check_answer(*question, *answer); ... }
 * });
 * auto answer = co_await io::isotp_ask(r, options, *bus, *question, buffer); // C++20
 * @endcode
 *
 * - The result is the whole answer, also if that is a refusal: `uds::check_answer` tells. "Response pending" is waited
 *   for, as long as the device keeps saying so, and answers to something else are passed over.
 * - A request that wants no answer ends with an empty one as soon as it is sent.
 * - A session other than the standard one ends after 5 s without a request: send `uds::tester_present` now and then.
 * - A device is an `isotp_server` with an `uds::answer_writer` in its function.
 *
 * Empty unless `RELOCO_IO_HAS_CAN`: on Linux.
 */

#include "../uds.hpp"
#include "can.hpp"

#if RELOCO_IO_HAS_CAN

#include <cstddef>

namespace reloco::io {

struct uds_rules {
  uds::timing timing{};

  [[nodiscard]] optional<duration> wait_for(span<const std::byte> question) const noexcept {
    return uds::wants_answer(question) ? optional<duration>(timing.answer) : optional<duration>();
  }
  [[nodiscard]] isotp_verdict judge(span<const std::byte> question, span<const std::byte> message) const noexcept {
    if (!uds::is_about(question, message)) {
      return {isotp_verdict::what::ignore, {}};
    }
    if (uds::refusal_in(message) == uds::refusal::response_pending) {
      return {isotp_verdict::what::wait, timing.pending};
    }
    return {};
  }
};
using uds_options = isotp_options_for<uds_rules>;

template <typename Reactor, std::size_t MaxMessage = 4095>
using uds_exchange = isotp_exchange<Reactor, MaxMessage, uds_rules>;

} // namespace reloco::io

#endif // RELOCO_IO_HAS_CAN
