// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lorawan.hpp
 * @brief A device in a LoRaWAN network: few bytes at a time, over kilometers, for years from a battery. Everything but
 * the radio itself: this says what the radio has to do and when, and your program does it.
 *
 * @code
 * namespace lorawan = reloco::lorawan;
 * lorawan::device<> node(lorawan::eu868, {0x70B3D57ED0000001, 0, app_key});
 * if (flash_has_state) (void)node.resume(from_flash);                         // else, or if it fails:
 * if (!node.is_joined()) (void)node.join();
 * for (;;) {
 *   const auto now = reloco::instant::now();
 *   const auto todo = node.poll(now);
 *   switch (todo.kind) {
 *   case lorawan::action_kind::store:    write_flash(node.state()); node.stored(); break;
 *   case lorawan::action_kind::transmit: radio_send(todo.radio, node.frame()); node.transmitted(instant::now()); break;
 *   case lorawan::action_kind::listen:                                        // from todo.at, for todo.symbols symbols
 *     if (auto m = radio_receive(todo, buffer)) handle(node.received(instant::now(), m->bytes, m->snr));
 *     else handle(node.silence(instant::now()));
 *     break;
 *   case lorawan::action_kind::wait:     sleep_until(todo.at); break;
 *   case lorawan::action_kind::nothing:  sleep_until_there_is_something(); (void)node.send(1, measured); break;
 *   }
 * }
 * @endcode
 *
 * `handle` gets an `event`: `joined`, `not_joined` (call `join` again), `finished` (now `send` may be called again),
 * or `message`. What came for the application is in `port` and `payload`, with `finished` too.
 *
 * - LoRaWAN 1.0.4, which networks of 1.1 and the older ones also take. Of class A: it receives only for a moment, one
 *   and two seconds after it has sent. With `always_listening` of class C: it also receives at all other times, which
 *   needs about 10 mA. Not here: class B, multicast, the LR-FHSS rates.
 * - The radio sends LoRa with the sync word 0x34, a preamble of 8 symbols, the explicit header and the coding rate 4/5;
 *   what it sends has a CRC (`radio.up`), and what it receives has inverted IQ and no CRC.
 * - **Time**: `transmitted` needs the time at which the last bit was sent, to the millisecond, best from the interrupt.
 *   `clock_error` is how wrong the sum of everything can be after 6 seconds. More costs energy, too little costs
 * answers.
 * - **Store**: a counter that is used twice breaks the encryption, and networks ignore the message. So before such a
 *   thing could happen after a loss of power, `poll` wants `state` to be stored, and does not go on before `stored`.
 *   That is once in 64 messages, and after each answer. It has the keys in it: store it as you store keys.
 * - **Rules**: it keeps to the part of the time that a region allows, so that it may take minutes until something is
 *   sent. After a loss of power it does not know what it has sent before.
 * - The network chooses the rate and the power (`adaptive`), which is for devices that do not move. If it is silent,
 *   the device goes slower step by step.
 * - AES is by the crypto library, chosen as for `digest.hpp`, or your own @p Blocks; see
 * `detail/crypto/block_engine.hpp`.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/crypto/block_engine.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "lorawan_frame.hpp"
#include "lorawan_region.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco::lorawan {

struct settings {
  bool adaptive{true};          ///< The network chooses the rate. Not for devices that move.
  std::uint8_t rate{0};         ///< To begin with if it did not join, and always if it is not `adaptive`.
  std::uint8_t tries{8};        ///< So often is something sent that has to be acknowledged; at most 15.
  bool always_listening{false}; ///< Class C. The network has to know that.
  std::int8_t antenna_gain{0};  ///< In dB over a radiator to all sides.
  std::int8_t most_power{22};   ///< What the radio can do, in dBm.
  duration clock_error{duration::from_millis(10)};
  /** @brief With 72 channels: most networks listen on 8 of them only. 1 to 8: which; 0: try all. */
  std::uint8_t sub_band{0};
  /** @brief The network counts its nonces, as 1.0.4 demands: then nobody can use an old answer to a join. */
  bool network_counts{false};
};

/** @brief A channel of a region where the network gives them. */
struct channel {
  std::uint32_t frequency{0}; ///< 0: there is none.
  std::uint32_t answers{0};   ///< The frequency of the first window; 0: the same.
  std::uint8_t slowest{0};
  std::uint8_t fastest{0};
};

/** @brief All that has to outlive a loss of power. */
struct state {
  std::uint16_t nonce{0};                  ///< The next one for a join. Never begin again with 0.
  optional<std::uint32_t> network_nonce{}; ///< The last one of the network.
  bool joined{false};
  std::uint32_t address{0};
  session_keys keys{};
  std::uint32_t up{0};   ///< Counters below this may have been used.
  std::uint32_t down{0}; ///< The next one of the network, at least.
  std::uint8_t rate{0};
  std::uint8_t power{0}; ///< So many times 2 dB less than the most.
  std::uint8_t repeats{1};
  std::uint8_t offset{0};
  std::uint8_t second_rate{0};
  std::uint32_t second_frequency{0};
  std::uint8_t delay{1};
  std::uint8_t duty{0}; ///< It may send in one of 2^duty parts of the time.
  bool short_up{false}; ///< No message longer than 400 ms.
  bool short_down{false};
  std::int8_t most_power{0};
  array<channel, 16> channels{};
  array<std::uint16_t, 5> mask{}; ///< Which channels are used.
};

/** @brief What the radio has to be set to. */
struct radio {
  std::uint32_t frequency{0}; ///< In Hz.
  data_rate rate{};
  std::int8_t power{0};       ///< In dBm, at the antenna connector.
  bool up{false};             ///< It sends: with a CRC and normal IQ. Else inverted, without.
  std::int16_t free_below{0}; ///< If not 0: first listen for `listen_for` microseconds; if there is more, call `busy`.
  std::uint16_t listen_for{0};
};

enum class action_kind : std::uint8_t {
  nothing,  ///< Until something is to be sent.
  wait,     ///< Until `at`.
  store,    ///< Store `state()`, then call `stored`.
  transmit, ///< Send `frame()`, then call `transmitted`, or `busy`.
  listen,   ///< Then call `received` or `silence`.
};
/** @brief What to do next. `poll` says the same again until you tell what came of it. */
struct action {
  action_kind kind{action_kind::nothing};
  lorawan::radio radio{};
  instant at{};              ///< When to begin with it.
  std::uint16_t symbols{0};  ///< Listen: stop if nothing has begun after so many; 0: go on until `until`.
  optional<instant> until{}; ///< Then call `poll`. None: listen until there is something to send.
};

enum class event_kind : std::uint8_t {
  nothing,    ///< Go on with `poll`.
  joined,     ///< Now `send`.
  not_joined, ///< Nobody answered.
  finished,   ///< What was sent is done with.
  message,    ///< Something came; what was sent is not done with, or there was nothing.
};
struct link_quality {
  std::uint8_t margin{0};   ///< So many dB better than needed.
  std::uint8_t gateways{0}; ///< So many heard it.
};
struct network_time {
  std::uint32_t seconds{0}; ///< Since January 6, 1980 without leap seconds (GPS).
  std::uint8_t fraction{0}; ///< And so many 1/256 of a second,
  instant at{};             ///< at this moment of our own clock.
};
/** @brief What happened. */
struct RELOCO_POINTER event {
  event_kind kind{event_kind::nothing};
  bool acknowledged{false}; ///< `finished`: the network has it. Only if that was wanted.
  bool more{false};         ///< The network has more: send something soon, maybe `send_empty`.
  bool wants_answer{false}; ///< The same, as it wants to know that this one came, or has changed something.
  optional<std::uint8_t> port{};
  span<const std::byte> payload{}; ///< In what you gave to `received`.
  optional<link_quality> link{};
  optional<network_time> time{};
};

/** @brief See the file comment. @p Blocks: AES. */
template <typename Blocks = reloco::detail::block_engine> class device {
  static_assert(Blocks::supported, "LoRaWAN needs AES: define one of the RELOCO_CRYPTO_* macros (see digest.hpp)");

public:
  explicit device(const region &where RELOCO_LIFETIMEBOUND, const identity &me, const settings &with = {}) noexcept
      : region_(where), me_(me), settings_(with), random_(me.device ^ 0x4C6F'5261'5741'4Eull) {
    RELOCO_ASSERT(with.tries >= 1 && with.tries <= 15 && with.sub_band <= 8, "lorawan: impossible settings");
    reset_session();
  }
  device(const device &) = delete;
  device &operator=(const device &) = delete;
  ~device() {
    secure_wipe(me_.key);
    secure_wipe(state_.keys.network);
    secure_wipe(state_.keys.application);
  }

  // ---- What the program wants

  /** @brief Asks for a session, and forgets the one it has. After `not_joined` call it again: each time takes another
   * rate or channel, and with time there are longer pauses. `busy`: it is not finished with something else.
   * `capacity_exceeded`: all 65536 nonces are used, and the device needs another identity. */
  [[nodiscard]] result<void> join() noexcept {
    if (phase_ != phase::idle) {
      return reloco::unexpected(error::busy);
    }
    if (state_.nonce == 0xFFFFU) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    RELOCO_ASSIGN_OR_RETURN(const auto request, make_join_request<Blocks>(me_, state_.nonce));
    reset_session();
    fixed_channel_ = nullopt;
    const std::uint8_t slowest = region_.slowest(state_.short_up);
    if (region_.is_fixed) { // by turns a narrow channel and a wide one, and another 8 each time
      const std::uint32_t group = settings_.sub_band != 0 ? settings_.sub_band - 1U : attempts_ / 2U % 8U;
      const bool wide = attempts_ % 2U != 0;
      fixed_channel_ = wide ? 64U + group : group * 8U + random_below(8);
      tx_rate_ = wide ? region_.wide_rate : slowest;
    } else {
      tx_rate_ = static_cast<std::uint8_t>(region_.first_rates - 1U - attempts_ % (region_.first_rates - slowest));
    }
    ++state_.nonce;
    must_store_ = true;
    buffer_.as_span().first(request.size()).copy_from(request);
    used_ = request.size();
    joining_ = true;
    confirmed_ = false;
    left_ = 1;
    phase_ = phase::pending;
    return {};
  }
  /** @brief A session that was agreed on before, without `join` (ABP). Only once in the life of the device: after that
   * `resume`, as the counters have to go on. */
  void use_session(std::uint32_t address, const session_keys &keys) noexcept {
    RELOCO_ASSERT(phase_ == phase::idle, "lorawan: use_session while something is sent");
    reset_session();
    state_.address = address;
    state_.keys = keys;
    begin_session(std::max(settings_.rate, region_.slowest(state_.short_up)));
  }
  /** @brief Goes on with what was stored. `invalid_argument` if it is not possible in this region; then join. */
  [[nodiscard]] result<void> resume(const lorawan::state &from) noexcept {
    RELOCO_ASSERT(phase_ == phase::idle, "lorawan: resume while something is sent");
    if (!is_possible(from)) {
      return reloco::unexpected(error::invalid_argument);
    }
    state_ = from;
    counter_ = from.up;
    return {};
  }

  [[nodiscard]] bool is_joined() const noexcept { return state_.joined; }
  /** @brief Whether nothing is being sent, so that `send` may be called. */
  [[nodiscard]] bool is_idle() const noexcept { return phase_ == phase::idle; }
  /** @brief How many bytes `send` takes now. It changes with the rate, and answers to the network need room too: if it
   * is too little because of them, `send_empty` brings them away. */
  [[nodiscard]] std::size_t room() const noexcept {
    const std::size_t all = region_.room(state_.rate, state_.short_up);
    return all - std::min(all, options_size());
  }
  /**
   * @brief Sends @p payload to @p port, from 1 to 223. @p confirmed: the network has to acknowledge it, and it is sent
   * again until it does. Only for what is rare and matters, as networks have little time to send.
   *
   * `not_connected`: join first. `busy`: the last one is not finished. `message_too_large`: more than `room()`.
   * `capacity_exceeded`: 2^32 messages were sent, join again.
   */
  [[nodiscard]] result<void> send(std::uint8_t port, span<const std::byte> payload, bool confirmed = false) noexcept {
    if (port == 0 || port > 223) {
      return reloco::unexpected(error::invalid_argument);
    }
    return build(port, payload, confirmed);
  }
  /** @brief Sends nothing but what the network has to know, and gives it the chance to send something. */
  [[nodiscard]] result<void> send_empty() noexcept { return build(nullopt, {}, false); }

  /** @brief With the next message, asks how well we are heard: `event::link`. */
  void ask_link() noexcept { asks_link_ = true; }
  /** @brief With the next message, asks what time it is: `event::time`. */
  void ask_time() noexcept { asks_time_ = true; }
  /** @brief What networks are told about the battery: 1 is empty and 254 full; 0: it has another supply. */
  void set_battery(std::uint8_t level) noexcept { battery_ = level; }
  /** @brief The rate, if it is not `adaptive`. `invalid_argument` if no channel has it. */
  [[nodiscard]] result<void> set_rate(std::uint8_t rate) noexcept {
    if (!has_channel(state_.mask, rate)) {
      return reloco::unexpected(error::invalid_argument);
    }
    state_.rate = rate;
    return {};
  }

  // ---- What the radio does

  /** @brief What to do next. */
  [[nodiscard]] action poll(instant now) noexcept {
    in_window_ = false;
    switch (phase_) {
    case phase::idle:
      return must_store_ ? action{action_kind::store, {}, now, 0, {}} : meanwhile(now, nullopt);
    case phase::pending:
      if (must_store_) {
        return {action_kind::store, {}, now, 0, {}};
      }
      if (now >= ready_ && !choose_channel(now)) {
        return meanwhile(now, ready_);
      }
      if (now < ready_) {
        return meanwhile(now, ready_);
      }
      phase_ = phase::sending;
      return transmission(now);
    case phase::sending:
      return transmission(now);
    case phase::first:
    case phase::second:
      break;
    }
    const action a = window(phase_ == phase::first);
    if (settings_.always_listening && state_.joined && now < a.at) {
      return meanwhile(now, a.at);
    }
    in_window_ = true;
    return a;
  }
  /** @brief What to send. */
  [[nodiscard]] span<const std::byte> frame() const noexcept RELOCO_LIFETIMEBOUND {
    return buffer_.as_span().first(used_);
  }
  /** @brief `state()` is stored. */
  void stored() noexcept { must_store_ = false; }
  [[nodiscard]] const lorawan::state &state() const noexcept RELOCO_LIFETIMEBOUND { return state_; }

  /** @brief The last bit was sent at @p end. */
  void transmitted(instant end) noexcept {
    RELOCO_ASSERT(phase_ == phase::sending, "lorawan: transmitted, but nothing was to be sent");
    sent_ = end;
    was_sent_ = true;
    const std::uint64_t took = region_.rates[tx_rate_].airtime(used_, true);
    const std::size_t band = region_.band_of(up_frequency(tx_channel_));
    if (band < region::most_bands) {
      free_[band] = end + duration::from_micros(took * (std::uint64_t{region_.bands[band].part} - 1U));
    }
    all_free_ = end + duration::from_micros(took * ((std::uint64_t{1} << state_.duty) - 1U));
    if (joining_) { // 1 % in the first hour, then 0.1 %, and 0.01 % after 11 hours
      if (attempts_ == 0) {
        first_attempt_ = end;
      }
      const std::uint64_t since = (end - std::min(end, first_attempt_)).as_secs();
      const std::uint64_t pause = since < 3600 ? 99U : since < std::uint64_t{11} * 3600U ? 999U : 9999U;
      join_free_ = end + duration::from_micros(took * pause);
    }
    phase_ = phase::first;
  }
  /** @brief Somebody else is sending on this channel, so nothing was sent. It takes another one, or waits. */
  void busy(instant now) noexcept {
    RELOCO_ASSERT(phase_ == phase::sending, "lorawan: busy, but nothing was to be sent");
    phase_ = phase::pending;
    ready_ = now + duration::from_millis(std::uint64_t{20} + random_below(200));
  }
  /** @brief Nothing came while it listened. */
  [[nodiscard]] event silence(instant now) noexcept { return in_window_ ? missed(now) : event{}; }
  /** @brief @p bytes came; they are decrypted where they are. @p snr: how much stronger than the noise, in dB. */
  [[nodiscard]] event received(instant now, span<std::byte> bytes RELOCO_LIFETIMEBOUND, int snr) noexcept {
    const bool in_window = in_window_;
    if (joining_) {
      return in_window ? joined(now, bytes) : event{};
    }
    event e;
    if (!state_.joined || !accept(bytes, snr, e)) { // not for us, damaged, or from somebody else
      return in_window ? missed(now) : event{};
    }
    must_store_ = true;
    e.kind = event_kind::message;
    e.acknowledged = e.acknowledged && confirmed_ && was_sent_;
    silent_ = 0;
    if (!in_window && !e.acknowledged) {
      return e;
    }
    in_window_ = false;
    if (confirmed_ && !e.acknowledged && left_ > 1) {
      again(now);
      return e;
    }
    e.kind = event_kind::finished;
    was_sent_ = false;
    phase_ = phase::idle;
    return e;
  }

private:
  enum class phase : std::uint8_t { idle, pending, sending, first, second };
  static constexpr std::uint32_t reserve = 64;   // counters between two times that it stores
  static constexpr std::uint32_t ask_after = 64; // messages without an answer
  static constexpr std::uint32_t slower_after = 32;
  static constexpr std::size_t most_options = 15;

  [[nodiscard]] std::uint32_t random_below(std::uint32_t n) noexcept {
    return static_cast<std::uint32_t>(random_.next() % n);
  }

  // ---- The session

  [[nodiscard]] std::size_t given_channels() const noexcept { return region_.channels[2] != 0 ? 3U : 2U; }
  /** @brief All that the network can change, as the region says. */
  void reset_session() noexcept {
    lorawan::state s;
    s.nonce = state_.nonce;
    s.network_nonce = state_.network_nonce;
    s.rate = settings_.rate;
    s.second_rate = region_.second_rate;
    s.second_frequency = region_.second_frequency;
    s.short_up = region_.starts_with_time_limit;
    s.short_down = region_.starts_with_time_limit;
    s.most_power = region_.power;
    if (!region_.is_fixed) {
      for (std::size_t i = 0; i < given_channels(); ++i) {
        s.channels[i] = {region_.channels[i], 0, 0, static_cast<std::uint8_t>(region_.first_rates - 1U)};
      }
    }
    secure_wipe(state_.keys.network);
    secure_wipe(state_.keys.application);
    state_ = s;
    state_.mask = usual_mask();
    counter_ = 0;
    options_used_ = 0;
    sticky_used_ = 0;
    silent_ = 0;
    must_acknowledge_ = false;
  }
  /** @brief The channels that are used if the network says nothing. */
  [[nodiscard]] array<std::uint16_t, 5> usual_mask() const noexcept {
    array<std::uint16_t, 5> m{};
    if (!region_.is_fixed) {
      for (std::size_t i = 0; i < state_.channels.size(); ++i) {
        m[0] = static_cast<std::uint16_t>(m[0] | (state_.channels[i].frequency != 0 ? 1U << i : 0U));
      }
    } else if (settings_.sub_band == 0) {
      m = {0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0x00FF};
    } else {
      set_group(m, settings_.sub_band - 1U, true);
    }
    return m;
  }
  /** @brief Of 72 channels, 8 narrow ones and their wide one. */
  static void set_group(array<std::uint16_t, 5> &m, std::uint32_t group, bool on) noexcept {
    const std::uint32_t narrow = group % 2U == 0 ? 0x00FFU : 0xFF00U;
    const std::uint32_t wide = 1U << group;
    std::uint16_t &n = m[group / 2U];
    n = static_cast<std::uint16_t>(on ? n | narrow : n & ~narrow);
    m[4] = static_cast<std::uint16_t>(on ? m[4] | wide : m[4] & ~wide);
  }
  void begin_session(std::uint8_t rate) noexcept {
    state_.joined = true;
    state_.rate = has_channel(state_.mask, rate) ? rate : region_.slowest(state_.short_up);
    must_store_ = true;
    attempts_ = 0;
  }
  [[nodiscard]] bool is_possible(const lorawan::state &s) const noexcept {
    bool good = s.rate < region_.up_rates && region_.rates[s.rate].exists() && s.power <= region_.power_steps &&
                s.repeats >= 1 && s.repeats <= 15 && s.offset <= region_.most_offset && is_answer_rate(s.second_rate) &&
                s.second_frequency != 0 && s.delay >= 1 && s.delay <= 15 && s.duty <= 15;
    for (std::size_t i = 0; i < s.channels.size(); ++i) {
      const channel &c = s.channels[i];
      good = good && c.slowest <= c.fastest && c.fastest < region_.up_rates &&
             (region_.is_fixed || c.frequency != 0 || (unsigned{s.mask[0]} >> i & 1U) == 0) &&
             (region_.is_fixed || i >= given_channels() || c.frequency == region_.channels[i]);
    }
    return good && (region_.is_fixed ? s.mask[4] <= 0xFFU : true);
  }
  [[nodiscard]] event joined(instant now, span<std::byte> bytes) noexcept {
    const auto a = read_join_accept<Blocks>(me_.key, bytes);
    if (!a || a->offset > region_.most_offset || !is_answer_rate(a->second_rate) || is_old(a->nonce)) {
      return missed(now);
    }
    const auto keys = keys_of<Blocks>(me_.key, *a, static_cast<std::uint16_t>(state_.nonce - 1U));
    if (!keys) {
      return missed(now);
    }
    state_.network_nonce = a->nonce;
    state_.address = a->address;
    state_.keys = *keys;
    state_.offset = a->offset;
    state_.second_rate = a->second_rate;
    state_.delay = a->delay;
    if (a->channels) {
      take_channels(*a->channels);
    }
    begin_session(!settings_.adaptive                                 ? settings_.rate
                  : region_.is_fixed && tx_rate_ == region_.wide_rate ? 0U
                                                                      : tx_rate_);
    joining_ = false;
    fixed_channel_ = nullopt;
    phase_ = phase::idle;
    event e;
    e.kind = event_kind::joined;
    return e;
  }
  /** @brief Whether somebody may have recorded that answer before. */
  [[nodiscard]] bool is_old(std::uint32_t nonce) const noexcept {
    return state_.network_nonce &&
           (settings_.network_counts ? nonce <= *state_.network_nonce : nonce == *state_.network_nonce);
  }
  /** @brief The list at the end of the answer to a join: frequencies, or which of the 72. */
  void take_channels(const array<std::byte, 16> &list) noexcept {
    const auto kind = std::to_integer<unsigned>(list[15]);
    if (region_.is_fixed && kind == 1) {
      array<std::uint16_t, 5> mask{};
      for (std::size_t i = 0; i < mask.size(); ++i) {
        mask[i] = static_cast<std::uint16_t>(detail::get(list.as_span().subspan(2U * i, 2)));
      }
      mask[4] = static_cast<std::uint16_t>(mask[4] & 0xFFU);
      if (has_channel(mask, region_.slowest(state_.short_up))) {
        state_.mask = mask;
      }
    } else if (!region_.is_fixed && kind == 0) {
      for (std::size_t i = 0; i < 5; ++i) {
        const std::uint32_t f = frequency_in(list.as_span().subspan(3U * i, 3));
        if (region_.is_possible(f)) {
          state_.channels[given_channels() + i] = {f, 0, 0, static_cast<std::uint8_t>(region_.first_rates - 1U)};
        }
      }
      state_.mask = usual_mask();
    }
  }
  [[nodiscard]] static std::uint32_t frequency_in(span<const std::byte> three) noexcept {
    return static_cast<std::uint32_t>(detail::get(three)) * 100U;
  }

  // ---- Channels and rates

  /** @brief A rate that the network can send with. */
  [[nodiscard]] bool is_answer_rate(std::uint8_t rate) const noexcept {
    return rate < region::most_rates && region_.rates[rate].exists() && rate >= region_.answer_lowest;
  }
  [[nodiscard]] bool is_used(const array<std::uint16_t, 5> &mask, std::uint32_t c) const noexcept {
    return (unsigned{mask[c / 16U]} >> (c % 16U) & 1U) != 0;
  }
  [[nodiscard]] bool has_rate(std::uint32_t c, std::uint8_t rate) const noexcept {
    if (region_.is_fixed) {
      return (c >= 64) == (rate == region_.wide_rate);
    }
    return state_.channels[c].frequency != 0 && rate >= state_.channels[c].slowest &&
           rate <= state_.channels[c].fastest;
  }
  [[nodiscard]] std::uint32_t count_channels() const noexcept { return region_.is_fixed ? 72U : 16U; }
  /** @brief Whether something can be sent with @p rate on one of the channels in @p mask. */
  [[nodiscard]] bool has_channel(const array<std::uint16_t, 5> &mask, std::uint8_t rate) const noexcept {
    bool found = false;
    for (std::uint32_t c = 0; c < count_channels(); ++c) {
      found = found || (is_used(mask, c) && has_rate(c, rate));
    }
    return found && rate < region_.up_rates && region_.rates[rate].exists() && rate >= region_.slowest(state_.short_up);
  }
  [[nodiscard]] std::uint32_t up_frequency(std::uint32_t c) const noexcept {
    if (region_.is_fixed) {
      return c < 64 ? region_.narrow_first + c * 200'000U : region_.wide_first + (c - 64U) * 1'600'000U;
    }
    return state_.channels[c].frequency;
  }
  /** @brief Takes one of those that are free now, by chance, so that devices do not stay on one channel together. If
   * none is, `ready_` is when one will be. */
  [[nodiscard]] bool choose_channel(instant now) noexcept {
    const instant free_again = joining_ ? std::max(all_free_, join_free_) : all_free_;
    if (now < free_again) {
      ready_ = free_again;
      return false;
    }
    if (fixed_channel_) {
      tx_channel_ = *fixed_channel_;
      return true;
    }
    if (!has_any(true)) { // the network has changed the channels since it was made
      if (!has_any(false)) {
        tx_rate_ = static_cast<std::uint8_t>(region_.first_rates - 1U);
      }
    }
    const bool only_used = has_any(true);
    std::uint32_t free = 0;
    optional<instant> next{};
    for (std::uint32_t c = 0; c < count_channels(); ++c) {
      if (!has_rate(c, tx_rate_) || (only_used && !is_used(state_.mask, c))) {
        continue;
      }
      const std::size_t band = region_.band_of(up_frequency(c));
      const instant at = band < region::most_bands ? free_[band] : instant{};
      if (at <= now) {
        ++free; // each of them with the same chance
        tx_channel_ = random_below(free) == 0 ? c : tx_channel_;
      } else if (!next || at < *next) {
        next = at;
      }
    }
    ready_ = free != 0 ? ready_ : next.value_or(now);
    return free != 0;
  }
  [[nodiscard]] bool has_any(bool only_used) const noexcept {
    for (std::uint32_t c = 0; c < count_channels(); ++c) {
      if (has_rate(c, tx_rate_) && (!only_used || is_used(state_.mask, c))) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] std::int8_t power_on(std::uint32_t c) const noexcept {
    int most = state_.most_power;
    if (up_frequency(c) < region_.low_power_below) {
      most = std::min(most, int{region_.low_power});
    }
    if (region_.wide_power != 0 && c >= 64) {
      most = std::min(most, int{region_.wide_power});
    }
    if (region_.few_channels_power != 0 && c < 64 && narrow_channels(state_.mask) < 50) {
      most = std::min(most, int{region_.few_channels_power});
    }
    return static_cast<std::int8_t>(
        std::min(most - 2 * int{state_.power} - int{settings_.antenna_gain}, int{settings_.most_power}));
  }
  [[nodiscard]] static std::uint32_t narrow_channels(const array<std::uint16_t, 5> &mask) noexcept {
    std::uint32_t n = 0;
    for (std::uint32_t c = 0; c < 64; ++c) {
      n += unsigned{mask[c / 16U]} >> (c % 16U) & 1U;
    }
    return n;
  }

  // ---- What the radio has to do

  [[nodiscard]] action transmission(instant now) const noexcept {
    action a;
    a.kind = action_kind::transmit;
    a.at = now;
    a.radio = {up_frequency(tx_channel_), region_.rates[tx_rate_], power_on(tx_channel_), true,
               region_.free_below,        region_.listen_for};
    return a;
  }
  /** @brief What to do while there is nothing to do, maybe until @p until. */
  [[nodiscard]] action meanwhile(instant now, optional<instant> until) const noexcept {
    action a;
    a.at = now;
    a.until = until;
    if (settings_.always_listening && state_.joined) {
      a.kind = action_kind::listen;
      a.radio = {state_.second_frequency, region_.rates[state_.second_rate], 0, false, 0, 0};
    } else if (until) {
      a.kind = action_kind::wait;
      a.at = *until;
    }
    return a;
  }
  /** @brief One of the two times at which the network can answer. It listens so long that the preamble, 8 symbols, is
   * noticed even if both clocks are wrong: 6 of them have to be in the window. */
  [[nodiscard]] action window(bool first) const noexcept {
    action a;
    a.kind = action_kind::listen;
    std::uint8_t rate = state_.second_rate;
    a.radio.frequency = state_.second_frequency;
    if (first) {
      rate = region_.answer_rate(tx_rate_, state_.offset, state_.short_down);
      const channel &c = state_.channels[tx_channel_ % 16U];
      a.radio.frequency = region_.is_fixed ? region_.lowest + tx_channel_ % 8U * region_.step
                          : c.answers != 0 ? c.answers
                                           : c.frequency;
    }
    a.radio.rate = region_.rates[rate];
    const std::uint64_t symbol = a.radio.rate.symbol();
    const std::uint64_t wrong = std::min<std::uint64_t>(settings_.clock_error.as_micros(), 1'000'000);
    const std::uint64_t symbols = std::max<std::uint64_t>((4U * symbol + 2U * wrong + symbol - 1U) / symbol, 6U);
    a.symbols = static_cast<std::uint16_t>(symbols);
    const duration later = duration::from_micros(4U * symbol);
    const duration earlier = duration::from_micros(symbols * symbol / 2U);
    const std::uint64_t seconds = std::uint64_t{joining_ ? 5U : state_.delay} + (first ? 0U : 1U);
    a.at = (sent_ + duration::from_secs(seconds) + later).saturating_sub(earlier);
    return a;
  }
  [[nodiscard]] event missed(instant now) noexcept {
    in_window_ = false;
    event e;
    if (phase_ == phase::first) {
      phase_ = phase::second;
      return e;
    }
    if (joining_) {
      joining_ = false;
      ++attempts_;
      e.kind = event_kind::not_joined;
    } else if (left_ > 1) {
      again(now);
      return e;
    } else {
      e.kind = event_kind::finished;
      go_slower();
    }
    phase_ = phase::idle;
    return e;
  }
  void again(instant now) noexcept {
    --left_;
    phase_ = phase::pending;
    ready_ = now + duration::from_millis(std::uint64_t{1000} + random_below(2000)); // not together with others
  }
  /** @brief If nobody has answered for long: first more power, then a slower rate, then all channels again. */
  void go_slower() noexcept {
    if (!settings_.adaptive) {
      return;
    }
    silent_ += silent_ < 0xFFFF'FFFFU ? 1U : 0U;
    if (silent_ < ask_after + slower_after || (silent_ - ask_after) % slower_after != 0) {
      return;
    }
    if (state_.power != 0) {
      state_.power = 0;
      return;
    }
    for (std::uint8_t rate = state_.rate; rate-- > region_.slowest(state_.short_up);) {
      if (has_channel(state_.mask, rate)) {
        state_.rate = rate;
        return;
      }
    }
    state_.mask = usual_mask();
    state_.rate = region_.slowest(state_.short_up);
    state_.repeats = 1;
  }

  // ---- Messages

  /** @brief So many bytes of answers fit into a message at any rate. */
  [[nodiscard]] std::size_t most_answers() const noexcept {
    const bool limit = region_.has_time_limit;
    return std::min<std::size_t>(most_options, region_.room(region_.slowest(limit), limit));
  }
  [[nodiscard]] std::size_t answers_size() const noexcept { return std::size_t{sticky_used_} + options_used_; }
  /** @brief Whether a question of one byte fits after @p others. */
  [[nodiscard]] bool has_question(bool asks, std::size_t others) const noexcept {
    return asks && can_answer(others + 1U);
  }
  [[nodiscard]] std::size_t options_size() const noexcept {
    const std::size_t link = has_question(asks_link_, 0) ? 1U : 0U;
    return answers_size() + link + (has_question(asks_time_, link) ? 1U : 0U);
  }
  [[nodiscard]] result<void> build(optional<std::uint8_t> port, span<const std::byte> payload,
                                   bool confirmed) noexcept {
    if (!state_.joined) {
      return reloco::unexpected(error::not_connected);
    }
    if (phase_ != phase::idle) {
      return reloco::unexpected(error::busy);
    }
    if (payload.size() > room()) {
      return reloco::unexpected(error::message_too_large);
    }
    if (counter_ >= 0xFFFF'FFFFU - reserve) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    const std::uint32_t number = counter_;
    const std::size_t options = options_size();
    const array<std::byte, most_options> list = take_options();
    const span<std::byte> all = buffer_.as_span();
    all[0] = static_cast<std::byte>(
        static_cast<unsigned>(confirmed ? frame_type::confirmed_up : frame_type::unconfirmed_up) << 5U);
    detail::put(all.subspan(1, 4), state_.address);
    all[5] = static_cast<std::byte>((settings_.adaptive ? 0x80U : 0U) |
                                    (settings_.adaptive && silent_ >= ask_after ? 0x40U : 0U) |
                                    (must_acknowledge_ ? 0x20U : 0U) | static_cast<unsigned>(options));
    detail::put(all.subspan(6, 2), number);
    all.subspan(8, options).copy_from(list.as_span().first(options));
    std::size_t at = 8U + options;
    if (port) {
      all[at++] = static_cast<std::byte>(*port);
      const span<std::byte> to = all.subspan(at, payload.size());
      to.copy_from(payload);
      if (!encrypt<Blocks>(state_.keys.application, to, direction::up, state_.address, number)) {
        return reloco::unexpected(error::unsupported_operation);
      }
      at += payload.size();
    }
    RELOCO_ASSIGN_OR_RETURN(
        const auto proof, proof_of<Blocks>(state_.keys.network, all.first(at), direction::up, state_.address, number));
    all.subspan(at, 4).copy_from(proof);
    used_ = at + 4U;

    must_acknowledge_ = false;
    if (++counter_ > state_.up) {
      state_.up = number + reserve;
      must_store_ = true;
    }
    tx_rate_ = state_.rate;
    confirmed_ = confirmed;
    was_sent_ = false;
    left_ = confirmed ? std::max(settings_.tries, state_.repeats) : state_.repeats;
    phase_ = phase::pending;
    return {};
  }
  /** @brief Answers and questions for the next message: the first `options_size()` bytes. */
  [[nodiscard]] array<std::byte, most_options> take_options() noexcept {
    array<std::byte, most_options> out = sticky_;
    std::size_t n = sticky_used_;
    for (std::size_t i = 0; i < options_used_; ++i) {
      out[n++] = options_[i];
    }
    const bool link = has_question(asks_link_, 0);
    const bool time = has_question(asks_time_, link ? 1U : 0U);
    if (link) {
      out[n++] = std::byte{0x02};
      asks_link_ = false;
    }
    if (time) {
      out[n] = std::byte{0x0D};
      asks_time_ = false;
    }
    options_used_ = 0;
    return out;
  }

  /** @brief Takes a message apart if it is a new one from the network. */
  [[nodiscard]] bool accept(span<std::byte> bytes RELOCO_LIFETIME_CAPTURE_BY(e), int snr, event &e) noexcept {
    const auto f = lorawan::frame::parse(bytes);
    if (!f || (f->type != frame_type::unconfirmed_down && f->type != frame_type::confirmed_down) ||
        f->address != state_.address || (f->port == std::uint8_t{0} && !f->options.empty())) {
      return false;
    }
    std::uint64_t number = (state_.down & 0xFFFF'0000U) | f->counter; // the upper half is not in the message
    number += number < state_.down ? 0x1'0000U : 0U;
    if (number >= 0xFFFF'FFFFU) {
      return false;
    }
    const auto counter = static_cast<std::uint32_t>(number);
    if (!is_authentic<Blocks>(state_.keys.network, bytes, direction::down, state_.address, counter)) {
      return false;
    }
    const bool is_command = f->port == std::uint8_t{0};
    if (f->port && !encrypt<Blocks>(is_command ? state_.keys.network : state_.keys.application, f->payload,
                                    direction::down, state_.address, counter)) {
      return false;
    }
    state_.down = counter + 1U;
    sticky_used_ = 0; // the network knows now
    must_acknowledge_ = f->type == frame_type::confirmed_down;
    e.acknowledged = f->acknowledges;
    e.more = f->more;
    obey(is_command ? f->payload : f->options, snr, e);
    e.wants_answer = must_acknowledge_ || answers_size() != 0;
    if (f->port && !is_command) {
      e.port = f->port;
      e.payload = f->payload;
    }
    return true;
  }

  // ---- What the network wants

  /** @brief Room for an answer of @p n bytes. One that is @p sticky is sent until the network has sent something. */
  [[nodiscard]] bool can_answer(std::size_t n) const noexcept {
    return n <= most_answers() - std::min(most_answers(), answers_size());
  }
  void answer(std::uint8_t command, optional<unsigned> with = nullopt) noexcept {
    options_[options_used_++] = static_cast<std::byte>(command);
    if (with) {
      options_[options_used_++] = static_cast<std::byte>(*with);
    }
  }
  void answer_again(std::uint8_t command, optional<unsigned> with = nullopt) noexcept {
    sticky_[sticky_used_++] = static_cast<std::byte>(command);
    if (with) {
      sticky_[sticky_used_++] = static_cast<std::byte>(*with);
    }
  }
  /** @brief Does what @p commands say, until one that it does not know, or whose answer has no room: the network sees
   * that there is none, and says it again. */
  void obey(span<const std::byte> commands, int snr, event &e) noexcept {
    while (!commands.empty()) {
      const auto command = std::to_integer<std::uint8_t>(commands[0]);
      const optional<std::size_t> size = size_of(command);
      if (!size || *size > commands.size() - 1U) {
        return;
      }
      const span<const std::byte> with = commands.subspan(1, *size);
      const auto b = [with](std::size_t i) noexcept { return std::to_integer<unsigned>(with[i]); };
      std::size_t done = 1U + *size;
      if (!can_answer(3)) {
        return;
      }
      switch (command) {
      case 0x02:
        e.link = link_quality{static_cast<std::uint8_t>(b(0)), static_cast<std::uint8_t>(b(1))};
        break;
      case 0x03: {
        std::size_t count = 1; // all that follow each other are one change
        while (commands.size() >= (count + 1U) * 5U && commands[count * 5U] == std::byte{0x03}) {
          ++count;
        }
        if (!can_answer(2U * count)) {
          return;
        }
        done = count * 5U;
        const unsigned good = adapt(commands.first(done));
        for (std::size_t i = 0; i < count; ++i) {
          answer(command, good);
        }
        break;
      }
      case 0x04:
        state_.duty = static_cast<std::uint8_t>(b(0) & 15U);
        answer(command);
        break;
      case 0x05: {
        const unsigned good = change_windows(b(0), frequency_in(with.subspan(1, 3)));
        answer_again(command, good);
      } break;
      case 0x06:
        answer(command, unsigned{battery_});
        options_[options_used_++] = static_cast<std::byte>(static_cast<unsigned>(std::clamp(snr, -32, 31)) & 0x3FU);
        break;
      case 0x07:
        if (!region_.is_fixed) {
          const unsigned good = change_channel(b(0), frequency_in(with.subspan(1, 3)), b(4));
          answer(command, good);
        }
        break;
      case 0x08:
        state_.delay = static_cast<std::uint8_t>(std::max(b(0) & 15U, 1U));
        answer_again(command);
        break;
      case 0x09:
        if (region_.has_time_limit) {
          change_limits(b(0));
          answer(command);
        }
        break;
      case 0x0A:
        if (!region_.is_fixed) {
          const unsigned good = change_answers(b(0), frequency_in(with.subspan(1, 3)));
          answer_again(command, good);
        }
        break;
      default:
        e.time = network_time{static_cast<std::uint32_t>(detail::get(with.first(4))), static_cast<std::uint8_t>(b(4)),
                              sent_};
        break;
      }
      commands = commands.subspan(done);
    }
  }
  [[nodiscard]] static optional<std::size_t> size_of(std::uint8_t command) noexcept {
    switch (command) {
    case 0x06:
      return std::size_t{0};
    case 0x04:
    case 0x08:
    case 0x09:
      return std::size_t{1};
    case 0x02:
      return std::size_t{2};
    case 0x03:
    case 0x05:
    case 0x0A:
      return std::size_t{4};
    case 0x07:
    case 0x0D:
      return std::size_t{5};
    default:
      return nullopt;
    }
  }

  /** @brief Another rate, power and channels: all of it or nothing. The bits say what was possible. */
  [[nodiscard]] unsigned adapt(span<const std::byte> commands) noexcept {
    array<std::uint16_t, 5> mask = state_.mask;
    bool is_good = true;
    unsigned rate_and_power = 0;
    unsigned repeats = 0;
    for (; !commands.empty(); commands = commands.subspan(5)) {
      rate_and_power = std::to_integer<unsigned>(commands[1]);
      const auto bits = static_cast<std::uint16_t>(detail::get(commands.subspan(2, 2)));
      const auto last = std::to_integer<unsigned>(commands[4]);
      is_good = change_mask(mask, last >> 4U & 7U, bits) && is_good;
      repeats = last & 15U;
    }
    unsigned rate = rate_and_power >> 4U;
    unsigned power = rate_and_power & 15U;
    if (rate == 15 || !settings_.adaptive) { // as it is
      rate = state_.rate;
    }
    if (power == 15 || !settings_.adaptive) {
      power = state_.power;
    }
    if (region_.few_channels_power != 0 && rate < region_.wide_rate && narrow_channels(mask) < 2) {
      is_good = false; // the rules of the FCC
    }
    is_good = is_good && mask != array<std::uint16_t, 5>{};
    const bool rate_good = has_channel(mask, static_cast<std::uint8_t>(rate));
    const bool power_good = power <= region_.power_steps;
    if (is_good && rate_good && power_good) {
      state_.mask = mask;
      state_.rate = static_cast<std::uint8_t>(rate);
      state_.power = static_cast<std::uint8_t>(power);
      if (settings_.adaptive) {
        state_.repeats = static_cast<std::uint8_t>(std::max(repeats, 1U));
      }
    }
    return (is_good ? 1U : 0U) | (rate_good ? 2U : 0U) | (power_good ? 4U : 0U);
  }
  /** @brief False if it is about channels that there are not. */
  [[nodiscard]] bool change_mask(array<std::uint16_t, 5> &mask, unsigned how, std::uint16_t bits) const noexcept {
    if (!region_.is_fixed) {
      const array<std::uint16_t, 5> usual = usual_mask();
      const unsigned all = usual[0];
      mask[0] = static_cast<std::uint16_t>(how == 6 ? all : bits);
      return (how == 0 || how == 6) && (mask[0] & ~all) == 0;
    }
    if (how < 4) {
      mask[how] = bits;
    } else if (how == 4) {
      mask[4] = static_cast<std::uint16_t>(bits & 0xFFU);
    } else if (how == 5) {
      for (std::uint32_t group = 0; group < 8; ++group) {
        set_group(mask, group, (unsigned{bits} >> group & 1U) != 0);
      }
    } else {
      const std::uint16_t narrow = how == 6 ? 0xFFFF : 0;
      mask = {narrow, narrow, narrow, narrow, static_cast<std::uint16_t>(bits & 0xFFU)};
    }
    return true;
  }
  [[nodiscard]] unsigned change_windows(unsigned rates, std::uint32_t frequency) noexcept {
    const auto offset = static_cast<std::uint8_t>(rates >> 4U & 7U);
    const auto rate = static_cast<std::uint8_t>(rates & 15U);
    const bool frequency_good = region_.is_possible(frequency);
    const bool rate_good = is_answer_rate(rate);
    const bool offset_good = offset <= region_.most_offset;
    if (frequency_good && rate_good && offset_good) {
      state_.second_frequency = frequency;
      state_.second_rate = rate;
      state_.offset = offset;
    }
    return (frequency_good ? 1U : 0U) | (rate_good ? 2U : 0U) | (offset_good ? 4U : 0U);
  }
  [[nodiscard]] unsigned change_channel(unsigned at, std::uint32_t frequency, unsigned rates) noexcept {
    const unsigned slowest = rates & 15U;
    const unsigned fastest = rates >> 4U;
    const bool place_good = at >= given_channels() && at < state_.channels.size();
    const bool frequency_good = place_good && (frequency == 0 || region_.is_possible(frequency));
    const bool rates_good = place_good && slowest <= fastest && fastest < region_.up_rates &&
                            region_.rates[slowest].exists() && region_.rates[fastest].exists();
    if (frequency_good && (rates_good || frequency == 0)) {
      const unsigned bit = 1U << at;
      if (frequency == 0) {
        state_.channels[at] = {};
        state_.mask[0] = static_cast<std::uint16_t>(state_.mask[0] & ~bit);
      } else {
        state_.channels[at] = {frequency, 0, static_cast<std::uint8_t>(slowest), static_cast<std::uint8_t>(fastest)};
        state_.mask[0] = static_cast<std::uint16_t>(state_.mask[0] | bit);
      }
      keep_possible();
    }
    return (frequency_good ? 1U : 0U) | (rates_good ? 2U : 0U);
  }
  [[nodiscard]] unsigned change_answers(unsigned at, std::uint32_t frequency) noexcept {
    const bool is_there = at < state_.channels.size() && state_.channels[at].frequency != 0;
    const bool frequency_good = region_.is_possible(frequency);
    if (is_there && frequency_good) {
      state_.channels[at].answers = frequency;
    }
    return (frequency_good ? 1U : 0U) | (is_there ? 2U : 0U);
  }
  void change_limits(unsigned how) noexcept {
    constexpr array<std::int8_t, 16> powers{8, 10, 12, 13, 14, 16, 18, 20, 21, 24, 26, 27, 29, 30, 33, 36};
    state_.most_power = powers[how & 15U];
    state_.short_up = (how & 0x10U) != 0;
    state_.short_down = (how & 0x20U) != 0;
    keep_possible();
  }
  /** @brief After a change, that there is a channel for the rate. */
  void keep_possible() noexcept {
    if (has_channel(state_.mask, state_.rate)) {
      return;
    }
    const std::uint8_t slowest = region_.slowest(state_.short_up);
    if (!has_channel(state_.mask, slowest)) {
      state_.mask = usual_mask();
    }
    state_.rate = slowest;
  }

  const region &region_;
  identity me_;
  const settings settings_;
  xoshiro256ss random_; // for channels and pauses; nothing here is a secret
  lorawan::state state_{};
  array<std::byte, 255> buffer_{};
  array<std::byte, most_options> options_{}; // answers for the next message
  array<std::byte, most_options> sticky_{};  // and those for each until the network says something
  array<instant, region::most_bands> free_{};
  instant all_free_{};
  instant join_free_{};
  instant ready_{};
  instant sent_{};
  instant first_attempt_{};
  optional<std::uint32_t> fixed_channel_{};
  std::size_t used_{0};
  std::uint32_t counter_{0};
  std::uint32_t silent_{0}; // so many messages without an answer
  std::uint32_t attempts_{0};
  std::uint32_t tx_channel_{0};
  std::uint8_t tx_rate_{0};
  std::uint8_t left_{0};
  std::uint8_t options_used_{0};
  std::uint8_t sticky_used_{0};
  std::uint8_t battery_{255}; // unknown
  phase phase_{phase::idle};
  bool joining_{false};
  bool confirmed_{false};
  bool was_sent_{false};
  bool in_window_{false}; // the last thing that poll said was to listen in one of the two
  bool must_store_{false};
  bool must_acknowledge_{false};
  bool asks_link_{false};
  bool asks_time_{false};
};

} // namespace reloco::lorawan
