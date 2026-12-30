// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file prefix_table.hpp
 * @brief Values for prefixes of addresses, of which the longest that fits is found: `prefix_table` and, without
 * allocating, `inline_prefix_table`. For routes, and rules about who may do what.
 *
 * @code
 * reloco::prefix_table<net::ipv4_address, hop> routes;
 * (void)routes.try_insert(net::ipv4_address(0, 0, 0, 0), 0, uplink);       // what fits all
 * (void)routes.try_insert(net::ipv4_address(10, 1, 0, 0), 16, office);
 *
 * if (auto m = routes.find(address)) send_to(m->value);                    // the longest prefix, its length and value
 * @endcode
 *
 * - An address is an unsigned integer, whose highest bit is the first, an array of bytes, or an IPv4 or IPv6 address.
 *   Use a table for each kind.
 * - `find` looks at no more than one node for each length of prefix that is on its way, however many there are.
 * - There are fewer than twice as many nodes as prefixes: so many does `inline_prefix_table` have room for.
 */

#include "array.hpp"
#include "expected.hpp"
#include "inline_vector.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "optional_ref.hpp"
#include "vector.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

/** @brief The bits of an address, from the first on. */
template <typename Address, typename = void> struct prefix_bits;

template <typename Number>
struct prefix_bits<Number, std::enable_if_t<std::is_integral_v<Number> && std::is_unsigned_v<Number>>> {
  static constexpr unsigned width = static_cast<unsigned>(std::numeric_limits<Number>::digits);
  [[nodiscard]] static constexpr bool bit(const Number &n, unsigned i) noexcept {
    return (n >> (width - 1U - i) & 1U) != 0;
  }
  [[nodiscard]] static constexpr Number clear_from(Number n, unsigned length) noexcept {
    return length == 0 ? Number{0}
                       : static_cast<Number>(n & static_cast<Number>(~std::uint64_t{0} << (width - length)));
  }
  /** @brief How many bits at the beginning are the same, @p limit at most. */
  [[nodiscard]] static constexpr unsigned common(const Number &x, const Number &y, unsigned limit) noexcept {
    unsigned n = 0;
    while (n < limit && bit(x, n) == bit(y, n)) {
      ++n;
    }
    return n;
  }
};

template <typename Byte, std::size_t N>
struct prefix_bits<array<Byte, N>, std::enable_if_t<sizeof(Byte) == 1 && (N <= 128)>> {
  static constexpr unsigned width = static_cast<unsigned>(N * 8);
  [[nodiscard]] static constexpr bool bit(const array<Byte, N> &a, unsigned i) noexcept {
    return (static_cast<unsigned>(a[i / 8U]) >> (7U - i % 8U) & 1U) != 0;
  }
  [[nodiscard]] static constexpr array<Byte, N> clear_from(array<Byte, N> a, unsigned length) noexcept {
    for (std::size_t i = length / 8U; i < N; ++i) {
      const unsigned kept = i == length / 8U ? 0xFF00U >> (length % 8U) & 0xFFU : 0U;
      a[i] = static_cast<Byte>(static_cast<unsigned>(a[i]) & kept);
    }
    return a;
  }
  [[nodiscard]] static constexpr unsigned common(const array<Byte, N> &x, const array<Byte, N> &y,
                                                 unsigned limit) noexcept {
    unsigned n = 0;
    while (n + 8U <= limit && x[n / 8U] == y[n / 8U]) {
      n += 8U;
    }
    while (n < limit && bit(x, n) == bit(y, n)) {
      ++n;
    }
    return n;
  }
};

/** @brief Anything with `octets()`, such as those of `net/address.hpp`. */
template <typename Address>
struct prefix_bits<Address, std::void_t<decltype(Address(std::declval<const Address &>().octets()))>> {
  using octets = std::remove_cv_t<std::remove_reference_t<decltype(std::declval<const Address &>().octets())>>;
  using of_octets = prefix_bits<octets>;
  static constexpr unsigned width = of_octets::width;
  [[nodiscard]] static constexpr bool bit(const Address &a, unsigned i) noexcept {
    return of_octets::bit(a.octets(), i);
  }
  [[nodiscard]] static constexpr Address clear_from(const Address &a, unsigned length) noexcept {
    return Address(of_octets::clear_from(a.octets(), length));
  }
  [[nodiscard]] static constexpr unsigned common(const Address &x, const Address &y, unsigned limit) noexcept {
    return of_octets::common(x.octets(), y.octets(), limit);
  }
};

/** @brief A prefix. Below it, if anything, are those that go on with a 0 and with a 1; without a value, it is only
 * where these two part. The bits between it and them are in them. */
template <typename Address, typename T> struct prefix_node {
  Address address;
  std::uint32_t length;
  array<std::uint32_t, 2> below;
  optional<T> value;
};

} // namespace detail

/** @brief A prefix in a table, and its value. */
template <typename Address, typename T> struct RELOCO_POINTER prefix_match {
  Address address;
  unsigned length;
  const T &value;
};

/** @brief The first @p length bits of an address; the others are 0. */
template <typename Address>
[[nodiscard]] constexpr Address prefix_of(const Address &address, unsigned length) noexcept {
  RELOCO_ASSERT(length <= detail::prefix_bits<Address>::width, "prefix_of: longer than an address");
  return detail::prefix_bits<Address>::clear_from(address, length);
}

/** @brief The operations, on nodes in a @p Storage: `vector` or `inline_vector`. Use the aliases. */
template <typename Address, typename T, typename Storage> class basic_prefix_table {
  using bits = detail::prefix_bits<Address>;
  using node = detail::prefix_node<Address, T>;
  static constexpr std::uint32_t none = 0xFFFFFFFFU;

public:
  using match = prefix_match<Address, T>;
  static constexpr unsigned max_length = bits::width;

  basic_prefix_table() noexcept = default;
  /** @brief With memory from @p alloc. */
  template <typename S = Storage, std::enable_if_t<std::is_constructible_v<S, allocator_ref>, int> = 0>
  explicit basic_prefix_table(allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : nodes_(alloc) {}

  [[nodiscard]] std::size_t size() const noexcept { return size_; }
  [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
  RELOCO_REINITIALIZES void clear() noexcept {
    nodes_.clear();
    root_ = none;
    free_ = none;
    unused_ = 0;
    size_ = 0;
  }

  /** @brief The longest prefix that @p address begins with. */
  [[nodiscard]] optional<match> find(const Address &address) const noexcept RELOCO_LIFETIMEBOUND {
    std::uint32_t best = none;
    walk(address, [&best](std::uint32_t i) noexcept { best = i; });
    if (best == none) {
      return nullopt;
    }
    return match_of(best);
  }
  /** @brief Calls @p f with every prefix that @p address begins with, the shortest first. */
  template <typename F> void for_each_match(const Address &address, F f) const noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, const match &>, "prefix_table: f must be noexcept");
    walk(address, [this, &f](std::uint32_t i) noexcept { f(match_of(i)); });
  }
  /** @brief Calls @p f with all of them, in no order. */
  template <typename F> void for_each(F f) const noexcept {
    static_assert(std::is_nothrow_invocable_v<F &, const match &>, "prefix_table: f must be noexcept");
    for (std::uint32_t i = 0; i < nodes_.size(); ++i) {
      if (nodes_[i].value.has_value()) {
        f(match_of(i));
      }
    }
  }
  /** @brief The value of just this prefix. */
  [[nodiscard]] optional<const T &> get(const Address &address, unsigned length) const noexcept RELOCO_LIFETIMEBOUND {
    const std::uint32_t i = node_of(address, length);
    if (i == none || !nodes_[i].value.has_value()) {
      return nullopt;
    }
    return *nodes_[i].value;
  }
  [[nodiscard]] optional<T &> get_mut(const Address &address, unsigned length) noexcept RELOCO_LIFETIMEBOUND {
    const std::uint32_t i = node_of(address, length);
    if (i == none || !nodes_[i].value.has_value()) {
      return nullopt;
    }
    return *nodes_[i].value;
  }

  /** @brief Adds the prefix of the first @p length bits of @p address. `already_exists` if it is there,
   * `invalid_argument` if there are no so many bits, or if others of them are not 0 (see `prefix_of`), or the error of
   * the storage: `capacity_exceeded`, `allocation_failed`. */
  [[nodiscard]] result<void> try_insert(const Address &address, unsigned length, T value) noexcept {
    return put(address, length, std::move(value), false);
  }
  /** @brief The same, but replaces the value if the prefix is there. */
  [[nodiscard]] result<void> try_assign(const Address &address, unsigned length, T value) noexcept {
    return put(address, length, std::move(value), true);
  }

  /** @brief Whether it was there. */
  bool erase(const Address &address, unsigned length) noexcept {
    std::uint32_t above = none; // and what is above that
    std::uint32_t top = none;
    std::uint32_t i = root_;
    while (i != none && nodes_[i].length < length) {
      top = above;
      above = i;
      i = nodes_[i].below[bits::bit(address, nodes_[i].length) ? 1 : 0];
    }
    if (i == none || length > max_length || !is_at(i, address, length) || !nodes_[i].value.has_value()) {
      return false;
    }
    nodes_[i].value.reset();
    --size_;
    remove_if_idle(i, above);
    if (above != none) {
      remove_if_idle(above, top);
    }
    return true;
  }

private:
  [[nodiscard]] match match_of(std::uint32_t i) const noexcept RELOCO_LIFETIMEBOUND {
    const node &n = nodes_[i];
    return match{n.address, n.length, *n.value};
  }
  [[nodiscard]] bool is_at(std::uint32_t i, const Address &address, unsigned length) const noexcept {
    return nodes_[i].length == length && bits::common(nodes_[i].address, address, length) == length;
  }
  template <typename F> void walk(const Address &address, F f) const noexcept {
    for (std::uint32_t i = root_; i != none;) {
      const node &n = nodes_[i];
      if (bits::common(n.address, address, n.length) != n.length) {
        return;
      }
      if (n.value.has_value()) {
        f(i);
      }
      if (n.length == max_length) {
        return;
      }
      i = n.below[bits::bit(address, n.length) ? 1 : 0];
    }
  }
  [[nodiscard]] std::uint32_t node_of(const Address &address, unsigned length) const noexcept {
    std::uint32_t i = root_;
    while (i != none && nodes_[i].length < length) {
      i = nodes_[i].below[bits::bit(address, nodes_[i].length) ? 1 : 0];
    }
    return i != none && length <= max_length && is_at(i, address, length) ? i : none;
  }

  [[nodiscard]] result<void> put(const Address &address, unsigned length, T &&value, bool replace) noexcept {
    if (length > max_length || bits::common(address, bits::clear_from(address, length), max_length) != max_length) {
      return reloco::unexpected(error::invalid_argument);
    }
    // Down to the first that is not a prefix of the new one.
    std::uint32_t above = none;
    std::uint32_t i = root_;
    unsigned same = 0;
    while (i != none) {
      const node &n = nodes_[i];
      same = bits::common(n.address, address, n.length < length ? n.length : length);
      if (same != n.length || same == length) {
        break;
      }
      above = i;
      i = n.below[bits::bit(address, n.length) ? 1 : 0];
    }
    if (i != none && nodes_[i].length == length && same == length) { // it is there, if only as a fork
      if (nodes_[i].value.has_value() && !replace) {
        return reloco::unexpected(error::already_exists);
      }
      size_ += nodes_[i].value.has_value() ? 0U : 1U;
      nodes_[i].value.emplace(std::move(value));
      return {};
    }
    return add(address, length, std::move(value), above, i, same);
  }
  /** @brief Puts a new node below @p above and over @p i, with which it has the first @p same bits in common. */
  [[nodiscard]] RELOCO_NOINLINE result<void> add(const Address &address, unsigned length, T &&value,
                                                 std::uint32_t above, std::uint32_t i, unsigned same) noexcept {
    const bool fork = i != none && same != length;
    if (auto r = make_room(fork ? 2 : 1); !r) {
      return r;
    }
    const std::uint32_t fresh = take(address, length);
    nodes_[fresh].value.emplace(std::move(value));
    ++size_;
    std::uint32_t top = fresh;
    if (fork) {
      top = take(bits::clear_from(address, same), same);
      nodes_[top].below[bits::bit(address, same) ? 1 : 0] = fresh;
      nodes_[top].below[bits::bit(address, same) ? 0 : 1] = i;
    } else if (i != none) {
      nodes_[fresh].below[bits::bit(nodes_[i].address, length) ? 1 : 0] = i;
    }
    link(above, i, top);
    return {};
  }
  /** @brief What was at @p from, below @p above or at the top, is at @p to now. */
  void link(std::uint32_t above, std::uint32_t from, std::uint32_t to) noexcept {
    if (above == none) {
      root_ = to;
      return;
    }
    if (from != none) {
      array<std::uint32_t, 2> &below = nodes_[above].below;
      below[below[0] == from ? 0 : 1] = to;
      return;
    }
    nodes_[above].below[bits::bit(nodes_[to].address, nodes_[above].length) ? 1 : 0] = to;
  }
  /** @brief A node without a value is only needed where two part. */
  void remove_if_idle(std::uint32_t i, std::uint32_t above) noexcept {
    const node &n = nodes_[i];
    if (n.value.has_value() || (n.below[0] != none && n.below[1] != none)) {
      return;
    }
    link(above, i, n.below[0] != none ? n.below[0] : n.below[1]);
    nodes_[i].below = {free_, none};
    free_ = i;
    ++unused_;
  }

  [[nodiscard]] result<void> make_room(std::size_t count) noexcept {
    if (count <= unused_) {
      return {};
    }
    const std::size_t wanted = saturating_sum(nodes_.size(), count - unused_);
    if (wanted >= none) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    if constexpr (is_inline) {
      if (wanted > nodes_.capacity()) {
        return reloco::unexpected(error::capacity_exceeded);
      }
      return {};
    } else {
      return nodes_.try_reserve(wanted);
    }
  }
  /** @brief A node, for which there is room. */
  [[nodiscard]] RELOCO_NOINLINE std::uint32_t take(const Address &address, unsigned length) noexcept {
    if (free_ != none) {
      const std::uint32_t i = free_;
      free_ = nodes_[i].below[0];
      --unused_;
      nodes_[i].address = address;
      nodes_[i].length = length;
      nodes_[i].below = {none, none};
      return i;
    }
    const auto i = static_cast<std::uint32_t>(nodes_.size());
    (void)nodes_.try_push_back(node{address, length, {none, none}, nullopt});
    return i;
  }

  static constexpr bool is_inline = !std::is_constructible_v<Storage, allocator_ref>;

  Storage nodes_{};
  std::uint32_t root_{none};
  std::uint32_t free_{none}; // the first of those not in use
  std::size_t unused_{0};
  std::size_t size_{0};
};

/** @brief With memory from an allocator. */
template <typename Address, typename T>
using prefix_table = basic_prefix_table<Address, T, vector<detail::prefix_node<Address, T>>>;
/** @brief With room for @p Capacity prefixes in itself. */
template <typename Address, typename T, std::size_t Capacity>
using inline_prefix_table =
    basic_prefix_table<Address, T, inline_vector<detail::prefix_node<Address, T>, 2 * Capacity - 1>>;

} // namespace reloco
