// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file uds.hpp
 * @brief Vehicle diagnostics: the messages of UDS (ISO 14229-1), for the tester and for the device. No I/O: they travel
 * over ISO-TP (`isotp.hpp`, `io/can.hpp`), or anything else that carries messages.
 *
 * @code
 * // the tester
 * auto ask = uds::read_data(room, 0xF190);                 // result: the bytes to send
 * auto value = uds::check_answer(*ask, answer);            // result: what follows the number, the VIN here
 * if (!value && value.error() == error::permission_denied) log(uds::refusal_in(answer));
 *
 * // the device
 * uds::answer_writer w(out, request);
 * switch (w.service()) {
 * case uds::service::read_data:
 *   if (w.id() == 0xF190) return w.finish(vin);            // the number is put before it
 *   return w.refuse(uds::refusal::out_of_range);
 * case uds::service::tester_present:
 *   return w.finish();                                     // empty if the tester wants no answer
 * default:
 *   return w.refuse(uds::refusal::service_not_supported);
 * }
 * @endcode
 *
 * - A device that needs longer says so ("response pending") before its answer: `check_answer` gives `try_again`, and
 *   the tester waits on. `io/uds.hpp` does that.
 * - How a key is made from a seed (`security_key`) is a secret of the maker. It says who may do something only if it is
 *   made with real cryptography, such as `hmac_sha256`, and not if it is one of the usual shifts and additions.
 */

#include "array.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <cstddef>
#include <cstdint>

namespace reloco::uds {

enum class service : std::uint8_t {
  session_control = 0x10,
  reset = 0x11,
  clear_trouble_codes = 0x14,
  read_trouble_codes = 0x19,
  read_data = 0x22,
  read_memory = 0x23,
  security_access = 0x27,
  communication_control = 0x28,
  write_data = 0x2E,
  io_control = 0x2F,
  routine_control = 0x31,
  request_download = 0x34,
  request_upload = 0x35,
  transfer_data = 0x36,
  transfer_exit = 0x37,
  write_memory = 0x3D,
  tester_present = 0x3E,
  control_trouble_codes = 0x85,
};
/** @brief Why a device does not do what it was asked for. */
enum class refusal : std::uint8_t {
  none = 0x00,
  general_reject = 0x10,
  service_not_supported = 0x11,
  sub_function_not_supported = 0x12,
  wrong_length = 0x13,
  response_too_long = 0x14,
  busy_repeat_request = 0x21,
  conditions_not_correct = 0x22,
  request_sequence_error = 0x24,
  out_of_range = 0x31,
  security_access_denied = 0x33,
  invalid_key = 0x35,
  too_many_attempts = 0x36,
  time_delay_not_expired = 0x37,
  upload_download_not_accepted = 0x70,
  transfer_data_suspended = 0x71,
  programming_failure = 0x72,
  wrong_block_sequence_counter = 0x73,
  response_pending = 0x78,
  sub_function_not_supported_in_session = 0x7E,
  service_not_supported_in_session = 0x7F,
};
enum class session : std::uint8_t { standard = 1, programming = 2, extended = 3 };
enum class reset_kind : std::uint8_t { hard = 1, key_off_on = 2, soft = 3 };
enum class routine : std::uint8_t { start = 1, stop = 2, result = 3 };

namespace detail {
/** @brief Whether the second byte says what to do, and its highest bit that no answer is wanted. */
[[nodiscard]] constexpr bool has_sub_function(service s) noexcept {
  switch (s) {
  case service::session_control:
  case service::reset:
  case service::read_trouble_codes:
  case service::security_access:
  case service::communication_control:
  case service::routine_control:
  case service::tester_present:
  case service::control_trouble_codes:
    return true;
  default:
    return false;
  }
}
/** @brief How many bytes after the first one an answer repeats. */
[[nodiscard]] constexpr std::size_t repeated(service s) noexcept {
  switch (s) {
  case service::routine_control:
    return 3;
  case service::read_data:
  case service::write_data:
  case service::io_control:
    return 2;
  case service::transfer_data:
    return 1;
  default:
    return has_sub_function(s) ? 1 : 0;
  }
}

/** @brief Puts a message together; what does not fit shows at the end. */
class RELOCO_POINTER builder {
public:
  explicit builder(span<std::byte> out RELOCO_LIFETIMEBOUND) noexcept : out_(out) {}
  builder &number(std::uint64_t v, std::size_t size) & noexcept RELOCO_LIFETIMEBOUND {
    for (std::size_t i = size; i-- != 0;) {
      if (at_ < out_.size()) {
        out_[at_] = static_cast<std::byte>(v >> (8U * i) & 0xFFU);
      }
      ++at_;
    }
    return *this;
  }
  builder &bytes(span<const std::byte> v) & noexcept RELOCO_LIFETIMEBOUND {
    if (at_ <= out_.size() && v.size() <= out_.size() - at_) {
      out_.subspan(at_, v.size()).copy_from(v);
    }
    at_ += v.size();
    return *this;
  }
  [[nodiscard]] result<span<const std::byte>> finish() const noexcept {
    if (at_ > out_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    return span<const std::byte>(out_.first(at_));
  }

private:
  span<std::byte> out_;
  std::size_t at_{0};
};
[[nodiscard]] inline std::uint32_t number_at(span<const std::byte> in, std::size_t at, std::size_t size) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 0; i < size; ++i) {
    v = v << 8U | std::to_integer<std::uint32_t>(in[at + i]);
  }
  return v;
}
} // namespace detail

// ---- what the tester asks. Each writes into `out`, and gives what to send, or `capacity_exceeded`. ----------------

using message = result<span<const std::byte>>;

[[nodiscard]] inline message change_session(span<std::byte> out RELOCO_LIFETIMEBOUND, session s) noexcept {
  detail::builder b(out);
  return b.number(0x10, 1).number(static_cast<std::uint8_t>(s), 1).finish();
}
[[nodiscard]] inline message reset(span<std::byte> out RELOCO_LIFETIMEBOUND, reset_kind k) noexcept {
  detail::builder b(out);
  return b.number(0x11, 1).number(static_cast<std::uint8_t>(k), 1).finish();
}
/** @brief "I am still here": keeps the session, which ends after 5 s of silence. There is no answer to it, unless
 * @p answer. */
[[nodiscard]] inline message tester_present(span<std::byte> out RELOCO_LIFETIMEBOUND, bool answer = false) noexcept {
  detail::builder b(out);
  return b.number(0x3E, 1).number(answer ? 0x00 : 0x80, 1).finish();
}
[[nodiscard]] inline message read_data(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint16_t id) noexcept {
  detail::builder b(out);
  return b.number(0x22, 1).number(id, 2).finish();
}
[[nodiscard]] inline message write_data(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint16_t id,
                                        span<const std::byte> value) noexcept {
  detail::builder b(out);
  return b.number(0x2E, 1).number(id, 2).bytes(value).finish();
}
/** @brief Asks for a seed; @p level is odd. The answer is empty or 0 if it is open already. */
[[nodiscard]] inline message security_seed(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t level) noexcept {
  detail::builder b(out);
  return b.number(0x27, 1).number(level & 0x7FU, 1).finish();
}
/** @brief Gives the key for the seed of the same @p level. */
[[nodiscard]] inline message security_key(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t level,
                                          span<const std::byte> key) noexcept {
  detail::builder b(out);
  return b.number(0x27, 1).number((level + 1U) & 0x7FU, 1).bytes(key).finish();
}
[[nodiscard]] inline message control_routine(span<std::byte> out RELOCO_LIFETIMEBOUND, routine what, std::uint16_t id,
                                             span<const std::byte> parameters = {}) noexcept {
  detail::builder b(out);
  return b.number(0x31, 1).number(static_cast<std::uint8_t>(what), 1).number(id, 2).bytes(parameters).finish();
}
/** @brief Trouble codes that have one of the bits of @p status: 0x08 is "confirmed". See `trouble_codes`. */
[[nodiscard]] inline message read_trouble_codes(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                std::uint8_t status = 0xFF) noexcept {
  detail::builder b(out);
  return b.number(0x1902, 2).number(status, 1).finish();
}
[[nodiscard]] inline message clear_trouble_codes(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                                 std::uint32_t group = 0xFFFFFF) noexcept {
  detail::builder b(out);
  return b.number(0x14, 1).number(group, 3).finish();
}
/** @brief Announces @p size bytes for @p address, not compressed or encrypted unless @p format says so. See
 * `block_size_in` for the answer. */
[[nodiscard]] inline message request_download(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint32_t address,
                                              std::uint32_t size, std::uint8_t format = 0) noexcept {
  detail::builder b(out);
  return b.number(0x34, 1).number(format, 1).number(0x44, 1).number(address, 4).number(size, 4).finish();
}
/** @brief A block of it. @p counter is 1 for the first one, and after 255 comes 0. */
[[nodiscard]] inline message transfer_data(span<std::byte> out RELOCO_LIFETIMEBOUND, std::uint8_t counter,
                                           span<const std::byte> data) noexcept {
  detail::builder b(out);
  return b.number(0x36, 1).number(counter, 1).bytes(data).finish();
}
[[nodiscard]] inline message transfer_exit(span<std::byte> out RELOCO_LIFETIMEBOUND,
                                           span<const std::byte> parameters = {}) noexcept {
  detail::builder b(out);
  return b.number(0x37, 1).bytes(parameters).finish();
}

// ---- what comes back ------------------------------------------------------------------------------------------------

/** @brief Whether the device answers to @p request, if it does what it says. */
[[nodiscard]] inline bool wants_answer(span<const std::byte> request) noexcept {
  return request.size() < 2 || !detail::has_sub_function(static_cast<service>(request[0])) ||
         (std::to_integer<unsigned>(request[1]) & 0x80U) == 0;
}
/** @brief Whether @p answer is about @p request; another one is late, or for somebody else. */
[[nodiscard]] inline bool is_about(span<const std::byte> request, span<const std::byte> answer) noexcept {
  if (request.empty() || answer.empty()) {
    return false;
  }
  if (answer[0] == std::byte{0x7F}) {
    return answer.size() >= 3 && answer[1] == request[0];
  }
  return std::to_integer<unsigned>(answer[0]) == std::to_integer<unsigned>(request[0]) + 0x40U;
}
/** @brief Why the device refuses; `none` if it does not. */
[[nodiscard]] inline refusal refusal_in(span<const std::byte> answer) noexcept {
  return answer.size() >= 3 && answer[0] == std::byte{0x7F} ? static_cast<refusal>(answer[2]) : refusal::none;
}
/**
 * @brief What @p answer says, after the bytes that it repeats of @p request. `permission_denied` if the device refuses
 * (`refusal_in`), `try_again` if it needs more time, `bad_message` if this is no answer to that.
 */
[[nodiscard]] inline message check_answer(span<const std::byte> request,
                                          span<const std::byte> answer RELOCO_LIFETIMEBOUND) noexcept {
  if (!is_about(request, answer)) {
    return reloco::unexpected(error::bad_message);
  }
  if (const refusal r = refusal_in(answer); r != refusal::none) {
    return reloco::unexpected(r == refusal::response_pending ? error::try_again : error::permission_denied);
  }
  const auto s = static_cast<service>(request[0]);
  const std::size_t same = 1U + detail::repeated(s);
  if (answer.size() < same || request.size() < same || answer[0] == std::byte{0x7F}) {
    return reloco::unexpected(error::bad_message);
  }
  for (std::size_t i = 1; i < same; ++i) {
    const std::byte wanted = i == 1 && detail::has_sub_function(s) ? request[i] & std::byte{0x7F} : request[i];
    if (answer[i] != wanted) {
      return reloco::unexpected(error::bad_message);
    }
  }
  return answer.subspan(same);
}
/** @brief How large a `transfer_data` may be as a whole, of what `check_answer` gives for `request_download`. */
[[nodiscard]] inline result<std::uint32_t> block_size_in(span<const std::byte> content) noexcept {
  const std::size_t n = content.empty() ? 0 : std::to_integer<std::size_t>(content[0]) >> 4U;
  if (n == 0 || n > 4 || content.size() < 1 + n) {
    return reloco::unexpected(error::bad_message);
  }
  const std::uint32_t size = detail::number_at(content, 1, n);
  return size > 2 ? result<std::uint32_t>(size) : result<std::uint32_t>(reloco::unexpected(error::bad_message));
}

/** @brief A trouble code: "P0301-00" and its state. */
struct trouble_code {
  std::uint32_t number{0};
  std::uint8_t status{0};

  /** @brief The letter and four digits of ISO 15031-6, and the kind of failure, as 8 characters. */
  [[nodiscard]] array<char, 8> text() const noexcept {
    constexpr string_view digits("0123456789ABCDEF");
    const auto digit = [&](unsigned shift) noexcept { return digits[number >> shift & 0xFU]; };
    return {string_view("PCBU")[number >> 22U & 3U],
            digits[number >> 20U & 3U],
            digit(16),
            digit(12),
            digit(8),
            '-',
            digit(4),
            digit(0)};
  }
};
/** @brief Those in what `check_answer` gives for `read_trouble_codes`. */
class RELOCO_POINTER trouble_codes {
public:
  explicit trouble_codes(span<const std::byte> content RELOCO_LIFETIMEBOUND) noexcept
      : codes_(content.empty() ? content : content.subspan(1)) {}
  [[nodiscard]] std::size_t size() const noexcept { return codes_.size() / 4U; }
  [[nodiscard]] trouble_code operator[](std::size_t i) const noexcept {
    return {detail::number_at(codes_, 4U * i, 3), std::to_integer<std::uint8_t>(codes_[4U * i + 3U])};
  }

private:
  span<const std::byte> codes_;
};

// ---- the device -----------------------------------------------------------------------------------------------------

/** @brief Reads a request, and writes the answer; see the file comment. A request that is too short for its service
 * gives `wrong_length`, whatever the program says. */
class RELOCO_POINTER answer_writer {
public:
  answer_writer(span<std::byte> out RELOCO_LIFETIMEBOUND, span<const std::byte> request RELOCO_LIFETIMEBOUND) noexcept
      : out_(out), request_(request) {}

  [[nodiscard]] uds::service service() const noexcept {
    return static_cast<uds::service>(request_.empty() ? std::byte{0} : request_[0]);
  }
  /** @brief What to do exactly, for services that have that: a `session`, a `reset_kind`, a `routine`. 0 for others. */
  [[nodiscard]] std::uint8_t sub_function() const noexcept {
    return detail::has_sub_function(service()) && request_.size() > 1
               ? static_cast<std::uint8_t>(std::to_integer<unsigned>(request_[1]) & 0x7FU)
               : std::uint8_t{0};
  }
  /** @brief The number of the data or the routine; 0 for services without one. */
  [[nodiscard]] std::uint16_t id() const noexcept {
    const std::size_t n = detail::repeated(service());
    return n >= 2 && complete() ? static_cast<std::uint16_t>(detail::number_at(request_, n - 1U, 2)) : std::uint16_t{0};
  }
  /** @brief What follows. */
  [[nodiscard]] span<const std::byte> data() const noexcept {
    return complete() ? request_.subspan(1U + detail::repeated(service())) : span<const std::byte>();
  }

  /** @brief Done, with @p content after what an answer repeats. Empty if the tester wants no answer. */
  [[nodiscard]] message finish(span<const std::byte> content = {}) const noexcept {
    if (!complete()) {
      return refuse(refusal::wrong_length);
    }
    if (!wants_answer(request_)) {
      return span<const std::byte>();
    }
    detail::builder b(out_);
    b.number(static_cast<unsigned>(service()) + 0x40U, 1);
    if (const std::size_t n = detail::repeated(service()); n != 0) {
      const std::uint8_t first = detail::has_sub_function(service()) ? sub_function() : code_at(1);
      b.number(first, 1).bytes(request_.subspan(2, n - 1U));
    }
    return b.bytes(content).finish();
  }
  [[nodiscard]] message refuse(refusal why) const noexcept {
    detail::builder b(out_);
    return b.number(0x7F, 1)
        .number(static_cast<std::uint8_t>(service()), 1)
        .number(static_cast<std::uint8_t>(complete() || why == refusal::service_not_supported ? why
                                                                                              : refusal::wrong_length),
                1)
        .finish();
  }

private:
  [[nodiscard]] bool complete() const noexcept { return request_.size() > detail::repeated(service()); }
  [[nodiscard]] std::uint8_t code_at(std::size_t i) const noexcept {
    return std::to_integer<std::uint8_t>(request_[i]);
  }

  span<std::byte> out_;
  span<const std::byte> request_;
};

/** @brief How long to wait: for an answer, and after "response pending" for the next word. */
struct timing {
  duration answer{duration::from_millis(1000)};
  duration pending{duration::from_millis(5100)};
};

} // namespace reloco::uds
