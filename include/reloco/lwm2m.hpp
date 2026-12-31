// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lwm2m.hpp
 * @brief Lets a server manage a device: an LwM2M 1.1 client (OMA Lightweight M2M), over CoAP. No I/O, and no
 * allocation.
 *
 * @code
 * using lwm2m::path;
 * using lwm2m::value;
 * constexpr reloco::array<path, 4> names{path(1, 0, 1), path(3, 0, 0), path(3, 0, 4), path(3, 0, 9)};      // sorted
 *
 * struct my_device {
 *   bool next(path &p) const noexcept { return lwm2m::next_of(names, p); }
 *   value get(const path &p) const noexcept {
 *     return p == names[0]   ? value::integer(lifetime)
 *            : p == names[1] ? value::text("Pumps Ltd")
 *            : p == names[3] ? value::integer(battery)
 *                            : value::missing();                             // /3/0/4 can only be executed
 *   }
 *   coap::code set(const path &p, const value &v, bool commit) noexcept;     // all of these may be left out
 *   coap::code execute(const path &p, reloco::string_view arguments) noexcept;
 * };
 *
 * lwm2m::options o;
 * o.endpoint = "urn:imei:490154203237518";
 * lwm2m::client<> client(o, random, work);                 // work: bytes for the longest content, such as 1024
 *
 * for (;;) {                                               // with a socket that only the server can reach
 *   while (std::size_t n = client.poll(room, device, now())) send(room.first(n));
 *   if (auto datagram = receive_until(client.wake_at())) {
 *     if (std::size_t n = client.handle(*datagram, room, device, now())) send(room.first(n));
 *   }
 *   if (battery_changed) client.changed(path(3, 0, 9));    // whoever observes it is told, when its time has come
 *   client.set_lifetime(lifetime);                         // /1/0/1, which the server may have written
 * }
 * @endcode
 *
 * **The device** says which resources there are, in order, and what each one is now; `next` works as in `snmp.hpp`. A
 * resource with instances is one path of four numbers for each. An object without an instance is a path of one. The
 * device may also have
 * - `set(path, value, commit)`: first all values of a message are tried with `commit` false, and then, if none was
 *   refused, they are set. It returns `coap::code::changed`, or what is wrong: `bad_request`, `method_not_allowed`.
 * - `set_part(path, offset, bytes, last)`: a resource too long for one message, such as firmware (/5/0/0), in pieces
 *   from the first to the last. Without it they are refused.
 * - `execute(path, arguments)`, `create(path)`, for an instance, and `remove(path)`; also `changed` when done.
 * - `clear(path)`: a server replaces what is in it. Without it, what the new content does not have stays as it was.
 *
 * **The client** registers, does so again before the lifetime ends, starts from the beginning if the server has
 * forgotten it or does not answer, and answers reads, writes, executions, observations with their attributes (`pmin`,
 * `pmax`, `gt`, `lt`, `st`), discovery, and the composite operations. Requests that come twice are done once. With
 * `options::bootstrap` it asks a bootstrap server instead, which then writes the Security and Server objects; the
 * program reads them from its device when the state is `bootstrapped`, and starts a client for that server.
 *
 * - CoAP protects nothing: use DTLS, such as `io/dtls.hpp`. Give `handle` only what comes from the server.
 * - The Security object (/0) is not shown to a server, only to a bootstrap server.
 * - One client is for one server. Not here: queue mode's sleeping, which is the program's (`options::queue_mode` tells
 *   the server), observing several paths at once, `Send`, and the formats LwM2M JSON and LwM2M CBOR.
 */

#include "array.hpp"
#include "coap.hpp"
#include "detail/assert.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "lwm2m_content.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace reloco::lwm2m {

/** @brief For `next` of a device whose resources are all in @p sorted. */
[[nodiscard]] constexpr bool next_of(span<const path> sorted, path &p) noexcept {
  std::size_t low = 0;
  std::size_t high = sorted.size();
  while (low < high) { // the first one after p
    const std::size_t middle = low + (high - low) / 2U;
    if (p < sorted[middle]) {
      high = middle;
    } else {
      low = middle + 1U;
    }
  }
  if (low >= sorted.size()) {
    return false;
  }
  p = sorted[low];
  return true;
}

/** @brief What a client borrows and how it behaves. */
struct RELOCO_POINTER options {
  string_view endpoint{};                       ///< The name of the device, at most 100 bytes.
  std::uint32_t lifetime{86400};                ///< Seconds. The server forgets a device that is silent for longer.
  string_view binding{"U"};                     ///< UDP.
  bool queue_mode{false};                       ///< The device sleeps: the server is to wait until it hears from it.
  bool bootstrap{false};                        ///< The server is a bootstrap server.
  bool confirm_notifications{false};            ///< Else only one each hour asks for an acknowledgement.
  std::uint32_t least_period{0};                ///< Seconds between notifications, if `pmin` does not say it,
  std::uint32_t most_period{0};                 ///< and if `pmax` does not. 0: any time.
  duration acknowledge{duration::from_secs(2)}; ///< The first wait is up to half as long again, at random.
  unsigned retransmissions{4};                  ///< Each after twice the time of the one before.
  duration retry{duration::from_secs(60)};      ///< Before registering again, then twice as long, up to a day.
};

enum class state : std::uint8_t {
  registering,
  registered,
  waiting, ///< The server refused, or did not answer (`last_answer`). It is asked again later.
  stopping,
  stopped,
  bootstrapping,
  bootstrapped ///< The bootstrap server has written what the device needs.
};

namespace detail {

template <typename D, typename = void> struct can_set : std::false_type {};
template <typename D>
struct can_set<D, std::void_t<decltype(std::declval<D &>().set(
                      std::declval<const path &>(), std::declval<const value &>(), true))>> : std::true_type {};
template <typename D, typename = void> struct can_set_part : std::false_type {};
template <typename D>
struct can_set_part<D, std::void_t<decltype(std::declval<D &>().set_part(std::declval<const path &>(), std::uint64_t{},
                                                                         std::declval<span<const std::byte>>(), true))>>
    : std::true_type {};
template <typename D, typename = void> struct can_execute : std::false_type {};
template <typename D>
struct can_execute<
    D, std::void_t<decltype(std::declval<D &>().execute(std::declval<const path &>(), std::declval<string_view>()))>>
    : std::true_type {};
template <typename D, typename = void> struct can_create : std::false_type {};
template <typename D>
struct can_create<D, std::void_t<decltype(std::declval<D &>().create(std::declval<const path &>()))>> : std::true_type {
};
template <typename D, typename = void> struct can_remove : std::false_type {};
template <typename D>
struct can_remove<D, std::void_t<decltype(std::declval<D &>().remove(std::declval<const path &>()))>> : std::true_type {
};
template <typename D, typename = void> struct can_clear : std::false_type {};
template <typename D>
struct can_clear<D, std::void_t<decltype(std::declval<D &>().clear(std::declval<const path &>()))>> : std::true_type {};

/** @brief When an observer is told, as the server wrote it to an object, an instance or a resource. */
struct attributes {
  path where{};
  bool used{false};
  optional<std::uint32_t> least{}; // pmin
  optional<std::uint32_t> most{};  // pmax
  optional<std::int64_t> above{};  // gt, in millionths, as the next two
  optional<std::int64_t> below{};  // lt
  optional<std::int64_t> step{};   // st
  [[nodiscard]] bool empty() const noexcept { return !least && !most && !above && !below && !step; }
  [[nodiscard]] bool conditions() const noexcept { return above || below || step; }
};
inline constexpr unsigned attribute_places = 6;

/** @brief The resources of a device that are in @p what, which may be one itself. */
template <typename Device> class resources_in {
public:
  resources_in(const Device &device RELOCO_LIFETIMEBOUND, const path &what) noexcept : device_(device), what_(what) {
    // Before all of them: the end of what is before `what`.
    if (what.depth() != 0) {
      const std::uint16_t last = what[what.depth() - 1];
      at_ = what.first(what.depth() - 1U);
      if (last != 0) {
        at_ = at_ / (last - 1U);
        while (at_.depth() < path::most) {
          at_ = at_ / 65535U;
        }
      }
    }
  }
  [[nodiscard]] bool next(path &p) noexcept {
    path after = at_;
    if (!device_.next(after) || !what_.contains(after)) {
      return false;
    }
    RELOCO_ASSERT(at_ < after, "lwm2m: next() of the device must give the first path after its argument");
    at_ = after;
    p = after;
    return true;
  }

private:
  const Device &device_;
  path what_;
  path at_{};
};
template <typename Device> [[nodiscard]] bool exists(const Device &device, const path &what) noexcept {
  path p;
  return resources_in<Device>(device, what).next(p);
}

/** @brief The number that @p text is, all of it. */
[[nodiscard]] inline optional<std::uint32_t> small_number(string_view text) noexcept {
  std::uint64_t v = 0;
  for (const char c : text) {
    v = v * 10U + static_cast<unsigned char>(c) - '0';
    if (c < '0' || c > '9' || v > 0xFFFFFFFFU) {
      return nullopt;
    }
  }
  return text.empty() ? optional<std::uint32_t>() : optional<std::uint32_t>(static_cast<std::uint32_t>(v));
}

} // namespace detail

/** @brief The device's side of LwM2M; see the file comment. It remembers @p Observations and the attributes of
 * @p Attributes paths. */
template <std::size_t Observations = 8, std::size_t Attributes = 8> class RELOCO_POINTER client {
  static_assert(Observations > 0 && Attributes > 0, "lwm2m::client: too small");

public:
  /** @brief @p random must not be guessed by others. @p work has to hold the longest content that the server reads:
   * it is sent in blocks if a message is too small for it. */
  client(const options &o RELOCO_LIFETIMEBOUND, std::uint64_t random,
         span<std::byte> work RELOCO_LIFETIMEBOUND) noexcept
      : options_(o), random_(random), work_(work), state_(o.bootstrap ? state::bootstrapping : state::registering),
        retry_(o.retry) {
    RELOCO_ASSERT(!o.endpoint.empty() && o.endpoint.size() <= 100, "lwm2m: a name of 1 to 100 bytes is needed");
    id_ = static_cast<std::uint16_t>(random_());
  }

  [[nodiscard]] lwm2m::state state() const noexcept { return state_; }
  /** @brief What the server said to the last registration, update or bootstrap request; nothing if it was silent. */
  [[nodiscard]] optional<coap::code> last_answer() const noexcept { return last_answer_; }

  /** @brief The value of @p what, or of something in it, is another one now. */
  void changed(const path &what) noexcept {
    for (observation &o : observations_) {
      o.dirty = o.dirty || (o.used && (o.what.contains(what) || what.contains(o.what)));
    }
  }
  /** @brief There are more or fewer objects or instances: the server gets the new list. */
  void objects_changed() noexcept { list_changed_ = true; }
  /** @brief After the server has written the lifetime (/1/0/1), or when the device wants another one: tells the server.
   */
  void set_lifetime(std::uint32_t seconds) noexcept {
    lifetime_changed_ = lifetime_changed_ || options_.lifetime != seconds;
    options_.lifetime = seconds;
  }
  /** @brief Tells the server that the device goes. Go on with `poll` and `handle` until the state is `stopped`. */
  void stop() noexcept {
    if (state_ == state::registered) {
      state_ = state::stopping;
      exchange_.what = purpose::none;
    } else if (state_ != state::stopping) {
      state_ = state::stopped;
      exchange_.what = purpose::none;
    }
  }
  /** @brief Registers from the beginning, such as with a new address, or after `stop`. */
  void restart() noexcept {
    state_ = options_.bootstrap ? state::bootstrapping : state::registering;
    exchange_.what = purpose::none;
    retry_ = options_.retry;
    asked_ = false;
  }

  /** @brief Writes what is to be sent now into @p out, and returns its size; 0 if there is nothing. Call it until then,
   * at `wake_at`, and after `changed` and the other functions. @p out should have 1152 bytes. */
  template <typename Device>
  [[nodiscard]] std::size_t poll(span<std::byte> out, const Device &device, instant now) noexcept {
    if (exchange_.what != purpose::none) {
      if (now < exchange_.until) {
        return notify(out, device, now, false);
      }
      if (exchange_.acknowledged || exchange_.sent > options_.retransmissions) {
        no_answer(now);
      } else {
        return send(out, device, now);
      }
    }
    if (state_ == state::waiting && now >= again_) {
      state_ = options_.bootstrap ? state::bootstrapping : state::registering;
      asked_ = false;
    }
    if (state_ == state::bootstrapping && asked_ && now >= again_) {
      wait_longer(now); // the server began, and did not end
    }
    const purpose what = state_ == state::registering                ? purpose::enter
                         : state_ == state::stopping                 ? purpose::leave
                         : state_ == state::bootstrapping && !asked_ ? purpose::bootstrap
                         : state_ == state::registered && (list_changed_ || lifetime_changed_ || now >= update_)
                             ? purpose::update
                             : purpose::none;
    if (what == purpose::none) {
      return notify(out, device, now, true);
    }
    begin(what);
    return send(out, device, now);
  }

  /** @brief When `poll` has something to do, if nothing comes before; a time that is over: now. Nothing: never. */
  [[nodiscard]] optional<instant> wake_at() const noexcept {
    optional<instant> first;
    auto at = [&first](instant t) noexcept { first = !first || t < *first ? t : *first; };
    const bool busy = exchange_.what != purpose::none;
    if (busy) {
      at(exchange_.until);
    } else if (state_ == state::waiting || (state_ == state::bootstrapping && asked_)) {
      at(again_);
    } else if (state_ == state::registered) {
      at(list_changed_ || lifetime_changed_ ? instant() : update_);
    } else if (state_ != state::stopped && state_ != state::bootstrapped) {
      at(instant());
    }
    if (state_ == state::registered) {
      for (const observation &o : observations_) {
        const auto t = due(o);
        if (t && !(busy && options_.confirm_notifications)) {
          at(*t);
        }
      }
    }
    return first;
  }

  /** @brief Reads @p datagram, which came from the server, and writes the answer into @p out; 0 if there is none. */
  template <typename Device>
  [[nodiscard]] std::size_t handle(span<const std::byte> datagram, span<std::byte> out, Device &device,
                                   instant now) noexcept {
    const auto parsed = coap::message::parse(datagram);
    if (!parsed) {
      return 0;
    }
    const coap::message &m = *parsed;
    const bool confirmable = m.type() == coap::type::confirmable;
    if (coap::is_request(m.code())) {
      return confirmable || m.type() == coap::type::non_confirmable ? answer(m, out, device, now) : 0;
    }
    if (m.code() == coap::code::empty) {
      if (m.type() == coap::type::acknowledgement) {
        acknowledged(m.id(), now);
      } else if (m.type() == coap::type::reset) {
        refused(m.id(), now);
      }
      return confirmable ? put_empty(out, coap::type::reset, m.id()) : 0; // "are you there?"
    }
    const bool expected = exchange_.what != purpose::none && exchange_.what != purpose::notify &&
                          m.token() == coap::token::of(exchange_.token) &&
                          (m.type() != coap::type::acknowledgement || m.id() == exchange_.id);
    if (expected) {
      answered(m, now);
    }
    return confirmable ? put_empty(out, expected ? coap::type::acknowledgement : coap::type::reset, m.id()) : 0;
  }

private:
  enum class purpose : std::uint8_t { none, enter, update, leave, bootstrap, notify };
  struct exchange {
    purpose what{purpose::none};
    bool acknowledged{false}; // the answer comes later
    bool with_list{false};    // of an update
    bool with_lifetime{false};
    std::uint16_t id{0};
    std::uint32_t token{0};
    unsigned sent{0};
    duration wait{};
    instant until{};
    std::size_t observation{0};
  };
  struct observation {
    bool used{false};
    bool dirty{false};
    path what{};
    coap::token token{};
    optional<coap::content_format> format{};
    std::uint32_t count{0};
    std::uint16_t id{0}; // of the last notification
    instant sent{};
    instant confirmed{};
    optional<std::int64_t> last{}; // the number that was sent, in millionths
  };
  /** @brief The answer to a request that must not be done twice. */
  struct done_request {
    bool used{false};
    std::uint16_t id{0};
    coap::code code{coap::code::empty};
    instant when{};
    path created{};
    optional<std::uint32_t> block{};
  };
  static constexpr std::size_t most_location = 64;
  static constexpr std::uint64_t exchange_lifetime = 247; // seconds: how long a message may still come again

  // ---- requests of our own ----

  [[nodiscard]] std::uint16_t next_id() noexcept { return ++id_; }
  void begin(purpose what) noexcept {
    exchange_ = {};
    exchange_.what = what;
    exchange_.id = next_id();
    exchange_.token = static_cast<std::uint32_t>(random_());
    exchange_.wait = first_wait();
    if (what == purpose::enter || what == purpose::update) { // what changes from now on is for the next one
      exchange_.with_list = std::exchange(list_changed_, false);
      exchange_.with_lifetime = std::exchange(lifetime_changed_, false);
    }
  }
  [[nodiscard]] duration first_wait() noexcept {
    const std::uint64_t ms = options_.acknowledge.as_millis();
    return duration::from_millis(saturating_sum(ms, uniform_below(random_, ms / 2U + 1U)));
  }
  /** @brief Sends the request again, or for the first time. */
  template <typename Device>
  [[nodiscard]] std::size_t send(span<std::byte> out, const Device &device, instant now) noexcept {
    ++exchange_.sent;
    exchange_.until = now.saturating_add(exchange_.wait);
    exchange_.wait = exchange_.wait.saturating_mul(2);
    if (exchange_.what == purpose::notify) {
      const std::size_t i = exchange_.observation;
      return observations_[i].used ? put_notification(out, device, i, coap::type::confirmable, exchange_.id) : 0U;
    }
    coap::message_writer w(out);
    const auto token = coap::token::of(exchange_.token);
    w.begin(coap::type::confirmable, exchange_.what == purpose::leave ? coap::code::remove : coap::code::post,
            exchange_.id, token);
    switch (exchange_.what) {
    case purpose::enter:
      w.uri_path("rd");
      w.content(coap::content_format::link_format);
      add_query(w, "ep=", options_.endpoint);
      add_query(w, "lt=", options_.lifetime);
      add_query(w, "lwm2m=", "1.1");
      add_query(w, "b=", options_.binding);
      if (options_.queue_mode) {
        w.add(coap::option::uri_query, string_view("Q"));
      }
      return finish_list(w, device);
    case purpose::bootstrap:
      w.uri_path("bs");
      add_query(w, "ep=", options_.endpoint);
      add_query(w, "pct=", std::uint32_t{112});
      return finish(w, 0);
    default: {
      string_view rest(location_.as_span().first(location_size_));
      while (!rest.empty()) { // each part after its length
        const auto n = static_cast<std::size_t>(static_cast<unsigned char>(rest[0]));
        w.add(coap::option::uri_path, rest.substr(1, n));
        rest = rest.substr(1U + n);
      }
      const bool updates = exchange_.what == purpose::update;
      if (updates && exchange_.with_list) {
        w.content(coap::content_format::link_format);
      }
      if (updates && exchange_.with_lifetime) {
        add_query(w, "lt=", options_.lifetime);
      }
      return updates && exchange_.with_list ? finish_list(w, device) : finish(w, 0);
    }
    }
  }
  /** @brief 0, and the reason in `last_answer`, if it does not fit. */
  [[nodiscard]] static std::size_t finish(coap::message_writer &w, optional<std::size_t> size) noexcept {
    const auto whole = size ? w.finish(*size) : reloco::unexpected(error::capacity_exceeded);
    RELOCO_ASSERT(whole.has_value(), "lwm2m: the buffer for messages is too small");
    return whole ? whole->size() : 0U;
  }
  template <typename Device>
  [[nodiscard]] static std::size_t finish_list(coap::message_writer &w, const Device &device) noexcept {
    const optional<std::size_t> size = put_list(w.payload_room(), device);
    return finish(w, size);
  }
  static void add_query(coap::message_writer &w, string_view name, string_view v) noexcept {
    array<std::byte, 128> room{};
    detail::text_writer t(room.as_span());
    t << name << v;
    const std::size_t size = t.size();
    w.add(coap::option::uri_query, span<const std::byte>(room.as_span().first(size)));
  }
  static void add_query(coap::message_writer &w, string_view name, std::uint32_t v) noexcept {
    array<std::byte, 32> room{};
    detail::text_writer t(room.as_span());
    (t << name).number(v);
    const std::size_t size = t.size();
    w.add(coap::option::uri_query, span<const std::byte>(room.as_span().first(size)));
  }
  /** @brief All objects and their instances: `</1/0>,</3/0>`. */
  template <typename Device>
  [[nodiscard]] static optional<std::size_t> put_list(span<std::byte> out, const Device &device) noexcept {
    detail::text_writer w(out);
    w << "</>;rt=\"oma.lwm2m\";ct=112";
    path last;
    detail::resources_in<Device> all(device, path());
    for (path p; all.next(p);) {
      const path one = p.first(2);
      if (one != last && one[0] != 0) { // not the Security object
        w << ",<" << one.text().view() << ">";
      }
      last = one;
    }
    return w.ok() ? optional<std::size_t>(w.size()) : optional<std::size_t>();
  }

  void acknowledged(std::uint16_t id, instant now) noexcept {
    if (exchange_.what == purpose::none || id != exchange_.id) {
      return;
    }
    if (exchange_.what == purpose::notify) {
      observations_[exchange_.observation].confirmed = now;
      exchange_.what = purpose::none;
      return;
    }
    exchange_.acknowledged = true;
    exchange_.until = now.saturating_add(duration::from_secs(exchange_lifetime));
  }
  /** @brief The server does not know what message @p id is about. */
  void refused(std::uint16_t id, instant now) noexcept {
    for (observation &o : observations_) {
      if (o.used && o.count != 0 && o.id == id) {
        o.used = false;
        if (exchange_.what == purpose::notify && exchange_.id == id) {
          exchange_.what = purpose::none;
        }
        return;
      }
    }
    if (exchange_.what != purpose::none && exchange_.id == id) {
      no_answer(now);
    }
  }
  void no_answer(instant now) noexcept {
    const purpose what = exchange_.what;
    exchange_.what = purpose::none;
    if (what == purpose::notify) {
      observations_[exchange_.observation].used = false;
      return;
    }
    last_answer_ = nullopt;
    if (what == purpose::leave) {
      state_ = state::stopped;
    } else if (what == purpose::update) {
      state_ = state::registering;
    } else {
      wait_longer(now);
    }
  }
  void wait_longer(instant now) noexcept {
    state_ = state::waiting;
    again_ = now.saturating_add(retry_);
    retry_ = std::min(retry_.saturating_mul(2), duration::from_hours(24));
  }
  void answered(const coap::message &m, instant now) noexcept {
    const purpose what = exchange_.what;
    exchange_.what = purpose::none;
    last_answer_ = m.code();
    const bool good = coap::is_success(m.code());
    switch (what) {
    case purpose::enter:
      if (!good || !keep_location(m)) {
        wait_longer(now);
        return;
      }
      state_ = state::registered;
      for (observation &o : observations_) { // a new registration has none
        o.used = false;
      }
      break;
    case purpose::update:
      if (!good) {
        state_ = state::registering; // it has forgotten this device
        return;
      }
      break;
    case purpose::bootstrap:
      if (!good) {
        wait_longer(now);
        return;
      }
      asked_ = true;
      again_ = now.saturating_add(duration::from_secs(exchange_lifetime));
      return;
    default:
      state_ = state::stopped;
      return;
    }
    retry_ = options_.retry;
    // Early enough that all attempts fit into the lifetime, if it is long enough for that.
    const std::uint64_t life = options_.lifetime;
    update_ = now.saturating_add(duration::from_secs(life > 200 ? life - 100U : life / 2U));
  }
  [[nodiscard]] bool keep_location(const coap::message &m) noexcept {
    location_size_ = 0;
    coap::option_reader all = m.options();
    for (;;) {
      const auto o = all.next();
      if (!o || !o->has_value()) {
        return location_size_ != 0;
      }
      if ((*o)->number != coap::option::location_path) {
        continue;
      }
      const string_view part = (*o)->text();
      if (part.size() + 1U > location_.size() - location_size_) {
        return false;
      }
      location_[location_size_++] = static_cast<char>(static_cast<unsigned char>(part.size()));
      location_.as_span().subspan(location_size_, part.size()).copy_from(span<const char>(part));
      location_size_ += part.size();
    }
  }

  // ---- notifications ----

  /** @brief What holds for @p what: of the resource, or else of its instance, or else of its object. */
  [[nodiscard]] detail::attributes attributes_of(const path &what) const noexcept {
    detail::attributes all;
    for (std::size_t depth = 1; depth <= what.depth(); ++depth) {
      for (const detail::attributes &a : attributes_) {
        if (a.used && a.where == what.first(depth)) {
          all.least = a.least ? a.least : all.least;
          all.most = a.most ? a.most : all.most;
          all.above = a.above;
          all.below = a.below;
          all.step = a.step;
        }
      }
    }
    return all;
  }
  [[nodiscard]] optional<instant> due(const observation &o) const noexcept {
    if (!o.used) {
      return nullopt;
    }
    const detail::attributes a = attributes_of(o.what);
    const std::uint32_t least = a.least.value_or(options_.least_period);
    const std::uint32_t most = a.most.value_or(options_.most_period);
    if (o.dirty) {
      return o.sent.saturating_add(duration::from_secs(least));
    }
    if (most != 0 && most >= least) {
      return o.sent.saturating_add(duration::from_secs(most));
    }
    return nullopt;
  }
  /** @brief Whether the new number is one that the observer wants to hear of. */
  template <typename Device> [[nodiscard]] bool matters(const observation &o, const Device &device) const noexcept {
    const detail::attributes a = attributes_of(o.what);
    if (!a.conditions() || !o.last) {
      return true;
    }
    const auto v = device.get(o.what).as_decimal(detail::attribute_places);
    if (!v) {
      return true;
    }
    const auto crossed = [&](const optional<std::int64_t> &line) noexcept {
      return line && ((*v > *line) != (*o.last > *line) || (*v < *line) != (*o.last < *line));
    };
    const std::uint64_t apart = *v > *o.last ? static_cast<std::uint64_t>(*v) - static_cast<std::uint64_t>(*o.last)
                                             : static_cast<std::uint64_t>(*o.last) - static_cast<std::uint64_t>(*v);
    return crossed(a.above) || crossed(a.below) || (a.step && apart >= static_cast<std::uint64_t>(*a.step));
  }
  /** @brief The first notification whose time has come. Without @p may_confirm, only one that needs no answer. */
  template <typename Device>
  [[nodiscard]] std::size_t notify(span<std::byte> out, const Device &device, instant now, bool may_confirm) noexcept {
    if (state_ != state::registered) {
      return 0;
    }
    for (std::size_t i = 0; i < Observations; ++i) {
      const auto t = due(observations_[i]);
      if (!t || now < *t) {
        continue;
      }
      if (observations_[i].dirty && !matters(observations_[i], device)) {
        observations_[i].dirty = false;
        const auto later = due(observations_[i]);
        if (!later || now < *later) {
          continue;
        }
      }
      if (options_.confirm_notifications && !may_confirm) {
        continue;
      }
      const bool confirm = may_confirm && (options_.confirm_notifications ||
                                           now >= observations_[i].confirmed.saturating_add(duration::from_hours(1)));
      if (confirm) {
        begin(purpose::notify);
        exchange_.observation = i;
      }
      const std::uint16_t id = confirm ? exchange_.id : next_id();
      observation &o = observations_[i];
      o.dirty = false;
      o.sent = now;
      ++o.count;
      o.id = id;
      return confirm ? send(out, device, now) : put_notification(out, device, i, coap::type::non_confirmable, id);
    }
    return 0;
  }
  template <typename Device>
  [[nodiscard]] std::size_t put_notification(span<std::byte> out, const Device &device, std::size_t i, coap::type type,
                                             std::uint16_t id) noexcept {
    const path what = observations_[i].what;
    const auto format = observations_[i].format;
    const content c = read(device, what, format);
    observation &o = observations_[i];
    if (c.code != coap::code::content) {
      o.used = false; // it is gone
      coap::message_writer w(out);
      w.begin(type, c.code, id, o.token);
      return finish(w, 0);
    }
    remember(o, device);
    const coap::token token = o.token;
    const std::uint32_t count = o.count & 0xFFFFFFU;
    return put_content(out, type, id, token, c, nullopt, count);
  }
  template <typename Device> static void remember(observation &o, const Device &device) noexcept {
    o.last = nullopt;
    if (o.what.depth() >= 3) {
      const auto v = device.get(o.what).as_decimal(detail::attribute_places);
      o.last = v ? optional<std::int64_t>(*v) : optional<std::int64_t>();
    }
  }

  // ---- requests of the server ----

  /** @brief What a read gives: the first `size` bytes of `work_`. */
  struct content {
    coap::code code{coap::code::content};
    coap::content_format format{coap::content_format::text};
    std::size_t size{0};
  };
  [[nodiscard]] static std::size_t put_empty(span<std::byte> out, coap::type t, std::uint16_t id) noexcept {
    const auto bytes = coap::empty_message(t, id);
    if (out.size() < bytes.size()) {
      return 0;
    }
    out.first(bytes.size()).copy_from(bytes.as_span());
    return bytes.size();
  }

  template <typename Device>
  [[nodiscard]] std::size_t answer(const coap::message &m, span<std::byte> out, Device &device, instant now) noexcept {
    const bool confirmed = m.type() == coap::type::confirmable;
    const coap::type type = confirmed ? coap::type::acknowledgement : coap::type::non_confirmable;
    const std::uint16_t id = confirmed ? m.id() : next_id();
    const auto respond = [&](coap::code code) noexcept {
      coap::message_writer w(out);
      w.begin(type, code, id, m.token());
      return finish(w, 0);
    };
    if (m.has_unknown_critical()) {
      return respond(coap::code::bad_option);
    }
    const bool bootstraps = state_ == state::bootstrapping;
    if (!bootstraps && state_ != state::registered && state_ != state::registering) {
      return respond(coap::code::unauthorized);
    }
    if (m.code() != coap::code::get && m.code() != coap::code::fetch) {
      return change(m, out, type, id, device, now);
    }
    const auto what = target(m);
    if (!what) {
      return respond(coap::code::not_found);
    }
    const auto accept = m.find_number(coap::option::accept);
    const optional<coap::content_format> format =
        accept ? optional<coap::content_format>(static_cast<coap::content_format>(*accept)) : nullopt;
    if (what->depth() != 0 && (*what)[0] == 0 && !bootstraps) {
      return respond(coap::code::unauthorized);
    }
    content c;
    if (m.code() == coap::code::fetch) {
      c = read_composite(m, device, format);
    } else if (format && *format == coap::content_format::link_format) {
      c = discover(device, *what);
    } else if (what->depth() == 0) {
      return respond(coap::code::method_not_allowed);
    } else {
      c = read(device, *what, format);
    }
    if (c.code != coap::code::content) {
      return respond(c.code);
    }
    optional<std::uint32_t> count;
    const auto observe = m.code() == coap::code::get ? m.find_number(coap::option::observe) : nullopt;
    if (observe && c.format != coap::content_format::link_format) {
      count = observe_or_not(*observe, m.token(), *what, format, device, now);
    }
    return put_content(out, type, id, m.token(), c, m.find_block(coap::option::block2), count);
  }

  /** @brief The path in a request; nothing if it cannot be one of ours. */
  [[nodiscard]] static optional<path> target(const coap::message &m) noexcept {
    path p;
    coap::option_reader all = m.options();
    for (;;) {
      const auto o = all.next();
      if (!o || !o->has_value()) {
        return p;
      }
      if ((*o)->number == coap::option::uri_path) {
        const auto n = detail::small_number((*o)->text());
        if ((*o)->text().empty()) {
          continue;
        }
        if (!n || *n >= 65535 || p.depth() == path::most) {
          return nullopt;
        }
        p = p / *n;
      }
    }
  }

  /** @brief Puts @p c into a message, or that block of it for which the server asks. */
  [[nodiscard]] std::size_t put_content(span<std::byte> out, coap::type type, std::uint16_t id,
                                        const coap::token &token, const content &c,
                                        const optional<coap::block_option> &asked,
                                        const optional<std::uint32_t> &observe) const noexcept {
    const span<const std::byte> all = work_.first(c.size);
    // The largest block that fits, with 40 bytes for what is before it, and not larger than asked for.
    std::uint8_t exponent = asked ? asked->exponent : std::uint8_t{6};
    while (exponent > 0 && (std::size_t{16} << exponent) + 40U > out.size()) {
      --exponent;
    }
    const std::size_t block = std::size_t{16} << exponent;
    const std::uint64_t from = asked ? asked->offset() : 0;
    coap::message_writer w(out);
    if (from != 0 && from >= all.size()) {
      w.begin(type, coap::code::bad_request, id, token);
      return finish(w, 0);
    }
    const auto start = static_cast<std::size_t>(from);
    const bool in_blocks = all.size() > block || start != 0;
    w.begin(type, c.code, id, token);
    if (in_blocks) {
      std::uint32_t tag = 2166136261U; // so that the blocks of two versions are not put together
      for (const std::byte b : all) {
        tag = (tag ^ std::to_integer<std::uint32_t>(b)) * 16777619U;
      }
      w.add(coap::option::etag, coap::token::of(tag).bytes());
    }
    if (observe) {
      w.observe(*observe);
    }
    w.content(c.format);
    span<const std::byte> part = all;
    if (in_blocks) {
      part = all.subspan(start, std::min(block, all.size() - start));
      coap::block_option b;
      b.number = static_cast<std::uint32_t>(start / block);
      b.more = part.size() < all.size() - start;
      b.exponent = exponent;
      w.block2(b);
    }
    const auto whole = w.finish(part);
    RELOCO_ASSERT(whole.has_value(), "lwm2m: the buffer for messages is too small");
    return whole ? whole->size() : 0U;
  }

  [[nodiscard]] static coap::code code_of(error e) noexcept {
    return e == error::unsupported_operation ? coap::code::not_acceptable : coap::code::internal_server_error;
  }
  /** @brief Reads @p what into `work_`. */
  template <typename Device>
  [[nodiscard]] content read(const Device &device, const path &what,
                             const optional<coap::content_format> &format) noexcept {
    content c;
    path p;
    if (!detail::resources_in<Device>(device, what).next(p)) {
      c.code = coap::code::not_found;
      return c;
    }
    const bool one = p == what && what.depth() >= 3;
    const value only = one ? device.get(what) : value::missing();
    if (one && only.is_missing()) {
      c.code = coap::code::method_not_allowed;
      return c;
    }
    c.format = format                      ? *format
               : !one                      ? coap::content_format::lwm2m_tlv
               : only.type == kind::opaque ? coap::content_format::octet_stream
                                           : coap::content_format::text;
    if (!one && !content_writer::holds_many(c.format)) {
      c.code = coap::code::not_acceptable;
      return c;
    }
    content_writer w(work_, c.format, what);
    if (one) {
      w.add(what, only);
    } else {
      add_all(w, device, what);
    }
    const auto size = w.finish();
    c.code = size ? coap::code::content : code_of(size.error());
    c.size = size.value_or(0);
    return c;
  }
  template <typename Device>
  static std::size_t add_all(content_writer &w, const Device &device, const path &what) noexcept {
    std::size_t count = 0;
    detail::resources_in<Device> all(device, what);
    for (path p; all.next(p);) {
      if (p.depth() < 3 || p[0] == 0) {
        continue;
      }
      if (const value v = device.get(p); !v.is_missing()) {
        w.add(p, v);
        ++count;
      }
    }
    return count;
  }
  /** @brief Reads the paths that the payload names, each on its own. */
  template <typename Device>
  [[nodiscard]] content read_composite(const coap::message &m, const Device &device,
                                       const optional<coap::content_format> &format) noexcept {
    content c;
    const auto sent = static_cast<coap::content_format>(m.find_number(coap::option::content_format).value_or(0));
    c.format = format.value_or(sent);
    const bool senml = c.format == coap::content_format::senml_cbor || c.format == coap::content_format::senml_json;
    if (!senml || (sent != coap::content_format::senml_cbor && sent != coap::content_format::senml_json)) {
      c.code = senml ? coap::code::unsupported_content_format : coap::code::not_acceptable;
      return c;
    }
    content_writer w(work_, c.format, path());
    array<std::byte, 32> scratch{};
    const coap::code read = read_content(sent, path(), m.payload(), scratch.as_span(),
                                         [&w, &device](const path &p, const value &) noexcept {
                                           if (p.depth() != 0 && p[0] == 0) {
                                             return coap::code::unauthorized;
                                           }
                                           (void)add_all(w, device, p); // what is not there is left out
                                           return coap::code::changed;
                                         });
    if (read != coap::code::changed) {
      c.code = read;
      return c;
    }
    const auto size = w.finish();
    c.code = size ? coap::code::content : code_of(size.error());
    c.size = size.value_or(0);
    return c;
  }

  static void put_attributes(detail::text_writer &w, const detail::attributes &a) noexcept {
    if (a.least) {
      (w << ";pmin=").number(*a.least);
    }
    if (a.most) {
      (w << ";pmax=").number(*a.most);
    }
    if (a.above) {
      (w << ";gt=").number(*a.above, detail::attribute_places);
    }
    if (a.below) {
      (w << ";lt=").number(*a.below, detail::attribute_places);
    }
    if (a.step) {
      (w << ";st=").number(*a.step, detail::attribute_places);
    }
  }
  void put_link(detail::text_writer &w, const path &p) const noexcept {
    w << (w.size() == 0 ? "<" : ",<") << p.text().view() << ">";
    for (const detail::attributes &a : attributes_) {
      if (a.used && a.where == p) {
        put_attributes(w, a);
      }
    }
  }
  /** @brief The names in @p what, with the attributes that the server gave them. */
  template <typename Device> [[nodiscard]] content discover(const Device &device, const path &what) noexcept {
    content c;
    c.format = coap::content_format::link_format;
    if (what.depth() > 3 || (what.depth() == 0 && state_ != state::bootstrapping)) {
      c.code = coap::code::method_not_allowed;
      return c;
    }
    detail::text_writer w(work_);
    if (what.depth() == 0) {
      w << "</>;lwm2m=1.1";
    }
    detail::resources_in<Device> all(device, what);
    path last;
    bool any = false;
    for (path p; all.next(p);) {
      const std::size_t deepest = what.depth() == 0 ? 2 : 3;
      for (std::size_t depth = std::max<std::size_t>(what.depth(), 1); depth <= std::min(p.depth(), deepest); ++depth) {
        if (!any || !last.first(depth).contains(p) || last.depth() < depth) {
          put_link(w, p.first(depth));
        }
      }
      last = p;
      any = true;
    }
    if (what.depth() != 0 && !any) {
      c.code = coap::code::not_found;
      return c;
    }
    c.code = w.ok() ? coap::code::content : coap::code::internal_server_error;
    c.size = w.size();
    return c;
  }

  /** @brief The count for the answer, if @p what is observed from now on. */
  template <typename Device>
  [[nodiscard]] optional<std::uint32_t> observe_or_not(std::uint32_t how, const coap::token &token, const path &what,
                                                       const optional<coap::content_format> &format,
                                                       const Device &device, instant now) noexcept {
    optional<std::size_t> to;
    for (std::size_t i = 0; i < Observations; ++i) {
      observation &o = observations_[i];
      if (o.used && (o.token == token || o.what == what)) {
        o.used = false;
        if (exchange_.what == purpose::notify && exchange_.observation == i) {
          exchange_.what = purpose::none;
        }
      }
      to = !o.used && !to ? optional<std::size_t>(i) : to;
    }
    if (how != 0 || !to || state_ == state::bootstrapping) {
      return nullopt; // read, and not observed
    }
    observation &o = observations_[*to];
    o = {};
    o.used = true;
    o.what = what;
    o.token = token;
    o.format = format;
    o.sent = now;
    o.confirmed = now;
    remember(o, device);
    return 0U;
  }

  // ---- what changes something ----

  template <typename Device>
  [[nodiscard]] std::size_t change(const coap::message &m, span<std::byte> out, coap::type type, std::uint16_t id,
                                   Device &device, instant now) noexcept {
    const bool confirmed = m.type() == coap::type::confirmable;
    for (const done_request &d : done_) {
      if (d.used && d.id == m.id() && now < d.when.saturating_add(duration::from_secs(exchange_lifetime))) {
        return confirmed ? put_done(out, type, id, m.token(), d) : 0U;
      }
    }
    done_request d;
    d.used = true;
    d.id = m.id();
    d.when = now;
    d.code = perform(m, device, d);
    done_[next_done_] = d;
    next_done_ = (next_done_ + 1U) % done_.size();
    return put_done(out, type, id, m.token(), d);
  }
  [[nodiscard]] static std::size_t put_done(span<std::byte> out, coap::type type, std::uint16_t id,
                                            const coap::token &token, const done_request &d) noexcept {
    coap::message_writer w(out);
    w.begin(type, d.code, id, token);
    const path_text created = d.created.text();
    for (string_view rest = d.created.depth() == 0 ? string_view() : created.view(); !rest.empty();) {
      rest = rest.substr(1);
      const std::size_t n = std::min(rest.find('/'), rest.size());
      w.add(coap::option::location_path, rest.substr(0, n));
      rest = rest.substr(n);
    }
    if (d.block) {
      w.add_number(coap::option::block1, *d.block);
    }
    return finish(w, 0);
  }

  template <typename Device>
  [[nodiscard]] coap::code perform(const coap::message &m, Device &device, done_request &d) noexcept {
    const bool bootstraps = state_ == state::bootstrapping;
    if (m.code() == coap::code::post && m.path_is("bs")) {
      if (!bootstraps) {
        return coap::code::method_not_allowed;
      }
      state_ = state::bootstrapped;
      exchange_.what = purpose::none;
      return coap::code::changed;
    }
    const auto to = target(m);
    if (!to) {
      return coap::code::not_found;
    }
    const path what = *to;
    if (what.depth() != 0 && what[0] == 0 && !bootstraps) {
      return coap::code::unauthorized;
    }
    const auto number = m.find_number(coap::option::content_format);
    const auto format = static_cast<coap::content_format>(number.value_or(0));
    if (const auto block = m.find_block(coap::option::block1); block && (block->number != 0 || block->more)) {
      d.block = block->encode();
      return write_part(m, device, what, format, *block);
    }
    switch (m.code()) {
    case coap::code::put:
      if (!number && m.payload().empty() && m.find(coap::option::uri_query)) {
        return write_attributes(m, device, what);
      }
      return what.depth() == 0 || (what.depth() == 1 && !bootstraps)
                 ? coap::code::method_not_allowed
                 : write(device, what, format, m.payload(), true, bootstraps);
    case coap::code::post:
      switch (what.depth()) {
      case 1:
        return create(device, what, format, m.payload(), d);
      case 2:
        return write(device, what, format, m.payload(), false, false);
      case 3:
        if (number && format != coap::content_format::text) { // some instances of a resource
          return write(device, what, format, m.payload(), false, false);
        }
        return execute(device, what, m.payload());
      default:
        return coap::code::method_not_allowed;
      }
    case coap::code::ipatch:
      if (what.depth() != 0) {
        return coap::code::method_not_allowed;
      }
      return format == coap::content_format::senml_cbor || format == coap::content_format::senml_json
                 ? write(device, path(), format, m.payload(), false, false)
                 : coap::code::unsupported_content_format;
    case coap::code::remove:
      if constexpr (detail::can_remove<Device>::value) {
        if (!bootstraps && what.depth() != 2 && what.depth() != 4) {
          return coap::code::method_not_allowed;
        }
        if (what.depth() != 0 && !detail::exists(device, what)) {
          return coap::code::not_found;
        }
        const coap::code c = device.remove(what);
        if (c != coap::code::changed) {
          return c;
        }
        for (detail::attributes &a : attributes_) {
          a.used = a.used && !what.contains(a.where);
        }
        list_changed_ = list_changed_ || what.depth() <= 2;
        changed(what);
        return coap::code::deleted;
      } else {
        return coap::code::method_not_allowed;
      }
    default:
      return coap::code::method_not_allowed;
    }
  }

  template <typename Device>
  [[nodiscard]] static coap::code execute(Device &device, const path &what, span<const std::byte> payload) noexcept {
    if (!detail::exists(device, what)) {
      return coap::code::not_found;
    }
    const string_view arguments(payload.as_chars());
    if (!arguments.is_valid_utf8()) {
      return coap::code::bad_request;
    }
    if constexpr (detail::can_execute<Device>::value) {
      return device.execute(what, arguments);
    } else {
      return coap::code::method_not_allowed;
    }
  }

  /** @brief Sets what @p in has. With @p make, instances that are not there are created. */
  template <typename Device>
  [[nodiscard]] coap::code write(Device &device, const path &what, coap::content_format format,
                                 span<const std::byte> in, bool replaces, bool make) noexcept {
    if constexpr (detail::can_set<Device>::value) {
      if (!make && what.depth() != 0 && !detail::exists(device, what)) {
        return coap::code::not_found;
      }
      auto each = [&](bool commit) noexcept {
        return read_content(format, what, in, work_, [&](const path &p, const value &v) noexcept {
          if (!what.contains(p) || p.depth() < 3 || v.is_missing()) {
            return coap::code::bad_request;
          }
          if (p[0] == 0 && state_ != state::bootstrapping) {
            return coap::code::unauthorized;
          }
          if (!commit && !detail::exists(device, p.first(2))) {
            if constexpr (detail::can_create<Device>::value) {
              if (const coap::code c = make ? device.create(p.first(2)) : coap::code::not_found;
                  c != coap::code::changed) {
                return c;
              }
              list_changed_ = true;
            } else {
              return coap::code::not_found;
            }
          }
          const coap::code c = device.set(p, v, commit);
          if (commit && c == coap::code::changed) {
            changed(p);
          }
          return c;
        });
      };
      if (const coap::code c = each(false); c != coap::code::changed) {
        return c;
      }
      if constexpr (detail::can_clear<Device>::value) {
        if (replaces) {
          device.clear(what);
        }
      } else {
        (void)replaces;
      }
      return each(true);
    } else {
      return coap::code::method_not_allowed;
    }
  }

  template <typename Device>
  [[nodiscard]] coap::code create(Device &device, const path &object, coap::content_format format,
                                  span<const std::byte> in, done_request &d) noexcept {
    if constexpr (detail::can_create<Device>::value && detail::can_set<Device>::value) {
      // The server may leave the number of the instance to the device: then the content has only resources.
      if (format != coap::content_format::lwm2m_tlv || (!in.empty() && (in[0] & std::byte{0xC0}) == std::byte{})) {
        optional<path> made;
        bool several = false;
        const coap::code found = read_content(format, object, in, work_, [&](const path &p, const value &) noexcept {
          if (!object.contains(p) || p.depth() < 3) {
            return coap::code::bad_request;
          }
          several = several || (made && *made != p.first(2));
          made = p.first(2);
          return coap::code::changed;
        });
        if (found != coap::code::changed || !made || several) {
          return found != coap::code::changed ? found : coap::code::bad_request;
        }
        return detail::exists(device, *made) ? coap::code::bad_request
                                             : create_as(device, *made, object, format, in, d);
      }
      unsigned id = 0;
      while (id < 65535 && detail::exists(device, object / id)) {
        ++id;
      }
      return id == 65535 ? coap::code::bad_request : create_as(device, object / id, object / id, format, in, d);
    } else {
      return coap::code::method_not_allowed;
    }
  }
  template <typename Device>
  [[nodiscard]] coap::code create_as(Device &device, const path &instance, const path &base,
                                     coap::content_format format, span<const std::byte> in, done_request &d) noexcept {
    if (const coap::code c = device.create(instance); c != coap::code::changed) {
      return c;
    }
    auto each = [&](bool commit) noexcept {
      return read_content(format, base, in, work_, [&](const path &p, const value &v) noexcept {
        return v.is_missing() ? coap::code::bad_request : device.set(p, v, commit);
      });
    };
    coap::code c = each(false);
    c = c == coap::code::changed ? each(true) : c;
    if (c != coap::code::changed) {
      if constexpr (detail::can_remove<Device>::value) {
        (void)device.remove(instance);
      }
      return c;
    }
    d.created = instance;
    list_changed_ = true;
    changed(instance);
    return coap::code::created;
  }

  /** @brief One block of something long. */
  template <typename Device>
  [[nodiscard]] coap::code write_part(const coap::message &m, Device &device, const path &what,
                                      coap::content_format format, const coap::block_option &block) noexcept {
    if constexpr (detail::can_set_part<Device>::value) {
      if (what.depth() < 3 || m.code() != coap::code::put ||
          (format != coap::content_format::octet_stream && format != coap::content_format::text)) {
        return coap::code::request_entity_too_large;
      }
      if (!detail::exists(device, what)) {
        return coap::code::not_found;
      }
      if (block.number == 0) {
        upload_ = what;
        upload_at_ = 0;
      }
      if (upload_.depth() == 0 || upload_ != what || upload_at_ != block.offset() ||
          (block.more && m.payload().size() != block.size())) {
        return coap::code::request_entity_incomplete;
      }
      const coap::code c = device.set_part(what, upload_at_, m.payload(), !block.more);
      if (c != coap::code::changed || !block.more) {
        upload_ = path();
        if (c == coap::code::changed) {
          changed(what);
        }
        return c;
      }
      upload_at_ += m.payload().size();
      return coap::code::continue_;
    } else {
      return coap::code::request_entity_too_large;
    }
  }

  template <typename Device>
  [[nodiscard]] coap::code write_attributes(const coap::message &m, const Device &device, const path &what) noexcept {
    if (what.depth() == 0 || !detail::exists(device, what)) {
      return coap::code::not_found;
    }
    optional<std::size_t> to;
    for (std::size_t i = 0; i < Attributes; ++i) {
      if (attributes_[i].used && attributes_[i].where == what) {
        to = i;
        break;
      }
      to = !attributes_[i].used && !to ? optional<std::size_t>(i) : to;
    }
    if (!to) {
      return coap::code::internal_server_error;
    }
    detail::attributes a = attributes_[*to].used ? attributes_[*to] : detail::attributes();
    coap::option_reader all = m.options();
    for (;;) {
      const auto o = all.next();
      if (!o || !o->has_value()) {
        break;
      }
      if ((*o)->number != coap::option::uri_query) {
        continue;
      }
      const string_view text = (*o)->text();
      const std::size_t equals = text.find('=');
      const string_view name = text.substr(0, std::min(equals, text.size()));
      const bool unset = equals == string_view::npos; // "pmin" alone takes it away
      const string_view v = unset ? string_view() : text.substr(equals).substr(1);
      if (name == "pmin" || name == "pmax") {
        const auto seconds = detail::small_number(v);
        if (!unset && !seconds) {
          return coap::code::bad_request;
        }
        (name == "pmin" ? a.least : a.most) = seconds;
      } else if ((name == "gt" || name == "lt" || name == "st") && what.depth() >= 3) {
        const auto number = value{kind::plain, 0, 0, v.as_bytes()}.as_decimal(detail::attribute_places);
        if (!unset && (!number || (name == "st" && *number < 0))) {
          return coap::code::bad_request;
        }
        (name == "gt"   ? a.above
         : name == "lt" ? a.below
                        : a.step) = unset ? optional<std::int64_t>() : optional<std::int64_t>(*number);
      } else {
        return coap::code::bad_request;
      }
    }
    a.where = what;
    a.used = !a.empty();
    attributes_[*to] = a;
    return coap::code::changed;
  }

  options options_;
  xoshiro256ss random_;
  span<std::byte> work_;
  lwm2m::state state_;
  optional<coap::code> last_answer_{};
  exchange exchange_{};
  std::uint16_t id_{0};
  bool list_changed_{false};
  bool lifetime_changed_{false};
  bool asked_{false}; // the bootstrap server, which has said that it will write
  instant update_{};
  instant again_{};
  duration retry_;
  array<char, most_location> location_{};
  std::size_t location_size_{0};
  array<observation, Observations> observations_{};
  array<detail::attributes, Attributes> attributes_{};
  array<done_request, 4> done_{};
  std::size_t next_done_{0};
  path upload_{}; // what comes in blocks; "/": nothing
  std::uint64_t upload_at_{0};
};

} // namespace reloco::lwm2m
