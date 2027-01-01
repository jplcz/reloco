// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

/** @file quic.hpp
 * @brief QUIC version 1 (RFC 9000 to 9002), for clients and servers: streams that do not wait for one another, over
 * datagrams. Without I/O or allocation.
 *
 * @code
 * quic::storage<8> memory;                                       // 8 streams at once, some 300 KiB
 * quic::connection c(quic::side::client, tls, memory.rooms(), quic::settings{}, seed);
 * auto ok = c.start(now());
 * for (;;) {
 *   while (std::size_t n = c.poll(out, now())) send(out.first(n));       // to the other side, one datagram each
 *   ... wait for a datagram, until c.wake_at() ...
 *   ok = c.handle(datagram, now());                                      // changes it
 *   for (auto e = c.next(); e.kind != quic::event_kind::none; e = c.next()) switch (e.kind) {
 *   case quic::event_kind::ready: stream = c.open(quic::direction::both); n = c.write(*stream, text, true); break;
 *   case quic::event_kind::readable: r = c.read(e.stream); ... r.data, r.end ...; c.consume(e.stream, used); break;
 *   case quic::event_kind::closed: return e.code;
 *   ...
 *   }
 * }
 * @endcode
 *
 * - The handshake is made by a TLS library, through an object like `io::openssl_quic` (`io/quic_openssl.hpp`): `tls`.
 *   It also has the certificates, and the names of protocols (ALPN). Packets are sealed by the library of a
 *   `RELOCO_CRYPTO_*` macro (`digest.hpp`), with AES-128-GCM.
 * - `seed` is 32 random bytes (`posix/entropy.hpp`), new ones for each connection.
 * - A server makes a connection for the first datagram whose `packet_head` is `initial` and which has at least 1200
 *   bytes, and gives it that. Later ones belong to the connection whose `id` is the `to` of their heads.
 * - `write` takes what there is room for; if that is not all, an event `writable` comes later. What was written is kept
 *   until it has arrived.
 * - Nothing of a stream is read further than its memory reaches: whoever does not `consume` stops the other side.
 * - Call `handle` with whatever comes: what nobody with the keys has sent is ignored.
 *
 * Not here: 0-RTT, asking for a retry (answering one is), and moving to another address on purpose.
 */

#include "array.hpp"
#include "constant_time.hpp"
#include "detail/assert.hpp"
#include "detail/quic_buffers.hpp"
#include "digest.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "quic_packet.hpp"
#include "saturating.hpp"
#include "secure_wipe.hpp"
#include "span.hpp"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco::quic {

enum class side : std::uint8_t { client, server };
enum class direction : std::uint8_t { both, send_only };
/** @brief Which keys something is sent with. */
enum class level : std::uint8_t { initial, handshake, application };

using stream_id = std::uint64_t;
[[nodiscard]] constexpr side opener_of(stream_id id) noexcept { return (id & 1U) == 0 ? side::client : side::server; }
[[nodiscard]] constexpr bool is_both_ways(stream_id id) noexcept { return (id & 2U) == 0; }

/** @brief Why a connection ends, if QUIC is the reason (RFC 9000, 20.1). 0x100 and a TLS alert are the others. */
enum class reason : std::uint64_t {
  none = 0,
  internal = 1,
  refused = 2,
  flow_control = 3,
  stream_limit = 4,
  stream_state = 5,
  final_size = 6,
  frame_encoding = 7,
  transport_parameters = 8,
  connection_id_limit = 9,
  protocol_violation = 0xA,
  crypto_buffer = 0xD,
  key_update = 0xE,
  aead_limit = 0xF,
};

struct settings {
  duration idle{duration::from_secs(30)}; ///< Silence for so long ends it.
  std::uint16_t their_streams{4};         ///< So many both ways may the other side have open.
  std::uint16_t their_one_way{3};         ///< And in one direction. With `their_streams` no more than there are.
};

enum class event_kind : std::uint8_t {
  none,
  ready,    ///< The handshake is done.
  readable, ///< `read` has something new on this stream, or its end.
  writable, ///< `write` has room again.
  reset,    ///< The other side gives up sending on this stream, for `code`.
  stopped,  ///< It does not want what is sent on this stream, which was given up.
  closed,   ///< The end, for `code`; the last event.
};
struct event {
  event_kind kind{event_kind::none};
  stream_id stream{0};
  std::uint64_t code{0};
  bool by_application{false}; ///< `code` is one of the protocol above, not of QUIC.
  bool by_them{false};
};

struct RELOCO_POINTER received_part {
  span<const std::byte> data{};
  bool end{false}; ///< Nothing comes after `data`.
};

template <typename Tls, typename Block = reloco::detail::block_engine> class connection;

/** @brief What a TLS library reads and writes for a connection; for whoever writes such an object. */
class handshake_link {
public:
  handshake_link(const handshake_link &) = delete;
  handshake_link &operator=(const handshake_link &) = delete;
  ~handshake_link() = default;

  [[nodiscard]] quic::side side() const noexcept { return side_; }
  /** @brief The extension `quic_transport_parameters` that this side sends. */
  [[nodiscard]] span<const std::byte> own_parameters() const noexcept RELOCO_LIFETIMEBOUND {
    return own_.as_span().first(own_size_);
  }
  /** @brief That of the other side. */
  void peer_parameters(span<const std::byte> b) noexcept {
    too_large_ = too_large_ || b.size() > theirs_.size();
    theirs_size_ = too_large_ ? 0 : b.size();
    theirs_.as_span().first(theirs_size_).copy_from(b.first(theirs_size_));
    theirs_came_ = true;
  }
  /** @brief Handshake messages to send with the newest keys of this side: how many bytes were taken. */
  [[nodiscard]] std::size_t send(span<const std::byte> b) noexcept {
    return out_[static_cast<std::size_t>(write_level_)].write(b, false);
  }
  /** @brief Those that came with the newest keys of the other side; then `release` them. */
  [[nodiscard]] span<const std::byte> received() const noexcept RELOCO_LIFETIMEBOUND {
    return in_[static_cast<std::size_t>(read_level_)].ready();
  }
  void release(std::size_t n) noexcept { in_[static_cast<std::size_t>(read_level_)].consume(n); }
  /** @brief A traffic secret, for what this side sends if @p ours. */
  void secret(level at, bool ours, const sha256_digest &s) noexcept {
    (ours ? write_level_ : read_level_) = at;
    (ours ? own_secret_ : their_secret_)[static_cast<std::size_t>(at)] = s;
  }
  /** @brief The handshake failed for this TLS alert. */
  void alert(std::uint8_t code) noexcept { alert_ = code; }

private:
  template <typename Tls, typename Block> friend class connection;
  explicit handshake_link(quic::side s, span<std::byte> room RELOCO_LIFETIMEBOUND) noexcept : side_(s) {
    // The certificates of a server are the longest: they come and go at the second level.
    const std::size_t part = room.size() / 16U;
    std::size_t at = 0;
    for (std::size_t i = 0; i < 3; ++i) {
      const std::size_t n = part * (i == 0 ? 2U : i == 1 ? 5U : 1U);
      in_[i] = detail::receive_half(room.subspan(at).first(n));
      out_[i] = detail::send_half(room.subspan(at).subspan(n).first(n));
      at += 2U * n;
    }
  }

  quic::side side_;
  level write_level_{level::initial};
  level read_level_{level::initial};
  bool too_large_{false};
  bool theirs_came_{false};
  optional<std::uint8_t> alert_{};
  std::size_t own_size_{0};
  std::size_t theirs_size_{0};
  array<std::byte, 160> own_{};
  array<std::byte, 512> theirs_{};
  array<detail::receive_half, 3> in_{};
  array<detail::send_half, 3> out_{};
  array<optional<sha256_digest>, 3> own_secret_{};
  array<optional<sha256_digest>, 3> their_secret_{};
};

namespace detail {

struct RELOCO_POINTER stream {
  stream_id id{0};
  bool used{false};
  bool sends{false};
  bool receives{false};
  bool came{false};          // something new to read, not told yet
  std::size_t wants_room{0}; // `write` did not take all: tell when there is so much; 0: nobody waits
  bool end_read{false};      // the program knows that there is no more
  bool window_due{false};
  bool reset_told{false};
  bool reset_arrived{false};
  bool reset_due{false};
  bool stop_due{false};
  bool stop_untold{false};
  optional<std::uint64_t> reset_out{}; // given up, for this
  optional<std::uint64_t> stop_out{};
  optional<std::uint64_t> reset_in{};
  optional<std::uint64_t> final_size{};
  std::uint8_t urgency{4};
  bool shares{true}; // with others that are as urgent
  std::uint64_t stop_code{0};
  std::uint64_t send_limit{0};
  std::uint64_t told_limit{0};
  send_half out{};
  receive_half in{};
};

enum class part : std::uint8_t { handshake, stream, window, reset, stop };
struct chunk {
  part what{part::handshake};
  std::uint8_t slot{0};
  bool end{false};
  stream_id id{0};
  range bytes{};
};
enum control : unsigned {
  max_data = 1,
  max_streams = 2,
  max_one_way = 4,
  handshake_done = 8,
  retired_id = 16,
};
/** @brief What has to be known of a packet until it is acknowledged or lost. */
struct sent_packet {
  bool used{false};
  std::uint8_t space{0};
  std::uint8_t chunk_count{0};
  std::uint8_t retired{0};
  unsigned controls{0};
  std::size_t size{0};
  std::uint64_t number{0};
  std::uint64_t time{0};
  array<chunk, 4> chunks{};
};

/** @brief One of the three sequences of packets, each with its keys. */
template <typename Block> struct packet_space {
  bool dropped{false};
  bool ack_due{false}; // at `ack_at`
  std::uint64_t ack_at{0};
  std::uint64_t next{0};
  std::uint64_t largest_time{0}; // when the largest one came
  std::uint64_t last_eliciting{0};
  std::uint64_t floor{0}; // below, nobody knows any more what came
  std::uint64_t loss_at{0};
  unsigned eliciting{0}; // since the last acknowledgement
  unsigned probes{0};
  optional<std::uint64_t> largest_acked{};
  range_set<24> came{};
  optional<basic_packet_keys<Block>> seals{};
  optional<basic_packet_keys<Block>> opens{};

  [[nodiscard]] std::uint64_t expected() const noexcept { return came.empty() ? floor : came[came.size() - 1U].end; }
};

} // namespace detail

/** @brief The memory of a connection. */
struct RELOCO_POINTER rooms {
  span<std::byte> handshake{};         ///< 16 KiB do for certificates of up to 5 KiB; more for longer ones.
  span<std::byte> data{};              ///< Shared by the streams, half for each direction.
  span<detail::stream> streams{};      ///< As many as may be open at once, 250 at most.
  span<detail::sent_packet> packets{}; ///< As many as may be on their way: at least 16.
};

/** @brief @p Streams streams at once, each with @p Window bytes for each direction. */
template <std::size_t Streams, std::size_t Window = 16 * 1024, std::size_t Packets = 128> class storage {
public:
  [[nodiscard]] quic::rooms rooms() noexcept RELOCO_LIFETIMEBOUND {
    return {handshake_.as_span(), data_.as_span(), streams_.as_span(), packets_.as_span()};
  }

private:
  array<std::byte, 16 * 1024> handshake_{};
  array<std::byte, 2 * Streams * Window> data_{};
  array<detail::stream, Streams> streams_{};
  array<detail::sent_packet, Packets> packets_{};
};

/** @brief One connection; see the top of the file. @p Tls has
 * `result<void> begin(handshake_link &)`, once, with this side's parameters, and
 * `result<bool> advance(handshake_link &)`, which goes on with what came: true when the handshake is done. The link
 * stays where it is. */
template <typename Tls, typename Block> class RELOCO_POINTER connection {
  using packet_keys = basic_packet_keys<Block>;
  using packet_space = detail::packet_space<Block>;

public:
  static constexpr std::size_t id_size = 8;
  static constexpr std::size_t datagram_size = 1200; ///< Goes through everywhere.
  /** @brief With less room than this no further packet is begun. */
  static constexpr std::size_t least_packet = 100;

  connection(quic::side s, Tls tls RELOCO_LIFETIMEBOUND, quic::rooms memory RELOCO_LIFETIMEBOUND, const settings &set,
             const array<std::byte, 32> &seed) noexcept
      : tls_(std::move(tls)), link_(s, memory.handshake), rooms_(memory), settings_(set),
        own_id_(seed.as_span().first(id_size)), their_id_(seed.as_span().subspan(id_size).first(id_size)) {
    const std::size_t part = rooms_.streams.empty() ? 0U : rooms_.data.size() / (2U * rooms_.streams.size());
    window_ = part;
    data_told_ = part * rooms_.streams.size();
    for (detail::stream &one : rooms_.streams) {
      one = detail::stream();
    }
    for (detail::sent_packet &p : rooms_.packets) {
      p = detail::sent_packet();
    }
  }
  connection(const connection &) = delete;
  connection &operator=(const connection &) = delete;
  ~connection() {
    secure_wipe(own_secret_);
    secure_wipe(their_secret_);
  }

  /** @brief A client begins, once. A server does with the first datagram it is given. */
  [[nodiscard]] result<void> start(instant now) noexcept {
    if (link_.side_ != side::client || begun_) {
      return reloco::unexpected(error::invalid_state);
    }
    original_ = their_id_;
    return begin(micros(now));
  }

  /** @brief A datagram that came, which is changed. An error is for a server's first one only: it begins nothing, as
   * nothing in it is from a client, and another one may. */
  [[nodiscard]] result<void> handle(span<std::byte> datagram, instant now) noexcept {
    const std::uint64_t t = micros(now);
    if (state_ == state::closed) {
      return {};
    }
    const bool is_first = !begun_;
    if (is_first) {
      const auto head = packet_head::parse(datagram, id_size);
      if (!head || head->kind != packet_kind::initial || head->version != version_1 ||
          datagram.size() < datagram_size || head->to.size() < 8) {
        return reloco::unexpected(error::bad_message);
      }
      original_ = head->to;
      their_id_ = head->from;
      RELOCO_RETURN_IF_ERROR(begin(t));
    }
    bytes_in_ += datagram.size();
    bool any = false;
    while (!datagram.empty() && state_ != state::closed) {
      const auto head = packet_head::parse(datagram, id_size);
      if (!head) {
        break;
      }
      const std::size_t size = head->size;
      any = take_packet(*head, datagram.first(size), t) || any;
      datagram = datagram.subspan(size);
    }
    if (is_first && !heard_ && state_ == state::open) {
      // Damaged or made up. What it says must not keep the real client out.
      begun_ = false;
      bytes_in_ = 0;
      spaces_[0].opens.reset();
      spaces_[0].seals.reset();
      return reloco::unexpected(error::bad_message);
    }
    if (state_ == state::closing && any) {
      close_due_ = true;
    }
    if (any && state_ == state::open) {
      advance(t);
    }
    return {};
  }

  /** @brief The next datagram to send, in @p out of at least 1200 bytes; 0 if there is none now. */
  [[nodiscard]] std::size_t poll(span<std::byte> out, instant now) noexcept {
    const std::uint64_t t = micros(now);
    if (!begun_ || state_ == state::closed || out.size() < datagram_size) {
      return 0;
    }
    check_timers(t);
    // Until the client has shown that it is where it says, only three times what came.
    const bool limited = link_.side_ == side::server && !validated_;
    if (limited && bytes_out_ + datagram_size > 3U * bytes_in_) {
      return 0;
    }
    if (state_ != state::open) {
      const std::size_t n = state_ == state::closing && close_due_ ? send_close(out, t) : 0U;
      bytes_out_ += n;
      return n;
    }

    const span<std::byte> room = out.first(datagram_size);
    std::size_t at = 0;
    bool full = false; // a datagram with an initial packet that is to be acknowledged has all 1200 bytes
    for (std::size_t s = 0; s < 3; ++s) {
      if (datagram_size - at < least_packet) {
        break;
      }
      const bool another = s == 0 && follows(t);
      const std::size_t before = in_flight_;
      const std::size_t n = build(s, room.subspan(at), s == 0 ? !another : full, t);
      full = full || (s == 0 && n != 0 && (link_.side_ == side::client || in_flight_ != before));
      at += n;
    }
    bytes_out_ += at;
    if (link_.side_ == side::client && at != 0 && spaces_[1].next != 0) {
      drop(0); // the first handshake packet is on its way
    }
    return at;
  }

  /** @brief When to call `poll` again if nothing comes; nothing if never. */
  [[nodiscard]] optional<instant> wake_at() const noexcept {
    if (!begun_ || state_ == state::closed) {
      return nullopt;
    }
    std::uint64_t t = ends_at_;
    if (state_ == state::open) {
      const optional<std::uint64_t> a = loss_or_probe();
      t = a && *a < t ? *a : t;
      for (const packet_space &s : spaces_) {
        t = s.ack_due && s.ack_at < t ? s.ack_at : t;
      }
    }
    return instant() + duration::from_micros(t);
  }

  /** @brief What has happened. */
  [[nodiscard]] event next() noexcept {
    event e;
    if (close_told_) {
      return e;
    }
    if (ready_untold_) {
      ready_untold_ = false;
      e.kind = event_kind::ready;
      return e;
    }
    for (std::size_t slot = 0; slot < rooms_.streams.size(); ++slot) {
      detail::stream &s = rooms_.streams[slot];
      if (!s.used) {
        continue;
      }
      e.stream = s.id;
      if (s.reset_in && !s.reset_told) {
        s.reset_told = true;
        e.kind = event_kind::reset;
        e.code = *s.reset_in;
        free_if_done(slot);
        return e;
      }
      if (s.came) {
        s.came = false;
        e.kind = event_kind::readable;
        return e;
      }
      if (s.stop_untold) {
        s.stop_untold = false;
        e.kind = event_kind::stopped;
        e.code = s.stop_code;
        free_if_done(slot);
        return e;
      }
      if (s.wants_room != 0 && s.out.free() >= s.wants_room && !s.reset_out) {
        s.wants_room = 0;
        e.kind = event_kind::writable;
        return e;
      }
    }
    e = event();
    if (state_ != state::open && !close_told_) {
      close_told_ = true;
      e = why_;
    }
    return e;
  }

  /** @brief A new stream. `busy` if the other side does not allow one more now, or there is no room for one;
   * `not_connected` before `ready` and after `closed`. */
  [[nodiscard]] result<stream_id> open(direction d) noexcept {
    if (state_ != state::open || !parameters_known_ || !done_) {
      return reloco::unexpected(error::not_connected);
    }
    const std::size_t kind = d == direction::both ? 0 : 1;
    if (!may_open(d)) {
      return reloco::unexpected(error::busy);
    }
    const stream_id id = own_opened_[kind] << 2U | (kind << 1U) | (link_.side_ == side::client ? 0U : 1U);
    const auto s = make(id);
    if (!s) {
      return reloco::unexpected(error::busy);
    }
    ++own_opened_[kind];
    return id;
  }
  /** @brief Sends @p data: how much of it was taken. If it was all, and @p end, that was the last. `broken_pipe` if the
   * stream was given up. */
  [[nodiscard]] result<std::size_t> write(stream_id id, span<const std::byte> data, bool end) noexcept {
    const auto s = find(id);
    if (!s || state_ != state::open) {
      return reloco::unexpected(error::not_found);
    }
    if (!rooms_.streams[*s].sends || rooms_.streams[*s].out.ended()) {
      return reloco::unexpected(error::invalid_state);
    }
    if (rooms_.streams[*s].reset_out) {
      return reloco::unexpected(error::broken_pipe);
    }
    const std::size_t n = rooms_.streams[*s].out.write(data, end);
    rooms_.streams[*s].wants_room = n < data.size() ? 1U : 0U;
    return n;
  }
  /** @brief How much `write` takes now; 0 if the stream does not send. If that is less than @p wanted, an event
   * `writable` comes once there is so much, or as much as there can be. */
  [[nodiscard]] std::size_t room(stream_id id, std::size_t wanted = 0) noexcept {
    const auto s = find(id);
    if (!s || !rooms_.streams[*s].sends || rooms_.streams[*s].reset_out || state_ != state::open) {
      return 0;
    }
    const std::size_t free = rooms_.streams[*s].out.free();
    const std::size_t need = wanted < window_ ? wanted : window_;
    if (free < need) {
      rooms_.streams[*s].wants_room = need;
    }
    return free;
  }
  /** @brief What came and was not consumed yet. */
  [[nodiscard]] received_part read(stream_id id) noexcept RELOCO_LIFETIMEBOUND {
    received_part r;
    const auto s = find(id);
    if (s && rooms_.streams[*s].receives && !rooms_.streams[*s].reset_in && !rooms_.streams[*s].stop_out) {
      r.data = rooms_.streams[*s].in.ready();
      r.end = rooms_.streams[*s].final_size &&
              rooms_.streams[*s].in.base() + r.data.size() == *rooms_.streams[*s].final_size;
      rooms_.streams[*s].end_read = rooms_.streams[*s].end_read || r.end;
      if (r.end && r.data.empty()) {
        free_if_done(*s);
      }
    }
    return r;
  }
  /** @brief Done with the first @p n bytes of what `read` gave. After the last ones nothing is left of a stream. */
  void consume(stream_id id, std::size_t n) noexcept {
    const auto s = find(id);
    if (!s || !rooms_.streams[*s].receives) {
      return;
    }
    const std::uint64_t before = rooms_.streams[*s].in.base();
    rooms_.streams[*s].in.consume(n);
    data_consumed_ += rooms_.streams[*s].in.base() - before;
    // Tell the other side when half of the memory is free again.
    rooms_.streams[*s].window_due = rooms_.streams[*s].window_due ||
                                    (!rooms_.streams[*s].final_size &&
                                     rooms_.streams[*s].in.limit() - rooms_.streams[*s].told_limit >= window_ / 2U);
    if (rooms_.streams[*s].in.base() != before && !rooms_.streams[*s].in.ready().empty()) {
      rooms_.streams[*s].came = true;
    }
    max_data_due();
    free_if_done(*s);
  }
  /** @brief Gives up sending on a stream, for a reason of the protocol above. */
  void reset(stream_id id, std::uint64_t code) noexcept {
    const auto s = find(id);
    if (s && rooms_.streams[*s].sends && !rooms_.streams[*s].reset_out && !rooms_.streams[*s].out.done()) {
      rooms_.streams[*s].reset_out = code;
      rooms_.streams[*s].reset_due = true;
    }
  }
  /** @brief Asks the other side to give up sending. `read` gives nothing any more: what still comes is ignored. */
  void stop(stream_id id, std::uint64_t code) noexcept {
    const auto s = find(id);
    if (s && rooms_.streams[*s].receives && !rooms_.streams[*s].reset_in && !rooms_.streams[*s].stop_out) {
      rooms_.streams[*s].stop_out = code;
      rooms_.streams[*s].stop_due = !rooms_.streams[*s].end_read; // or it has sent all
      discard(*s);
    }
  }
  /** @brief Ends the connection, for a reason of the protocol above. Go on with `poll` until `finished`. */
  void close(std::uint64_t code, instant now) noexcept { fail(code, true, micros(now)); }

  /** @brief Changes the keys of what this side sends, and so of both. Happens by itself after many packets. False if it
   * is too early for that. */
  [[nodiscard]] bool update_keys() noexcept {
    const auto &acked = spaces_[2].largest_acked;
    return state_ == state::open && confirmed_ && own_phase_ == their_phase_ && acked && *acked >= phase_began_ &&
           change_keys();
  }

  /** @brief Which streams send first if not all can: those with the smallest @p urgency, 4 at first. Of these, each has
   * its turn with those that share, as all do at first; the others go one after another, in the order of their numbers.
   */
  void prioritize(stream_id id, std::uint8_t urgency, bool shares) noexcept {
    if (const auto s = find(id)) {
      rooms_.streams[*s].urgency = urgency;
      rooms_.streams[*s].shares = shares;
    }
  }

  /** @brief Whether `open` would give a stream now. */
  [[nodiscard]] bool may_open(direction d) const noexcept {
    const std::size_t kind = d == direction::both ? 0 : 1;
    return state_ == state::open && parameters_known_ && done_ && own_opened_[kind] < own_allowed_[kind] &&
           own_in_use() < own_room();
  }
  /** @brief How much of a stream may lie here, and so the most that `read` ever shows. */
  [[nodiscard]] std::size_t window() const noexcept { return window_; }
  [[nodiscard]] quic::side side() const noexcept { return link_.side(); }

  [[nodiscard]] bool finished() const noexcept { return state_ == state::closed; }
  [[nodiscard]] bool ready() const noexcept { return done_ && state_ == state::open; }
  /** @brief What the other side calls this one: the `to` of the datagrams that are for it. */
  [[nodiscard]] const connection_id &id() const noexcept RELOCO_LIFETIMEBOUND { return own_id_; }
  /** @brief What a client called a server at first: its next datagrams may still have that. */
  [[nodiscard]] const connection_id &first_id() const noexcept RELOCO_LIFETIMEBOUND { return original_; }
  /** @brief The TLS object, such as for the protocol that was agreed upon. */
  [[nodiscard]] const Tls &tls() const noexcept RELOCO_LIFETIMEBOUND { return tls_; }
  /** @brief How long a datagram and its answer take. */
  [[nodiscard]] duration round_trip() const noexcept { return duration::from_micros(srtt_); }

private:
  enum class state : std::uint8_t { open, closing, draining, closed };
  static constexpr std::uint64_t never = ~std::uint64_t{0};
  static constexpr std::uint64_t granularity = 1000;
  static constexpr std::uint64_t ack_delay = 25'000;

  [[nodiscard]] static std::uint64_t micros(instant now) noexcept {
    return now.saturating_duration_since(instant()).as_micros();
  }
  [[nodiscard]] static std::uint64_t greater(std::uint64_t a, std::uint64_t b) noexcept { return a > b ? a : b; }
  [[nodiscard]] static std::uint64_t lesser(std::uint64_t a, std::uint64_t b) noexcept { return a < b ? a : b; }

  // ---- Beginning, and the handshake ----

  [[nodiscard]] result<void> begin(std::uint64_t t) noexcept {
    for (packet_space &space : spaces_) {
      space.last_eliciting = t; // a client's first probe is counted from here
    }
    if (rooms_.streams.empty() || rooms_.streams.size() > 250 || rooms_.packets.size() < 16 || window_ == 0 ||
        std::size_t{settings_.their_streams} + settings_.their_one_way > rooms_.streams.size()) {
      return reloco::unexpected(error::invalid_argument);
    }
    RELOCO_RETURN_IF_ERROR(first_keys(original_));
    allowed_[0] = settings_.their_streams;
    allowed_[1] = settings_.their_one_way;
    writer w(link_.own_.as_span());
    if (link_.side_ == side::server) {
      put(w, 0x00, original_.bytes());
    }
    put(w, 0x01, settings_.idle.as_millis());
    put(w, 0x04, data_told_);
    put(w, 0x05, window_);
    put(w, 0x06, window_);
    put(w, 0x07, window_);
    put(w, 0x08, allowed_[0]);
    put(w, 0x09, allowed_[1]);
    put(w, 0x0B, ack_delay / 1000U);
    put(w, 0x0C, span<const std::byte>());
    put(w, 0x0E, others_.size() + 1U);
    put(w, 0x0F, own_id_.bytes());
    if (!w.good()) {
      return reloco::unexpected(error::invalid_argument);
    }
    link_.own_size_ = w.size();
    begun_ = true;
    ends_at_ = t + idle();
    if (link_.side_ == side::client) {
      RELOCO_RETURN_IF_ERROR(tls_.begin(link_));
      advance(t);
    }
    return {}; // a server's TLS begins when it has heard the client
  }
  /** @brief A transport parameter. */
  static void put(writer &w, std::uint64_t id, std::uint64_t v) noexcept {
    w.varint(id);
    w.varint(varint_size(v));
    w.varint(v);
  }
  static void put(writer &w, std::uint64_t id, span<const std::byte> b) noexcept {
    w.varint(id);
    w.varint(b.size());
    w.raw(b);
  }
  [[nodiscard]] result<void> first_keys(connection_id to) noexcept {
    RELOCO_ASSIGN_OR_RETURN(const secret_pair s, initial_secrets(to));
    const bool client = link_.side_ == side::client;
    spaces_[0].seals.emplace(client ? s.client : s.server);
    spaces_[0].opens.emplace(client ? s.server : s.client);
    return {};
  }
  /** @brief Lets TLS go on, and takes the keys it has made. */
  void advance(std::uint64_t t) noexcept {
    const result<bool> r = tls_.advance(link_);
    for (std::size_t i = 1; i < 3; ++i) {
      if (link_.own_secret_[i]) {
        spaces_[i].seals.emplace(*link_.own_secret_[i]);
        own_secret_ = *link_.own_secret_[i];
        own_head_ = own_secret_;
        forget(link_.own_secret_[i]);
      }
      if (link_.their_secret_[i]) {
        spaces_[i].opens.emplace(*link_.their_secret_[i]);
        their_secret_ = *link_.their_secret_[i];
        their_head_ = their_secret_;
        forget(link_.their_secret_[i]);
      }
    }
    if (link_.theirs_came_ && !parameters_known_) {
      parameters_known_ = true;
      if (link_.too_large_ || !take_parameters()) {
        fail(reason::transport_parameters, t);
        return;
      }
    }
    if (!r || link_.alert_) {
      fail(0x100U + link_.alert_.value_or(80), false, t);
      return;
    }
    if (*r && !done_) {
      if (!parameters_known_) {
        fail(0x100U + 109U, false, t); // the extension is missing
        return;
      }
      done_ = true;
      ready_untold_ = true;
      if (link_.side_ == side::server) {
        confirmed_ = true;
        controls_ |= detail::handshake_done;
        drop(1);
      }
    }
  }
  static void forget(optional<sha256_digest> &s) noexcept {
    secure_wipe(*s);
    s.reset();
  }
  /** @brief False if the other side may not say that. */
  [[nodiscard]] bool take_parameters() noexcept {
    reader r(link_.theirs_.as_span().first(link_.theirs_size_));
    std::uint64_t seen = 0;
    bool original = false;
    bool source = false;
    bool retried = false;
    while (!r.empty()) {
      const std::uint64_t id = r.varint();
      const std::uint64_t size = r.varint();
      const span<const std::byte> body = r.raw(size);
      if (!r.good()) {
        return false;
      }
      if (id < 64) {
        if ((seen >> id & 1U) != 0) {
          return false;
        }
        seen |= std::uint64_t{1} << id;
      }
      reader b(body);
      const bool only_server = id == 0x00 || id == 0x02 || id == 0x0D || id == 0x10;
      if (only_server && link_.side_ == side::server) {
        return false;
      }
      const bool is_number = id == 0x01 || (id >= 0x03 && id <= 0x0B) || id == 0x0E;
      const std::uint64_t v = is_number ? b.varint() : 0U;
      if (is_number && (!b.good() || !b.empty())) {
        return false;
      }
      switch (id) {
      case 0x00:
        original = connection_id(body) == original_ && size <= connection_id::max_size;
        break;
      case 0x01:
        their_idle_ = lesser(v, 1'000'000'000U) * 1000U;
        break;
      case 0x03:
        if (v < 1200) {
          return false;
        }
        break;
      case 0x04:
        data_limit_ = v;
        break;
      case 0x05: // for streams that they open
        stream_limits_[0] = v;
        break;
      case 0x06: // that this side opens
        stream_limits_[1] = v;
        break;
      case 0x07:
        stream_limits_[2] = v;
        break;
      case 0x08:
      case 0x09:
        if (v > (std::uint64_t{1} << 60U)) {
          return false;
        }
        own_allowed_[id - 0x08U] = v;
        break;
      case 0x0A:
        if (v > 20) {
          return false;
        }
        their_exponent_ = static_cast<unsigned>(v);
        break;
      case 0x0B:
        if (v >= 16384) {
          return false;
        }
        their_ack_delay_ = v * 1000U;
        break;
      case 0x0E:
        if (v < 2) {
          return false;
        }
        break;
      case 0x0F:
        source = connection_id(body) == their_id_ && size <= connection_id::max_size;
        break;
      case 0x10:
        retried = retry_source_ && connection_id(body) == *retry_source_;
        break;
      default:
        break;
      }
    }
    const bool server_said = original && retried == retry_source_.has_value() && ((seen >> 0x10U & 1U) != 0) == retried;
    return source && (link_.side_ == side::server || server_said);
  }
  void drop(std::size_t s) noexcept {
    if (spaces_[s].dropped) {
      return;
    }
    spaces_[s].dropped = true;
    spaces_[s].ack_due = false;
    spaces_[s].loss_at = 0;
    spaces_[s].seals.reset();
    spaces_[s].opens.reset();
    for (detail::sent_packet &p : rooms_.packets) {
      if (p.used && p.space == s) {
        in_flight_ -= p.size;
        p.used = false;
      }
    }
    probe_count_ = 0;
  }

  // ---- Streams ----

  /** @brief Where a stream is. */
  [[nodiscard]] optional<std::size_t> find(stream_id id) const noexcept {
    for (std::size_t i = 0; i < rooms_.streams.size(); ++i) {
      if (rooms_.streams[i].used && rooms_.streams[i].id == id) {
        return i;
      }
    }
    return nullopt;
  }
  /** @brief How many streams this side may have, beside those the other side was promised. */
  [[nodiscard]] std::size_t own_room() const noexcept {
    return rooms_.streams.size() - settings_.their_streams - settings_.their_one_way;
  }
  [[nodiscard]] std::size_t own_in_use() const noexcept {
    std::size_t n = 0;
    for (const detail::stream &s : rooms_.streams) {
      n += s.used && opener_of(s.id) == link_.side_ ? 1U : 0U;
    }
    return n;
  }
  [[nodiscard]] optional<std::size_t> make(stream_id id) noexcept {
    for (std::size_t at = 0; at < rooms_.streams.size(); ++at) {
      detail::stream &s = rooms_.streams[at];
      if (s.used) {
        continue;
      }
      s = detail::stream();
      s.used = true;
      s.id = id;
      const bool ours = opener_of(id) == link_.side_;
      const bool both = is_both_ways(id);
      s.sends = both || ours;
      s.receives = both || !ours;
      s.send_limit = !s.sends ? 0U : stream_limits_[!both ? 2U : ours ? 1U : 0U];
      s.told_limit = window_;
      const span<std::byte> room = rooms_.data.subspan(2U * at * window_).first(2U * window_);
      s.out = detail::send_half(room.first(window_));
      s.in = detail::receive_half(room.subspan(window_));
      return at;
    }
    return nullopt;
  }
  /** @brief The stream of a frame. Nothing if it was before; after a failure `state_` is not `open`. */
  [[nodiscard]] optional<std::size_t> stream_of(stream_id id, bool receives, std::uint64_t t) noexcept {
    const bool ours = opener_of(id) == link_.side_;
    const std::size_t kind = is_both_ways(id) ? 0 : 1;
    const std::uint64_t number = id >> 2U;
    if (kind == 1 && ours == receives) {
      fail(reason::stream_state, t);
      return nullopt;
    }
    if (ours) {
      if (number >= own_opened_[kind]) {
        fail(reason::stream_state, t);
        return nullopt;
      }
      return find(id);
    }
    if (number >= allowed_[kind]) {
      fail(reason::stream_limit, t);
      return nullopt;
    }
    while (opened_[kind] <= number) { // it opens all before it
      const auto s = make(opened_[kind] << 2U | (id & 3U));
      if (!s) {
        fail(reason::internal, t);
        return nullopt;
      }
      ++opened_[kind];
    }
    return find(id);
  }
  /** @brief Of a stream that nobody reads any more. */
  void discard(std::size_t slot) noexcept {
    rooms_.streams[slot].came = false;
    rooms_.streams[slot].end_read = true;
    consume(rooms_.streams[slot].id, rooms_.streams[slot].in.ready().size());
    rooms_.streams[slot].came = false;
  }
  void free_if_done(std::size_t slot) noexcept {
    detail::stream &s = rooms_.streams[slot];
    const bool sent = !s.sends || s.out.done() || (s.reset_out && s.reset_arrived);
    const bool got =
        !s.receives || (s.reset_in && s.reset_told) || (s.final_size && s.end_read && s.in.base() == *s.final_size);
    if (!sent || !got || s.stop_untold || !s.used) {
      return;
    }
    s.used = false;
    if (opener_of(s.id) != link_.side_) {
      const bool both = is_both_ways(s.id);
      ++allowed_[both ? 0 : 1];
      controls_ |= both ? detail::max_streams : detail::max_one_way;
    }
  }
  void max_data_due() noexcept {
    const std::uint64_t total = window_ * rooms_.streams.size();
    if (data_consumed_ + total - data_told_ >= total / 2U) {
      controls_ |= detail::max_data;
    }
  }

  // ---- Receiving ----

  /** @brief True if it was a good packet of the other side. */
  [[nodiscard]] bool take_packet(const packet_head &head, span<std::byte> packet, std::uint64_t t) noexcept {
    if (head.version != version_1) {
      if (head.version == 0 && link_.side_ == side::client && !heard_ && state_ == state::open && head.to == own_id_ &&
          head.from == their_id_) {
        end(static_cast<std::uint64_t>(reason::refused), false, true); // it does not know this version
      }
      return false;
    }
    const bool to_us = head.to == own_id_ || (link_.side_ == side::server && head.to == original_);
    if (!to_us) {
      return false;
    }
    if (head.kind == packet_kind::retry) {
      take_retry(head, packet, t);
      return false;
    }
    if (head.kind == packet_kind::early) {
      return false;
    }
    const std::size_t s = head.kind == packet_kind::initial ? 0 : head.kind == packet_kind::handshake ? 1 : 2;
    if (!spaces_[s].opens || (s == 2 && !done_)) {
      return false;
    }
    const auto seen = spaces_[s].opens->peek(packet, head.number_at, spaces_[s].expected());
    if (!seen || seen->number < spaces_[s].floor || spaces_[s].came.has(seen->number)) {
      return false;
    }
    const auto opened = s == 2 ? open_application(packet, head.number_at, *seen, t)
                               : packet_keys::open_with(*spaces_[s].opens, packet, head.number_at, *seen);
    if (!opened) {
      ++forged_;
      if (forged_ > (std::uint64_t{1} << 52U)) {
        fail(reason::aead_limit, t);
      }
      return false;
    }
    if (state_ != state::open) {
      return state_ == state::closing;
    }
    if ((opened->first & (s == 2 ? 0x18U : 0x0CU)) != 0 || opened->content.empty()) {
      fail(reason::protocol_violation, t);
      return false;
    }
    if (link_.side_ == side::client && !heard_) {
      their_id_ = head.from; // the server's own choice
    }
    if (link_.side_ == side::server && !heard_ && !tls_.begin(link_)) { // not before, as this is from a client
      fail(reason::internal, t);
      return false;
    }
    heard_ = true;
    ends_at_ = t + idle();
    eliciting_out_ = false;
    if (s == 1 && link_.side_ == side::server) {
      validated_ = true; // it has read what was sent to its address
      drop(0);
    }
    const bool in_order = opened->number == spaces_[s].expected();
    bool eliciting = false;
    if (!take_frames(s, opened->content, t, eliciting)) {
      return state_ != state::open; // too many gaps: as if it was lost
    }
    if (spaces_[s].dropped) {
      return true;
    }
    if (!spaces_[s].came.add({opened->number, opened->number + 1U})) {
      spaces_[s].floor = spaces_[s].came[0].end;
      spaces_[s].came.drop_first();
      (void)spaces_[s].came.add({opened->number, opened->number + 1U});
    }
    if (opened->number + 1U == spaces_[s].expected()) {
      spaces_[s].largest_time = t;
    }
    if (eliciting) {
      ++spaces_[s].eliciting;
      const bool soon = s != 2 || spaces_[s].eliciting >= 2 || !in_order;
      const std::uint64_t at = soon ? t : t + ack_delay;
      spaces_[s].ack_at = spaces_[s].ack_due ? lesser(spaces_[s].ack_at, at) : at;
      spaces_[s].ack_due = true;
    }
    return true;
  }
  void take_retry(const packet_head &head, span<const std::byte> packet, std::uint64_t t) noexcept {
    if (link_.side_ != side::client || heard_ || retry_source_ || head.from == their_id_) {
      return;
    }
    const std::size_t size = head.token.size() - 16U;
    const auto tag = quic::retry_tag<Block>(original_, packet.first(packet.size() - 16U));
    if (!tag || !ct_eq(tag->as_span(), packet.last(16)).declassify() || size > token_.size()) {
      return;
    }
    token_.as_span().first(size).copy_from(head.token.first(size));
    token_size_ = size;
    retry_source_ = head.from;
    their_id_ = head.from;
    for (detail::sent_packet &p : rooms_.packets) {
      p.used = false;
    }
    in_flight_ = 0;
    probe_count_ = 0;
    link_.out_[0].again();
    if (!first_keys(their_id_)) {
      fail(reason::internal, t);
    }
  }
  /** @brief Opens a packet after the handshake, whose keys may change (RFC 9001, 6). */
  [[nodiscard]] result<opened_packet> open_application(span<std::byte> packet RELOCO_LIFETIMEBOUND,
                                                       std::size_t number_at, const opened_packet &seen,
                                                       std::uint64_t t) noexcept {
    const bool phase = (seen.first & 4U) != 0;
    if (phase == their_phase_) {
      return packet_keys::open_with(*spaces_[2].opens, packet, number_at, seen);
    }
    if (seen.number < phase_from_ && old_opens_) {
      return packet_keys::open_with(*old_opens_, packet, number_at, seen);
    }
    // Also before a client knows that the server has finished the handshake: what tells it may have been lost, and come
    // again only with the new keys.
    if (seen.number < phase_from_) {
      return reloco::unexpected(error::security_violation);
    }
    RELOCO_ASSIGN_OR_RETURN(const sha256_digest next, next_secret(their_secret_));
    if (!next_opens_) {
      next_opens_.emplace(next, their_head_);
    }
    const auto opened = packet_keys::open_with(*next_opens_, packet, number_at, seen);
    if (!opened) {
      return opened;
    }
    next_opens_.reset();
    old_opens_.emplace(their_secret_, their_head_);
    their_secret_ = next;
    spaces_[2].opens.emplace(their_secret_, their_head_);
    their_phase_ = phase;
    phase_from_ = seen.number;
    if (own_phase_ != phase && !change_keys()) {
      fail(reason::internal, t);
    }
    return opened;
  }
  [[nodiscard]] bool change_keys() noexcept {
    const auto next = next_secret(own_secret_);
    if (!next) {
      return false;
    }
    own_secret_ = *next;
    spaces_[2].seals.emplace(own_secret_, own_head_);
    own_phase_ = !own_phase_;
    phase_began_ = spaces_[2].next;
    sealed_ = 0;
    return true;
  }

  /** @brief False if the packet has to come again, or everything is over. */
  [[nodiscard]] bool take_frames(std::size_t s, span<const std::byte> content, std::uint64_t t,
                                 bool &eliciting) noexcept {
    reader r(content);
    while (!r.empty() && state_ == state::open) {
      const std::uint64_t type = r.varint();
      const bool early = type <= 0x03 || type == 0x06 || type == 0x1C;
      if (r.good() && s != 2 && !early) {
        fail(reason::protocol_violation, t);
        return false;
      }
      eliciting = eliciting || !(type == 0 || type == 2 || type == 3 || type == 0x1C || type == 0x1D);
      if (!take_frame(s, type, r, t)) {
        return false;
      }
      if (!r.good()) {
        fail(reason::frame_encoding, t);
      }
    }
    return state_ == state::open;
  }
  [[nodiscard]] bool take_frame(std::size_t s, std::uint64_t type, reader &r, std::uint64_t t) noexcept {
    switch (type) {
    case 0x00: // padding
    case 0x01: // ping
      return true;
    case 0x02:
    case 0x03:
      take_ack(s, type == 0x03, r, t);
      return true;
    case 0x04: { // reset
      const std::uint64_t id = r.varint();
      const std::uint64_t code = r.varint();
      const std::uint64_t size = r.varint();
      const auto stream = r.good() ? stream_of(id, true, t) : nullopt;
      if (stream && ends_at(*stream, size, size, t) && !rooms_.streams[*stream].reset_in) {
        data_consumed_ += size - rooms_.streams[*stream].in.base(); // nobody will read the rest
        rooms_.streams[*stream].reset_in = code;
        rooms_.streams[*stream].reset_told = rooms_.streams[*stream].end_read; // nobody wants to know, either
        rooms_.streams[*stream].came = false;
        max_data_due();
        free_if_done(*stream);
      }
      return true;
    }
    case 0x05: { // stop
      const std::uint64_t id = r.varint();
      const std::uint64_t code = r.varint();
      const auto stream = r.good() ? stream_of(id, false, t) : nullopt;
      if (stream && !rooms_.streams[*stream].reset_out && !rooms_.streams[*stream].out.done()) {
        rooms_.streams[*stream].reset_out = code;
        rooms_.streams[*stream].reset_due = true;
        rooms_.streams[*stream].stop_code = code;
        rooms_.streams[*stream].stop_untold = true;
      }
      return true;
    }
    case 0x06: {
      const std::uint64_t offset = r.varint();
      const std::uint64_t size = r.varint();
      const span<const std::byte> data = r.raw(size);
      detail::receive_half &in = link_.in_[s];
      if (r.good() && (offset > in.limit() || size > in.limit() - offset)) {
        fail(reason::crypto_buffer, t);
        return false;
      }
      if (!r.good() || !in.put(offset, data)) {
        return !r.good();
      }
      advance_level(s, t);
      return true;
    }
    case 0x07: { // a token for the next connection
      const std::uint64_t size = r.varint();
      (void)r.raw(size);
      if (link_.side_ == side::server || size == 0) {
        fail(reason::protocol_violation, t);
      }
      return true;
    }
    case 0x10:
      data_limit_ = greater(data_limit_, r.varint());
      return true;
    case 0x11: {
      const std::uint64_t id = r.varint();
      const std::uint64_t limit = r.varint();
      const auto stream = r.good() ? stream_of(id, false, t) : nullopt;
      if (stream) {
        rooms_.streams[*stream].send_limit = greater(rooms_.streams[*stream].send_limit, limit);
      }
      return true;
    }
    case 0x12:
    case 0x13: {
      const std::uint64_t limit = r.varint();
      if (limit > (std::uint64_t{1} << 60U)) {
        fail(reason::frame_encoding, t);
      }
      own_allowed_[type - 0x12U] = greater(own_allowed_[type - 0x12U], limit);
      return true;
    }
    case 0x14: // it would like to send more
    case 0x16:
    case 0x17:
    case 0x19: // a retired ID: there is only one, which stays
      (void)r.varint();
      if (type == 0x19) {
        fail(reason::protocol_violation, t);
      }
      return true;
    case 0x15: {
      const std::uint64_t id = r.varint();
      (void)r.varint();
      if (r.good()) {
        (void)stream_of(id, true, t);
      }
      return true;
    }
    case 0x18:
      take_id(r, t);
      return true;
    case 0x1A: {
      const span<const std::byte> data = r.raw(8);
      if (r.good()) {
        challenge_.emplace();
        challenge_->as_span().copy_from(data);
      }
      return true;
    }
    case 0x1B:
      (void)r.raw(8);
      return true;
    case 0x1C:
    case 0x1D: {
      const std::uint64_t code = r.varint();
      if (type == 0x1C) {
        (void)r.varint();
      }
      const std::uint64_t size = r.varint();
      (void)r.raw(size);
      if (r.good()) {
        end(code, type == 0x1D, true);
        state_ = state::draining;
        ends_at_ = t + 3U * probe_time(true);
      }
      return true;
    }
    case 0x1E:
      if (link_.side_ == side::server) {
        fail(reason::protocol_violation, t);
      } else if (!confirmed_) {
        confirmed_ = true;
        drop(1);
      }
      return true;
    default:
      if (type >= 0x08 && type <= 0x0F) {
        return take_stream(static_cast<unsigned>(type), r, t);
      }
      fail(reason::frame_encoding, t);
      return false;
    }
  }
  /** @brief TLS wants what came at a level only after it has the keys of that level. */
  void advance_level(std::size_t s, std::uint64_t t) noexcept {
    if (s == static_cast<std::size_t>(link_.read_level_)) {
      advance(t);
    }
  }
  [[nodiscard]] bool take_stream(unsigned type, reader &r, std::uint64_t t) noexcept {
    const std::uint64_t id = r.varint();
    const std::uint64_t offset = (type & 4U) != 0 ? r.varint() : 0U;
    const std::uint64_t size = (type & 2U) != 0 ? r.varint() : r.rest().size();
    const span<const std::byte> data = r.raw(size);
    if (!r.good()) {
      return true;
    }
    const auto s = stream_of(id, true, t);
    if (!s) {
      return state_ == state::open;
    }
    const std::uint64_t end_at = saturating_sum(offset, size);
    if (end_at > max_varint || !ends_at(*s, end_at, (type & 1U) != 0 ? optional<std::uint64_t>(end_at) : nullopt, t)) {
      return state_ == state::open;
    }
    if (rooms_.streams[*s].reset_in) {
      return true;
    }
    const std::size_t before = rooms_.streams[*s].in.ready().size();
    if (!rooms_.streams[*s].in.put(offset, data)) {
      return false;
    }
    if (rooms_.streams[*s].stop_out) {
      discard(*s);
      return true;
    }
    const bool complete =
        rooms_.streams[*s].final_size &&
        rooms_.streams[*s].in.base() + rooms_.streams[*s].in.ready().size() == *rooms_.streams[*s].final_size;
    rooms_.streams[*s].came = rooms_.streams[*s].came || rooms_.streams[*s].in.ready().size() != before ||
                              (complete && !rooms_.streams[*s].end_read);
    return true;
  }
  /** @brief Checks how far a stream goes, and counts it; false after a failure. */
  [[nodiscard]] bool ends_at(std::size_t slot, std::uint64_t end_at, optional<std::uint64_t> final_size,
                             std::uint64_t t) noexcept {
    detail::stream &s = rooms_.streams[slot];
    const std::uint64_t highest = counted(s);
    if ((s.final_size && (end_at > *s.final_size || (final_size && *final_size != *s.final_size))) ||
        (final_size && *final_size < highest)) {
      fail(reason::final_size, t);
      return false;
    }
    const std::uint64_t more = end_at > highest ? end_at - highest : 0U;
    if (end_at > s.told_limit || more > data_told_ - data_came_) {
      fail(reason::flow_control, t);
      return false;
    }
    data_came_ += more;
    s.final_size = final_size ? final_size : s.final_size;
    return true;
  }
  [[nodiscard]] static std::uint64_t counted(const detail::stream &s) noexcept {
    return s.final_size ? *s.final_size : s.in.highest();
  }
  void take_id(reader &r, std::uint64_t t) noexcept {
    const std::uint64_t number = r.varint();
    const std::uint64_t retire = r.varint();
    const std::uint64_t size = r.number(1);
    const connection_id id(r.raw(size));
    (void)r.raw(16); // for a reset without a state, which is taken for silence here
    if (!r.good()) {
      return;
    }
    if (size == 0 || size > connection_id::max_size || retire > number || their_id_.size() == 0) {
      fail(size == 0 || retire > number ? reason::frame_encoding : reason::protocol_violation, t);
      return;
    }
    if (number > their_number_ && number >= retire) {
      bool known = false;
      for (const auto &o : others_) {
        known = known || (o && o->number == number);
      }
      for (auto &o : others_) {
        if (!known && !o) {
          o = other_id{number, id};
          known = true;
        }
      }
      if (!known && their_number_ >= retire) {
        fail(reason::connection_id_limit, t);
        return;
      }
    }
    if (their_number_ < retire) { // the one in use has to go
      retired_ = their_number_;
      controls_ |= detail::retired_id;
      optional<other_id> best;
      for (auto &o : others_) {
        if (o && o->number >= retire && (!best || o->number < best->number)) {
          best = o;
        }
      }
      if (!best && number >= retire) {
        best = other_id{number, id};
      }
      if (!best) {
        fail(reason::protocol_violation, t);
        return;
      }
      their_id_ = best->id;
      their_number_ = best->number;
      for (auto &o : others_) {
        if (o && o->number <= their_number_) {
          o.reset();
        }
      }
    }
  }

  // ---- What has arrived, and what was lost (RFC 9002) ----

  void take_ack(std::size_t s, bool with_marks, reader &r, std::uint64_t t) noexcept {
    const std::uint64_t largest = r.varint();
    const std::uint64_t delay = r.varint();
    std::uint64_t more = r.varint();
    std::uint64_t first = r.varint();
    if (!r.good() || largest >= spaces_[s].next || first > largest) {
      fail(largest >= spaces_[s].next ? reason::protocol_violation : reason::frame_encoding, t);
      return;
    }
    std::uint64_t end = largest + 1U;
    std::uint64_t begin = largest - first;
    optional<std::uint64_t> sample;
    std::size_t arrived = 0;
    for (;;) {
      for (detail::sent_packet &p : rooms_.packets) {
        if (p.used && p.space == s && p.number >= begin && p.number < end) {
          if (p.number == largest) {
            sample = t > p.time ? t - p.time : 0U;
          }
          arrived += p.size;
          acknowledged(detail::sent_packet(p));
          p.used = false;
        }
      }
      if (more == 0) {
        break;
      }
      --more;
      const std::uint64_t gap = r.varint();
      const std::uint64_t length = r.varint();
      if (!r.good() || begin < 2 || gap > begin - 2U || length > begin - 2U - gap) {
        fail(reason::frame_encoding, t);
        return;
      }
      end = begin - 1U - gap;
      begin = end - 1U - length;
    }
    if (with_marks) {
      for (int i = 0; i < 3; ++i) {
        (void)r.varint();
      }
    }
    if (arrived == 0) {
      return;
    }
    spaces_[s].largest_acked = spaces_[s].largest_acked ? greater(*spaces_[s].largest_acked, largest) : largest;
    if (sample) {
      const std::uint64_t said = delay < (std::uint64_t{1} << 40U) ? delay << their_exponent_ : never;
      measure(*sample, s == 2 ? lesser(said, their_ack_delay_) : 0U);
    }
    probe_count_ = link_.side_ == side::client && !validated_by_server(s) ? probe_count_ : 0U;
    find_lost(s, t);
  }
  /** @brief Whether the server is known to have seen this client's address. */
  [[nodiscard]] bool validated_by_server(std::size_t s) noexcept {
    address_seen_ = address_seen_ || s != 0;
    return address_seen_ || confirmed_;
  }
  void measure(std::uint64_t sample, std::uint64_t delay) noexcept {
    latest_ = sample;
    if (!measured_) {
      measured_ = true;
      least_ = sample;
      srtt_ = sample;
      rttvar_ = sample / 2U;
      return;
    }
    least_ = lesser(least_, sample);
    const std::uint64_t v = sample >= saturating_sum(least_, delay) ? sample - delay : sample;
    const std::uint64_t off = srtt_ > v ? srtt_ - v : v - srtt_;
    rttvar_ = (3U * rttvar_ + off) / 4U;
    srtt_ = (7U * srtt_ + v) / 8U;
  }
  void acknowledged(const detail::sent_packet &p) noexcept {
    in_flight_ -= p.size;
    if (p.time > recovery_from_ && window_used_) {
      window_out_ += window_out_ < slow_until_ ? p.size : saturating_product(datagram_size, p.size) / window_out_;
    }
    for (std::size_t i = 0; i < p.chunk_count; ++i) {
      const detail::chunk &c = p.chunks[i];
      if (c.what == detail::part::handshake) {
        link_.out_[p.space].arrived(c.bytes, false);
        continue;
      }
      detail::stream &s = rooms_.streams[c.slot];
      if (!s.used || s.id != c.id) {
        continue;
      }
      if (c.what == detail::part::stream) {
        s.out.arrived(c.bytes, c.end);
      }
      s.reset_arrived = s.reset_arrived || c.what == detail::part::reset;
      free_if_done(c.slot);
    }
  }
  void find_lost(std::size_t s, std::uint64_t t) noexcept {
    spaces_[s].loss_at = 0;
    if (!spaces_[s].largest_acked) {
      return;
    }
    const std::uint64_t wait = greater(greater(latest_, srtt_) * 9U / 8U, granularity);
    std::uint64_t first = never;
    std::uint64_t last = 0;
    for (detail::sent_packet &p : rooms_.packets) {
      if (!p.used || p.space != s || p.number > *spaces_[s].largest_acked) {
        continue;
      }
      if (saturating_sum(p.time, wait) <= t || *spaces_[s].largest_acked - p.number >= 3) {
        first = lesser(first, p.time);
        last = greater(last, p.time);
        p.used = false;
        in_flight_ -= p.size;
        send_again(p);
      } else {
        spaces_[s].loss_at = spaces_[s].loss_at == 0 ? p.time + wait : lesser(spaces_[s].loss_at, p.time + wait);
      }
    }
    if (first == never) {
      return;
    }
    if (last > recovery_from_) {
      recovery_from_ = t;
      window_out_ = greater(window_out_ / 2U, 2U * datagram_size);
      slow_until_ = window_out_;
    }
    if (measured_ && last - first > 3U * probe_time(true)) { // nothing came through for long
      window_out_ = 2U * datagram_size;
      recovery_from_ = 0;
    }
  }
  /** @brief What was in this packet is due again, as far as it still matters. */
  void send_again(const detail::sent_packet &p) noexcept {
    controls_ |= p.controls;
    if ((p.controls & detail::retired_id) != 0) {
      retired_ = p.retired;
    }
    for (std::size_t i = 0; i < p.chunk_count; ++i) {
      const detail::chunk &c = p.chunks[i];
      if (c.what == detail::part::handshake) {
        link_.out_[p.space].lost(c.bytes, false);
        continue;
      }
      detail::stream &s = rooms_.streams[c.slot];
      if (!s.used || s.id != c.id) {
        continue;
      }
      switch (c.what) {
      case detail::part::stream:
        s.out.lost(c.bytes, c.end);
        break;
      case detail::part::window:
        s.window_due = !s.final_size;
        break;
      case detail::part::reset:
        s.reset_due = !s.reset_arrived;
        break;
      default:
        s.stop_due = !s.final_size && !s.reset_in;
        break;
      }
    }
  }
  [[nodiscard]] std::uint64_t probe_time(bool application) const noexcept {
    return srtt_ + greater(4U * rttvar_, granularity) + (application ? their_ack_delay_ : 0U);
  }
  [[nodiscard]] bool on_its_way(std::size_t s) const noexcept {
    for (const detail::sent_packet &p : rooms_.packets) {
      if (p.used && p.space == s) {
        return true;
      }
    }
    return false;
  }
  /** @brief When a packet has to be sent to find out what has arrived; and in which space. */
  [[nodiscard]] optional<std::uint64_t> probe_at(std::size_t &where) const noexcept {
    const unsigned doubled = probe_count_ < 16 ? probe_count_ : 16U;
    optional<std::uint64_t> at;
    bool any = false;
    for (std::size_t s = 0; s < 3; ++s) {
      if (!on_its_way(s) || (s == 2 && !confirmed_)) {
        continue;
      }
      any = true;
      const std::uint64_t t = saturating_sum(spaces_[s].last_eliciting, probe_time(s == 2) << doubled);
      if (!at || t < *at) {
        at = t;
        where = s;
      }
    }
    if (!any && link_.side_ == side::client && !confirmed_ && !address_seen_) {
      where = spaces_[1].seals ? 1 : 0; // the server may wait for more bytes before it can answer
      at = greater(spaces_[0].last_eliciting, spaces_[1].last_eliciting) + (probe_time(false) << doubled);
    }
    return at;
  }
  [[nodiscard]] optional<std::uint64_t> loss_or_probe() const noexcept {
    optional<std::uint64_t> at;
    for (const packet_space &s : spaces_) {
      if (s.loss_at != 0 && (!at || s.loss_at < *at)) {
        at = s.loss_at;
      }
    }
    std::size_t where = 0;
    return at ? at : probe_at(where);
  }
  void check_timers(std::uint64_t t) noexcept {
    if (t >= ends_at_) {
      if (state_ == state::open) {
        end(0, false, false);
      }
      state_ = state::closed;
      return;
    }
    if (state_ != state::open) {
      return;
    }
    bool lost = false;
    for (std::size_t s = 0; s < 3; ++s) {
      if (spaces_[s].loss_at != 0) {
        lost = true;
        if (t >= spaces_[s].loss_at) {
          find_lost(s, t);
        }
      }
    }
    std::size_t where = 0;
    const optional<std::uint64_t> at = lost ? nullopt : probe_at(where);
    if (at && t >= *at) {
      ++probe_count_;
      spaces_[where].probes = 2;
      spaces_[where].last_eliciting = t;
      // What another sequence has to say goes, too (RFC 9002, 6.2.4). A hello that was lost would never be sent again
      // if the window is full of what cannot be read without it.
      for (std::size_t s = 0; s < 2; ++s) {
        if (s != where && !spaces_[s].dropped && spaces_[s].seals && link_.out_[s].wants(never)) {
          spaces_[s].probes = 1;
        }
      }
      // Something useful goes with it: what has waited longest.
      optional<detail::sent_packet &> oldest;
      for (detail::sent_packet &p : rooms_.packets) {
        if (p.used && p.space == where && (!oldest || p.number < oldest->number)) {
          oldest = p;
        }
      }
      if (oldest) {
        send_again(*oldest);
        if (!free_record()) { // this one is needed for the probe
          oldest->used = false;
          in_flight_ -= oldest->size;
        }
      }
    }
  }

  // ---- Sending ----

  [[nodiscard]] bool wants_eliciting(std::size_t s) const noexcept {
    if (link_.out_[s].wants(never) || spaces_[s].probes != 0) {
      return true;
    }
    if (s != 2) {
      return false;
    }
    if (controls_ != 0 || challenge_) {
      return true;
    }
    for (const detail::stream &one : rooms_.streams) {
      if (one.used && (one.window_due || one.reset_due || one.stop_due || wants_data(one))) {
        return true;
      }
    }
    return false;
  }
  [[nodiscard]] std::uint64_t limit_of(const detail::stream &s) const noexcept {
    return lesser(s.send_limit, saturating_sum(s.out.sent(), data_limit_ - data_sent_));
  }
  [[nodiscard]] bool wants_data(const detail::stream &s) const noexcept {
    return s.sends && !s.reset_out && s.out.wants(limit_of(s));
  }
  [[nodiscard]] bool may_send(std::size_t s) const noexcept {
    return spaces_[s].probes != 0 || in_flight_ + datagram_size <= window_out_;
  }
  [[nodiscard]] bool wants(std::size_t s, std::uint64_t t) const noexcept {
    const packet_space &space = spaces_[s];
    return space.seals &&
           ((space.ack_due && t >= space.ack_at) || (wants_eliciting(s) && may_send(s) && free_record()));
  }
  /** @brief Whether a handshake packet surely comes after an initial one, in the same datagram. */
  [[nodiscard]] bool follows(std::uint64_t t) const noexcept {
    const packet_space &space = spaces_[1];
    if (!space.seals || (link_.side_ == side::client && space.next == 0)) {
      return false;
    }
    if (space.ack_due && t >= space.ack_at) {
      return true;
    }
    std::size_t records = 0;
    for (const detail::sent_packet &p : rooms_.packets) {
      records += p.used ? 0U : 1U;
    }
    return wants_eliciting(1) && records > 1 && (space.probes != 0 || in_flight_ + 2U * datagram_size <= window_out_);
  }
  [[nodiscard]] optional<std::size_t> free_record() const noexcept {
    for (std::size_t i = 0; i < rooms_.packets.size(); ++i) {
      if (!rooms_.packets[i].used) {
        return i;
      }
    }
    return nullopt;
  }
  void write_head(writer &w, std::size_t s) const noexcept {
    if (s == 2) {
      w.u8(static_cast<std::uint8_t>(0x43U | (own_phase_ ? 4U : 0U)));
      w.raw(their_id_.bytes());
      return;
    }
    w.u8(s == 0 ? 0xC3 : 0xE3);
    w.number(version_1, 4);
    w.u8(static_cast<std::uint8_t>(their_id_.size()));
    w.raw(their_id_.bytes());
    w.u8(static_cast<std::uint8_t>(own_id_.size()));
    w.raw(own_id_.bytes());
    if (s == 0) {
      w.varint(token_size_);
      w.raw(token_.as_span().first(token_size_));
    }
  }
  /** @brief Seals what is in @p room: a head, and @p content bytes. The size of the packet. */
  [[nodiscard]] std::size_t finish(std::size_t s, span<std::byte> room, std::size_t head, std::size_t content,
                                   std::uint64_t t) noexcept {
    const std::uint64_t number = spaces_[s].next;
    const std::size_t number_at = head;
    {
      writer w(room.subspan(number_at).first(4));
      w.number(number & 0xFFFFFFFFU, 4);
    }
    const std::size_t size = saturating_sum(number_at, 4U, content, packet_keys::tag_size);
    if (s != 2) {
      writer w(room.subspan(number_at - 2U).first(2));
      w.varint_2(size - number_at);
    }
    if (!spaces_[s].seals->seal(room.first(size), number_at, 4, number)) {
      fail(reason::internal, t);
      return 0;
    }
    ++spaces_[s].next;
    ++sealed_;
    return size;
  }
  /** @brief One packet, if there is something to send with these keys. */
  [[nodiscard]] std::size_t build(std::size_t s, span<std::byte> room, bool pad, std::uint64_t t) noexcept {
    if (!wants(s, t)) {
      return 0;
    }
    // Long before AES-GCM may not be used any more with the same key.
    if (s == 2 && sealed_ > (std::uint64_t{1} << 22U)) {
      (void)update_keys();
    }
    writer head(room);
    write_head(head, s);
    const std::size_t number_at = head.size() + (s == 2 ? 0U : 2U);
    if (!head.good() || room.size() < number_at + 4U + packet_keys::tag_size + 32U) {
      return 0;
    }
    const span<std::byte> body = room.first(room.size() - packet_keys::tag_size).subspan(number_at + 4U);
    writer w(body);
    // Without a free record only acknowledgements go: nobody would know what to send again.
    const optional<std::size_t> record = wants_eliciting(s) && may_send(s) ? free_record() : nullopt;
    if (!spaces_[s].came.empty() && (spaces_[s].ack_due || record)) {
      write_ack(w, spaces_[s], s, t);
    }
    const std::size_t before = w.size();
    detail::sent_packet made;
    if (record) {
      write_frames(w, s, made);
      if (w.size() == before && spaces_[s].probes != 0) {
        w.u8(0x01); // a ping
      }
    }
    const bool eliciting = w.size() != before;
    if (w.size() == 0) {
      return 0;
    }
    const bool alone = s == 0 && w.room() < least_packet; // nothing fits after it
    if ((pad || alone) && (s != 0 || eliciting || link_.side_ == side::client)) {
      while (w.room() != 0) {
        w.u8(0);
      }
    }
    const std::size_t content = w.size();
    const std::uint64_t number = spaces_[s].next;
    const std::size_t size = finish(s, room, number_at, content, t);
    if (size == 0) {
      return 0;
    }
    if (eliciting) {
      spaces_[s].probes -= spaces_[s].probes != 0 ? 1U : 0U;
      made.used = true;
      made.space = static_cast<std::uint8_t>(s);
      made.size = size;
      made.number = number;
      made.time = t;
      rooms_.packets[*record] = made;
      in_flight_ += size;
      window_used_ = in_flight_ + 2U * datagram_size > window_out_;
      spaces_[s].last_eliciting = t;
      if (!eliciting_out_) { // the first one after something came
        eliciting_out_ = true;
        ends_at_ = t + idle();
      }
    }
    return size;
  }
  static void write_ack(writer &w, packet_space &space, std::size_t s, std::uint64_t t) noexcept {
    const std::size_t n = space.came.size();
    const detail::range last = space.came[n - 1U];
    std::size_t shown = 1; // no more than fit well
    while (shown < n && shown < 12) {
      ++shown;
    }
    w.u8(0x02);
    w.varint(last.end - 1U);
    w.varint(s == 2 && t > space.largest_time ? (t - space.largest_time) >> 3U : 0U);
    w.varint(shown - 1U);
    w.varint(last.end - last.begin - 1U);
    for (std::size_t i = 1; i < shown; ++i) {
      const detail::range above = space.came[n - i];
      const detail::range one = space.came[n - 1U - i];
      w.varint(above.begin - one.end - 1U);
      w.varint(one.end - one.begin - 1U);
    }
    space.ack_due = false;
    space.eliciting = 0;
  }
  static void note(detail::sent_packet &p, const detail::chunk &c) noexcept {
    p.chunks[p.chunk_count] = c;
    ++p.chunk_count;
  }
  void write_frames(writer &w, std::size_t s, detail::sent_packet &made) noexcept {
    detail::send_half &crypto = link_.out_[s];
    while (crypto.wants(never) && w.room() > 24 && made.chunk_count < 4) {
      const auto p = crypto.take(w.room() - 20U, never);
      w.u8(0x06);
      w.varint(p.offset);
      w.varint(p.data.size());
      w.raw(p.data);
      note(made, {detail::part::handshake, 0, false, 0, {p.offset, p.offset + p.data.size()}});
    }
    if (s != 2) {
      return;
    }
    write_controls(w, made);
    const std::size_t n = rooms_.streams.size();
    for (std::size_t i = 0; i < n && made.chunk_count < 4 && w.room() > 40; ++i) {
      const std::size_t slot = (turn_ + i) % n;
      detail::stream &one = rooms_.streams[slot];
      if (one.used) {
        write_state(w, one, static_cast<std::uint8_t>(slot), made);
      }
    }
    while (made.chunk_count < 4 && w.room() > 40) {
      const optional<std::size_t> slot = most_urgent();
      if (!slot) {
        break;
      }
      write_data(w, rooms_.streams[*slot], static_cast<std::uint8_t>(*slot), made);
    }
  }
  /** @brief The stream that sends now, if one has something. */
  [[nodiscard]] optional<std::size_t> most_urgent() noexcept {
    const std::size_t n = rooms_.streams.size();
    optional<std::size_t> best;
    for (std::size_t i = 0; i < n; ++i) { // each has its turn
      const std::size_t slot = (turn_ + i) % n;
      const detail::stream &one = rooms_.streams[slot];
      if (one.used && (!best || one.urgency < rooms_.streams[*best].urgency) && wants_data(one)) {
        best = slot;
      }
    }
    if (!best) {
      return best;
    }
    turn_ = (*best + 1U) % n;
    const std::uint8_t urgency = rooms_.streams[*best].urgency;
    if (!rooms_.streams[*best].shares) { // it was the turn of one of those that go one after another
      for (std::size_t i = 0; i < n; ++i) {
        const detail::stream &one = rooms_.streams[i];
        if (one.used && !one.shares && one.urgency == urgency && one.id < rooms_.streams[*best].id && wants_data(one)) {
          best = i;
        }
      }
    }
    return best;
  }
  void write_controls(writer &w, detail::sent_packet &made) noexcept {
    if ((controls_ & detail::handshake_done) != 0) {
      w.u8(0x1E);
    }
    if ((controls_ & detail::max_data) != 0) {
      data_told_ = greater(data_told_, data_consumed_ + window_ * rooms_.streams.size());
      w.u8(0x10);
      w.varint(data_told_);
    }
    if ((controls_ & detail::max_streams) != 0) {
      w.u8(0x12);
      w.varint(allowed_[0]);
    }
    if ((controls_ & detail::max_one_way) != 0) {
      w.u8(0x13);
      w.varint(allowed_[1]);
    }
    if ((controls_ & detail::retired_id) != 0) {
      w.u8(0x19);
      w.varint(retired_);
      made.retired = static_cast<std::uint8_t>(retired_ & 0xFFU);
    }
    made.controls = controls_;
    controls_ = 0;
    if (challenge_) {
      w.u8(0x1B);
      w.raw(challenge_->as_span());
      challenge_.reset();
    }
  }
  void write_state(writer &w, detail::stream &s, std::uint8_t slot, detail::sent_packet &made) noexcept {
    if (s.window_due && made.chunk_count < 4) {
      s.window_due = false;
      s.told_limit = s.in.limit();
      w.u8(0x11);
      w.varint(s.id);
      w.varint(s.told_limit);
      note(made, {detail::part::window, slot, false, s.id, {}});
    }
    if (s.stop_due && made.chunk_count < 4 && w.room() > 40) {
      s.stop_due = false;
      w.u8(0x05);
      w.varint(s.id);
      w.varint(s.stop_out.value_or(0));
      note(made, {detail::part::stop, slot, false, s.id, {}});
    }
    if (s.reset_due && made.chunk_count < 4 && w.room() > 40) {
      s.reset_due = false;
      w.u8(0x04);
      w.varint(s.id);
      w.varint(s.reset_out.value_or(0));
      w.varint(s.out.sent());
      note(made, {detail::part::reset, slot, false, s.id, {}});
    }
  }
  void write_data(writer &w, detail::stream &s, std::uint8_t slot, detail::sent_packet &made) noexcept {
    const std::uint64_t before = s.out.sent();
    const auto p = s.out.take(w.room() - 24U, limit_of(s));
    data_sent_ += s.out.sent() - before;
    w.u8(static_cast<std::uint8_t>(0x0EU | (p.end ? 1U : 0U)));
    w.varint(s.id);
    w.varint(p.offset);
    w.varint(p.data.size());
    w.raw(p.data);
    note(made, {detail::part::stream, slot, p.end, s.id, {p.offset, p.offset + p.data.size()}});
  }

  // ---- The end ----

  void end(std::uint64_t code, bool by_application, bool by_them) noexcept {
    if (state_ != state::open) {
      return;
    }
    why_.kind = event_kind::closed;
    why_.code = code;
    why_.by_application = by_application;
    why_.by_them = by_them;
    state_ = state::closed;
  }
  void fail(reason why, std::uint64_t t) noexcept { fail(static_cast<std::uint64_t>(why), false, t); }
  void fail(std::uint64_t code, bool by_application, std::uint64_t t) noexcept {
    if (state_ != state::open) {
      return;
    }
    end(code, by_application, false);
    if (!begun_) {
      return;
    }
    state_ = state::closing;
    close_due_ = true;
    ends_at_ = t + 3U * probe_time(true);
  }
  /** @brief The reason, with every kind of keys that the other side may have. */
  [[nodiscard]] std::size_t send_close(span<std::byte> out, std::uint64_t t) noexcept {
    close_due_ = false;
    const span<std::byte> room = out.first(datagram_size);
    std::size_t at = 0;
    std::size_t last = 0;
    for (std::size_t s = 0; s < 3; ++s) {
      last = spaces_[s].seals && (s != 2 || done_) ? s : last;
    }
    for (std::size_t s = 0; s < 3; ++s) {
      if (!spaces_[s].seals || (s == 2 && !done_)) {
        continue;
      }
      const span<std::byte> rest = room.subspan(at);
      writer head(rest);
      write_head(head, s);
      const std::size_t number_at = head.size() + (s == 2 ? 0U : 2U);
      if (!head.good() || rest.size() < number_at + 4U + packet_keys::tag_size + 32U) {
        break;
      }
      writer w(rest.first(rest.size() - packet_keys::tag_size).subspan(number_at + 4U));
      const bool plain = s == 2 || !why_.by_application; // what the protocol above says is not for everybody
      w.u8(s == 2 && why_.by_application ? 0x1D : 0x1C);
      w.varint(plain ? why_.code : 0x0CU);
      if (s != 2 || !why_.by_application) {
        w.varint(0);
      }
      w.varint(0);
      while (spaces_[0].seals && s == last && w.room() != 0) { // with an initial packet it has to be full
        w.u8(0);
      }
      const std::size_t content = w.size();
      at += finish(s, rest, number_at, content, t);
    }
    return at;
  }
  /** @brief How long there may be silence: at least three probes. */
  [[nodiscard]] std::uint64_t idle() const noexcept {
    const std::uint64_t ours = settings_.idle.as_micros();
    const std::uint64_t both = their_idle_ == 0 ? ours : ours == 0 ? their_idle_ : lesser(ours, their_idle_);
    return both == 0 ? never / 4U : greater(both, 3U * probe_time(true));
  }

  struct other_id {
    std::uint64_t number{0};
    connection_id id{};
  };

  Tls tls_;
  handshake_link link_;
  quic::rooms rooms_;
  settings settings_;
  connection_id own_id_;
  connection_id their_id_;
  connection_id original_{};
  std::uint64_t their_number_{0};
  std::uint64_t retired_{0};
  array<optional<other_id>, 3> others_{};
  optional<connection_id> retry_source_{};
  array<std::byte, 256> token_{};
  std::size_t token_size_{0};

  state state_{state::open};
  bool begun_{false};
  bool heard_{false};
  bool validated_{false};
  bool address_seen_{false};
  bool parameters_known_{false};
  bool done_{false};      // the handshake
  bool confirmed_{false}; // and both know
  bool ready_untold_{false};
  bool close_due_{false};
  bool close_told_{false};
  bool eliciting_out_{false};
  event why_{};
  std::uint64_t ends_at_{0};

  array<packet_space, 3> spaces_{};
  sha256_digest own_secret_{};
  sha256_digest their_secret_{};
  sha256_digest own_head_{};
  sha256_digest their_head_{};
  optional<packet_keys> old_opens_{};
  optional<packet_keys> next_opens_{};
  bool own_phase_{false};
  bool their_phase_{false};
  std::uint64_t phase_from_{0};
  std::uint64_t phase_began_{0};
  std::uint64_t sealed_{0};
  std::uint64_t forged_{0};

  std::size_t window_{0};
  std::size_t turn_{0};
  unsigned controls_{0};
  optional<array<std::byte, 8>> challenge_{};
  array<std::uint64_t, 2> own_opened_{};
  array<std::uint64_t, 2> own_allowed_{};
  array<std::uint64_t, 2> opened_{};
  array<std::uint64_t, 2> allowed_{};
  array<std::uint64_t, 3> stream_limits_{};
  std::uint64_t data_limit_{0};
  std::uint64_t data_sent_{0};
  std::uint64_t data_told_{0};
  std::uint64_t data_came_{0};
  std::uint64_t data_consumed_{0};
  std::uint64_t bytes_in_{0};
  std::uint64_t bytes_out_{0};

  std::uint64_t their_idle_{0};
  std::uint64_t their_ack_delay_{ack_delay};
  unsigned their_exponent_{3};
  bool measured_{false};
  std::uint64_t latest_{0};
  std::uint64_t least_{0};
  std::uint64_t srtt_{333'000};
  std::uint64_t rttvar_{166'500};
  unsigned probe_count_{0};
  std::size_t in_flight_{0};
  std::uint64_t window_out_{10 * datagram_size};
  std::uint64_t slow_until_{never};
  std::uint64_t recovery_from_{0};
  bool window_used_{false};
};

} // namespace reloco::quic
