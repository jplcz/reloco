// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file network_sim.hpp
 * @brief A network that exists only in a test: datagrams between numbered nodes are delayed, lost, doubled, damaged and
 * overtake each other, and links are cut and come back. The same seed gives the same network, so a test that fails
 * once fails again.
 *
 * It has no clock and no sockets: you say what time it is. So it fits protocols without I/O (`quic.hpp`, `raft.hpp`,
 * `coap.hpp`) directly. `io/network_sim.hpp` has sockets and streams on it for code that runs on a reactor.
 *
 * @code
 * reloco::network_sim net(seed);
 * auto ok = net.open(3, alloc);                                  // three nodes: 0, 1 and 2
 * reloco::network_conditions bad;
 * bad.delay = duration::from_millis(40);
 * bad.jitter = duration::from_millis(30);
 * bad.lost = 100;                                                // of 1000
 * net.set_conditions(bad);
 *
 * ok = net.send(0, 1, datagram, now);                            // it is not said if it will arrive
 * now = *net.due();                                              // when the next one does
 * while (auto got = net.receive(1, now, room)) { ... }           // optional<arrival>
 * net.cut(0, 1);                                                 // until net.heal(0, 1)
 * @endcode
 *
 * For tests; nothing in it is made for speed.
 */

#include "allocator.hpp"
#include "array.hpp"
#include "duration.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "instant.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "random.hpp"
#include "span.hpp"
#include "vector.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace reloco {

/** @brief What happens to datagrams from one node to another. How likely something is, is of 1000. */
struct network_conditions {
  duration delay{duration::from_millis(10)}; ///< How long each takes at least.
  duration jitter{};                         ///< Up to so much more, at random: later ones may overtake.
  std::uint32_t lost{0};
  std::uint32_t doubled{0};         ///< Arrives twice, each with a delay of its own.
  std::uint32_t damaged{0};         ///< Arrives with a bit changed, which UDP's checksum would notice mostly.
  std::uint64_t bytes_per_second{}; ///< They wait for each other if there are more; 0 is no limit.
  duration longest_queue{duration::from_millis(200)}; ///< Those that would wait longer for that are lost.
  std::size_t largest{1500};                          ///< Larger ones are lost.
  bool in_order{false};                               ///< None overtakes another.
};

/** @brief What became of the datagrams so far. */
struct network_counts {
  std::uint64_t sent{0};
  std::uint64_t arrived{0}; ///< Those received; doubled ones count twice.
  std::uint64_t lost{0};    ///< For any reason.
  std::uint64_t doubled{0};
  std::uint64_t damaged{0};
};

namespace detail {
/** @brief How long @p size bytes take. */
[[nodiscard]] inline duration sending_time(std::size_t size, std::uint64_t bytes_per_second) noexcept {
  return duration::from_nanos(saturating_mul(std::uint64_t{size}, duration::nanos_per_sec) / bytes_per_second);
}
} // namespace detail

/** @brief See the file comment. */
class RELOCO_OWNER network_sim {
public:
  using node = std::uint32_t;
  static constexpr std::size_t max_nodes = 256;
  /** @brief A datagram that came: the beginning of the buffer. */
  struct arrival {
    node from{0};
    std::size_t size{0}; ///< What did not fit is lost.
  };

  explicit network_sim(std::uint64_t seed) noexcept : random_(seed) {}

  /** @brief Makes room for links between @p nodes nodes, and for @p on_the_way datagrams of up to @p largest bytes at
   * once; more are lost. The only allocation. Everything that was there is forgotten. */
  [[nodiscard]] result<void> open(std::size_t nodes, allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY_THIS,
                                  std::size_t on_the_way = 256, std::size_t largest = 1500) noexcept {
    if (nodes == 0 || nodes > max_nodes || on_the_way == 0 || largest == 0) {
      return reloco::unexpected(error::invalid_argument);
    }
    const auto bytes = checked_mul(on_the_way, largest);
    if (!bytes.has_value()) {
      return reloco::unexpected(error::integer_overflow);
    }
    auto links = vector<link>::try_allocate_sized(alloc, saturating_mul(nodes, nodes));
    auto flights = vector<flight>::try_allocate_sized(alloc, on_the_way);
    auto room = vector<std::byte>::try_allocate_sized(alloc, *bytes);
    if (!links || !flights || !room) {
      return reloco::unexpected(error::allocation_failed);
    }
    links_ = std::move(*links);
    flights_ = std::move(*flights);
    room_ = std::move(*room);
    nodes_ = nodes;
    largest_ = largest;
    counts_ = {};
    return {};
  }

  [[nodiscard]] std::size_t nodes() const noexcept { return nodes_; }
  [[nodiscard]] const network_counts &counts() const noexcept RELOCO_LIFETIMEBOUND { return counts_; }

  /** @brief From now on, for all links. */
  void set_conditions(const network_conditions &c) noexcept {
    for (link &l : links_) {
      l.conditions = c;
    }
  }
  /** @brief From now on, for what goes from @p from to @p to, and not for the way back. */
  void set_conditions(node from, node to, const network_conditions &c) noexcept {
    if (const auto at = link_at(from, to)) {
      links_[*at].conditions = c;
    }
  }

  /** @brief Nothing gets from @p a to @p b and back any more, nor what is on its way. */
  void cut(node a, node b) noexcept {
    set_cut(a, b, true);
    set_cut(b, a, true);
  }
  /** @brief Only from @p from to @p to. */
  void cut_one_way(node from, node to) noexcept { set_cut(from, to, true); }
  void heal(node a, node b) noexcept {
    set_cut(a, b, false);
    set_cut(b, a, false);
  }
  /** @brief Cuts @p n off from all others. */
  void isolate(node n) noexcept {
    for (node other = 0; other < nodes_; ++other) {
      if (other != n) {
        cut(n, other);
      }
    }
  }
  /** @brief All links are there again. */
  void heal() noexcept {
    for (link &l : links_) {
      l.is_cut = false;
    }
  }

  /** @brief Sends @p data, or loses it, which is not said. `out_of_bounds` if there is no such node. */
  [[nodiscard]] result<void> send(node from, node to, span<const std::byte> data, instant now) noexcept {
    const auto at = link_at(from, to);
    if (!at.has_value()) {
      return reloco::unexpected(error::out_of_bounds);
    }
    ++counts_.sent;
    const network_conditions c = links_[*at].conditions;
    // All of them are asked each time, so that one setting does not change what the others do.
    const bool is_lost = bernoulli(random_, c.lost, 1000);
    const bool is_doubled = bernoulli(random_, c.doubled, 1000);
    if (links_[*at].is_cut || is_lost || data.size() > c.largest || data.size() > largest_) {
      ++counts_.lost;
      return {};
    }
    instant leaves = now;
    if (c.bytes_per_second != 0) {
      const instant begins = std::max(now, links_[*at].free_at);
      if (begins.abs_diff(now) > c.longest_queue) {
        ++counts_.lost;
        return {};
      }
      leaves = begins + detail::sending_time(data.size(), c.bytes_per_second);
      links_[*at].free_at = leaves;
    }
    put(from, to, data, leaves, *at);
    if (is_doubled) {
      ++counts_.doubled;
      put(from, to, data, leaves, *at);
    }
    return {};
  }

  /** @brief When the next datagram arrives, or has arrived and was not received. */
  [[nodiscard]] optional<instant> due() const noexcept {
    return earliest([](const flight &) noexcept { return true; });
  }
  /** @brief The same for those to @p to. */
  [[nodiscard]] optional<instant> due(node to) const noexcept {
    return earliest([to](const flight &f) noexcept { return f.to == to; });
  }
  /** @brief When the next one arrives after @p now. */
  [[nodiscard]] optional<instant> due_after(instant now) const noexcept {
    return earliest([now](const flight &f) noexcept { return f.at > now; });
  }

  /** @brief Takes the first datagram that has arrived at @p to by @p now into @p out. */
  [[nodiscard]] optional<arrival> receive(node to, instant now, span<std::byte> out) noexcept {
    const auto i = first([to, now](const flight &f) noexcept { return f.to == to && f.at <= now; });
    if (!i.has_value()) {
      return nullopt;
    }
    flights_[*i].is_used = false;
    ++counts_.arrived;
    const std::size_t size = std::min(flights_[*i].size, out.size());
    out.first(size).copy_from(room_of(*i).first(size));
    return arrival{flights_[*i].from, size};
  }

private:
  struct link {
    network_conditions conditions{};
    instant free_at{};
    instant last_at{};
    bool is_cut{false};
  };
  struct flight {
    instant at{};
    std::uint64_t order{0};
    node from{0};
    node to{0};
    std::size_t size{0};
    bool is_used{false};
  };

  [[nodiscard]] optional<std::size_t> link_at(node from, node to) const noexcept {
    if (from >= nodes_ || to >= nodes_) {
      return nullopt;
    }
    return saturating_add(saturating_mul(std::size_t{from}, nodes_), std::size_t{to});
  }
  void set_cut(node from, node to, bool is_cut) noexcept {
    const auto at = link_at(from, to);
    if (!at.has_value()) {
      return;
    }
    links_[*at].is_cut = is_cut;
    for (flight &f : flights_) {
      if (is_cut && f.is_used && f.from == from && f.to == to) {
        f.is_used = false;
        ++counts_.lost;
      }
    }
  }

  [[nodiscard]] span<std::byte> room_of(std::size_t i) noexcept RELOCO_LIFETIMEBOUND {
    return span<std::byte>(room_).subspan(saturating_mul(i, largest_)).first(largest_);
  }

  void put(node from, node to, span<const std::byte> data, instant leaves, std::size_t on) noexcept {
    const network_conditions c = links_[on].conditions;
    const std::uint64_t more = c.jitter.is_zero() ? 0 : uniform_below(random_, c.jitter.as_nanos());
    instant at = leaves + c.delay + duration::from_nanos(more);
    if (c.in_order) {
      at = std::max(at, links_[on].last_at);
    }
    const bool is_damaged = bernoulli(random_, c.damaged, 1000) && !data.empty();
    for (std::size_t i = 0; i < flights_.size(); ++i) {
      if (flights_[i].is_used) {
        continue;
      }
      links_[on].last_at = at;
      flights_[i] = flight{at, ++order_, from, to, data.size(), true};
      room_of(i).first(data.size()).copy_from(data);
      if (is_damaged) {
        ++counts_.damaged;
        const auto where = static_cast<std::size_t>(uniform_below(random_, data.size()));
        const auto bit = static_cast<unsigned>(uniform_below(random_, 8));
        room_of(i)[where] ^= std::byte{1} << bit;
      }
      return;
    }
    ++counts_.lost;
  }

  /** @brief The one that arrives first of those that @p is_wanted says. */
  template <typename F> [[nodiscard]] optional<std::size_t> first(F is_wanted) const noexcept {
    optional<std::size_t> best;
    for (std::size_t i = 0; i < flights_.size(); ++i) {
      const flight &f = flights_[i];
      if (!f.is_used || !is_wanted(f)) {
        continue;
      }
      if (!best.has_value() || f.at < flights_[*best].at ||
          (f.at == flights_[*best].at && f.order < flights_[*best].order)) {
        best = i;
      }
    }
    return best;
  }
  template <typename F> [[nodiscard]] optional<instant> earliest(F is_wanted) const noexcept {
    const auto i = first(is_wanted);
    return i.has_value() ? optional<instant>(flights_[*i].at) : nullopt;
  }

  xoshiro256ss random_;
  std::size_t nodes_{0};
  std::size_t largest_{0};
  std::uint64_t order_{0};
  network_counts counts_{};
  vector<link> links_{};
  vector<flight> flights_{};
  vector<std::byte> room_{};
};

} // namespace reloco
