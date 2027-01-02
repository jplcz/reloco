// SPDX-FileCopyrightText: 2027 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file test_negative.ipp
 * @brief The bodies of test_negative.hpp: which damages there are, and how they are done. Included by test_negative.hpp
 * only, see RELOCO_SHARED_PROVIDE_DEFINITIONS in detail/compat.hpp.
 */

#include "array.hpp"
#include "int_ops.hpp"

#include <algorithm>

namespace reloco::test::detail {

/** @brief One damage: @p size bytes from byte @p first on. What `which` is depends on the kind. */
struct one_damage {
  damage_kinds kind;
  std::size_t first;
  std::size_t size;
  std::size_t which;
};

/** @brief How many numbers of @p width bytes are put to each place: in one byte there is no byte order. */
constexpr std::size_t edge_count(std::size_t width) noexcept { return width == 1 ? 5 : 8; }

/** @brief Byte @p at of edge number @p which, of @p width bytes: 0, all bits, the largest number, the smallest, and 1;
 * the last three again from behind. */
constexpr std::byte edge_byte(std::size_t which, std::size_t width, std::size_t at) noexcept {
  const bool from_behind = which >= 5;
  const std::size_t number = from_behind ? which - 3 : which;
  const std::size_t place = from_behind ? width - 1 - at : at;
  switch (number) {
  case 0:
    return std::byte{0};
  case 1:
    return std::byte{0xFF};
  case 2:
    return place == 0 ? std::byte{0x7F} : std::byte{0xFF};
  case 3:
    return place == 0 ? std::byte{0x80} : std::byte{0};
  default:
    return place == width - 1 ? std::byte{1} : std::byte{0};
  }
}

/**
 * @brief Calls @p each with groups of damages, one behind the other: how many there are, and a function that gives one
 * of them. Both the count and the n-th damage come from this list, so they cannot differ.
 */
template <typename Each> void each_group(std::size_t size, damage_kinds kinds, Each &&each) noexcept {
  if (kinds.has(damages::cut)) {
    each(size, [&](std::size_t n) noexcept { return one_damage{damages::cut, 0, n, 0}; });
  }
  if (kinds.has(damages::flip_bits)) {
    each(saturating_mul(size, std::size_t{8}),
         [&](std::size_t n) noexcept { return one_damage{damages::flip_bits, n / 8, 1, n % 8}; });
  }
  if (kinds.has(damages::edges)) {
    for (const std::size_t width : {std::size_t{1}, std::size_t{2}, std::size_t{4}, std::size_t{8}}) {
      if (width <= size) {
        each(saturating_mul(size - width + 1, edge_count(width)), [&](std::size_t n) noexcept {
          return one_damage{damages::edges, n / edge_count(width), width, n % edge_count(width)};
        });
      }
    }
  }
  if (kinds.has(damages::swap_parts)) {
    for (std::size_t width = 1; width <= size / 2; width *= 2) {
      each(size / width - 1,
           [&](std::size_t n) noexcept { return one_damage{damages::swap_parts, n * width, width, 0}; });
    }
  }
}

/** @brief Damage number @p n. */
inline optional<one_damage> find_damage(std::size_t size, damage_kinds kinds, std::size_t n) noexcept {
  optional<one_damage> found;
  std::size_t left = n;
  each_group(size, kinds, [&](std::size_t count, const auto &get) noexcept {
    if (found.has_value()) {
      return;
    }
    if (left < count) {
      found = get(left);
    } else {
      left -= count;
    }
  });
  return found;
}

RELOCO_API std::size_t count_damages(std::size_t size, damage_kinds kinds) noexcept {
  std::size_t all = 0;
  each_group(size, kinds, [&](std::size_t count, const auto &) noexcept { all = saturating_add(all, count); });
  return all;
}

RELOCO_API std::size_t do_damage(span<std::byte> input, damage_kinds kinds, std::size_t n) noexcept {
  const optional<one_damage> what = find_damage(input.size(), kinds, n);
  RELOCO_ASSERT(what.has_value(), "there are not so many damages");
  if (what->kind.has(damages::cut)) {
    return what->size;
  }
  const span<std::byte> rest = input.subspan(what->first);
  const span<std::byte> part = rest.first(what->size);
  if (what->kind.has(damages::flip_bits)) {
    part[0] ^= std::byte{1} << static_cast<unsigned>(what->which);
  } else if (what->kind.has(damages::edges)) {
    for (std::size_t i = 0; i < part.size(); ++i) {
      part[i] = edge_byte(what->which, part.size(), i);
    }
  } else {
    const span<std::byte> next = rest.subspan(what->size, what->size);
    std::swap_ranges(part.begin(), part.end(), next.begin());
  }
  return input.size();
}

RELOCO_API void describe_damage(const output &out, std::size_t size, damage_kinds kinds, std::size_t n) noexcept {
  const optional<one_damage> what = find_damage(size, kinds, n);
  if (!what.has_value()) {
    return;
  }
  const auto number = [&out](std::size_t value) noexcept { out.number(static_cast<std::uint64_t>(value)); };
  if (what->kind.has(damages::cut)) {
    out.text("only the first ");
    number(what->size);
    out.text(" bytes");
  } else if (what->kind.has(damages::flip_bits)) {
    out.text("bit ");
    number(what->which);
    out.text(" of byte ");
    number(what->first);
    out.text(" is turned");
  } else if (what->kind.has(damages::edges)) {
    out.text("from byte ");
    number(what->first);
    out.text(" on there is");
    for (std::size_t i = 0; i < what->size; ++i) {
      out.text(" ");
      out.hex(std::to_integer<std::uint8_t>(edge_byte(what->which, what->size, i)), 2);
    }
  } else {
    number(what->size);
    out.text(" bytes from byte ");
    number(what->first);
    out.text(" on and the next ");
    number(what->size);
    out.text(" have changed places");
  }
}

RELOCO_API void with_damage(const context &t, place where, span<const std::byte> good, damage_kinds kinds,
                            function_ref<refusal(span<const std::byte>)> body) noexcept {
  const auto report = [&](string_view said, const auto &value) noexcept {
    place here = where;
    here.said = said;
    (void)t.ok<plain_printer>(here, value);
  };
  vector<std::byte> copy(t.calm_allocator());
  if (const auto r = make_exact(copy, good); !r) {
    report("the copy of the input", r);
    return;
  }
  if (!t.round().variant.has_value()) {
    const refusal got = body(copy);
    if (got.why.has_value()) {
      report("the good input", result<void>(unexpected(*got.why)));
    }
    return;
  }
  const std::size_t size = do_damage(copy, kinds, *t.round().variant);
  const span<const std::byte> damaged = span<const std::byte>(copy).first(size);
  if (same(damaged, good)) {
    return; // for example, a 0 that became a 0
  }
  vector<std::byte> input(t.calm_allocator());
  if (const auto r = make_exact(input, damaged); !r) {
    report("the copy of the input", r);
    return;
  }
  const refusal got = body(input);
  if (!got.why.has_value() && kinds.has(damages::must_notice)) {
    t.fail<plain_printer>(where, "this damage was accepted");
  }
}

} // namespace reloco::test::detail
