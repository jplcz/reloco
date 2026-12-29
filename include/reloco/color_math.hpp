// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file color_math.hpp
 * @brief Calculates with colours (`picture.hpp`), in integers only: hue and saturation, light, and alpha.
 *
 * @code
 * for (unsigned i = 0; i < 1536; ++i) show(reloco::to_color(reloco::hsv{i, 255, 40}));   // an LED through the rainbow
 *
 * std::uint16_t light = reloco::srgb_to_linear(c.r);         // 0 to 65535, to add, scale or give to a PWM
 * c.r = reloco::linear_to_srgb(light / 2);                   // really half as bright
 * @endcode
 *
 * The numbers of a colour are not in proportion to its light: 128 is about a fifth of what 255 is. Add and average
 * colours as light if it has to look right. `blend`, in `pixel_convert.hpp`, works on the numbers, as nearly all
 * programs do.
 */

#include "array.hpp"
#include "picture.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A colour as people describe it. */
struct hsv {
  std::uint16_t hue{0};       ///< Once around in 1536 steps: red at 0, green at 512, blue at 1024.
  std::uint8_t saturation{0}; ///< 0 is gray.
  std::uint8_t value{0};      ///< 0 is black.
};
[[nodiscard]] constexpr hsv to_hsv(const color &c) noexcept {
  const int high = std::max({c.r, c.g, c.b});
  const int low = std::min({c.r, c.g, c.b});
  const int range = high - low;
  hsv out;
  out.value = static_cast<std::uint8_t>(high);
  if (range == 0) {
    return out;
  }
  out.saturation = static_cast<std::uint8_t>((range * 255 + high / 2) / high);
  const auto around = [range](int from, int to, int start) noexcept {
    const int d = (from - to) * 256;
    return start + (d >= 0 ? d + range / 2 : d - range / 2) / range;
  };
  const int hue = high == c.r ? around(c.g, c.b, 0) : high == c.g ? around(c.b, c.r, 512) : around(c.r, c.g, 1024);
  out.hue = static_cast<std::uint16_t>((hue + 1536) % 1536);
  return out;
}
[[nodiscard]] constexpr color to_color(const hsv &c) noexcept {
  const std::uint32_t hue = c.hue % 1536U;
  const std::uint32_t part = hue % 256U;
  const auto shade = [&c](std::uint32_t less) noexcept { // `less` of 256 parts of the saturation
    return static_cast<std::uint8_t>((c.value * (255U * 256U - c.saturation * less) + 255U * 128U) / (255U * 256U));
  };
  const std::uint8_t top = c.value;
  const std::uint8_t bottom = shade(256);
  const std::uint8_t rising = shade(256U - part);
  const std::uint8_t falling = shade(part);
  switch (hue / 256U) {
  case 0:
    return {top, rising, bottom, 255};
  case 1:
    return {falling, top, bottom, 255};
  case 2:
    return {bottom, top, rising, 255};
  case 3:
    return {bottom, falling, top, 255};
  case 4:
    return {rising, bottom, top, 255};
  default:
    return {top, bottom, falling, 255};
  }
}

namespace detail::pixels {
inline constexpr array<std::uint16_t, 256> light{
    {0,     20,    40,    60,    80,    99,    119,   139,   159,   179,   199,   219,   241,   264,   288,   313,
     340,   367,   396,   427,   458,   491,   526,   562,   599,   637,   677,   718,   761,   805,   851,   898,
     947,   997,   1048,  1101,  1156,  1212,  1270,  1330,  1391,  1453,  1517,  1583,  1651,  1720,  1790,  1863,
     1937,  2013,  2090,  2170,  2250,  2333,  2418,  2504,  2592,  2681,  2773,  2866,  2961,  3058,  3157,  3258,
     3360,  3464,  3570,  3678,  3788,  3900,  4014,  4129,  4247,  4366,  4488,  4611,  4736,  4864,  4993,  5124,
     5257,  5392,  5530,  5669,  5810,  5953,  6099,  6246,  6395,  6547,  6700,  6856,  7014,  7174,  7335,  7500,
     7666,  7834,  8004,  8177,  8352,  8528,  8708,  8889,  9072,  9258,  9445,  9635,  9828,  10022, 10219, 10417,
     10619, 10822, 11028, 11235, 11446, 11658, 11873, 12090, 12309, 12530, 12754, 12980, 13209, 13440, 13673, 13909,
     14146, 14387, 14629, 14874, 15122, 15371, 15623, 15878, 16135, 16394, 16656, 16920, 17187, 17456, 17727, 18001,
     18277, 18556, 18837, 19121, 19407, 19696, 19987, 20281, 20577, 20876, 21177, 21481, 21787, 22096, 22407, 22721,
     23038, 23357, 23678, 24002, 24329, 24658, 24990, 25325, 25662, 26001, 26344, 26688, 27036, 27386, 27739, 28094,
     28452, 28813, 29176, 29542, 29911, 30282, 30656, 31033, 31412, 31794, 32179, 32567, 32957, 33350, 33745, 34143,
     34544, 34948, 35355, 35764, 36176, 36591, 37008, 37429, 37852, 38278, 38706, 39138, 39572, 40009, 40449, 40891,
     41337, 41785, 42236, 42690, 43147, 43606, 44069, 44534, 45002, 45473, 45947, 46423, 46903, 47385, 47871, 48359,
     48850, 49344, 49841, 50341, 50844, 51349, 51858, 52369, 52884, 53401, 53921, 54445, 54971, 55500, 56032, 56567,
     57105, 57646, 58190, 58737, 59287, 59840, 60396, 60955, 61517, 62082, 62650, 63221, 63795, 64372, 64952, 65535}};
}
/** @brief How much light a number of a colour stands for: 0 to 65535. */
[[nodiscard]] constexpr std::uint16_t srgb_to_linear(std::uint8_t v) noexcept { return detail::pixels::light[v]; }
/** @brief The number that is closest to so much light. */
[[nodiscard]] constexpr std::uint8_t linear_to_srgb(std::uint16_t light) noexcept {
  std::size_t low = 0;
  std::size_t high = 255;
  while (low < high) { // the first that is not darker
    const std::size_t middle = (low + high) / 2;
    if (detail::pixels::light[middle] < light) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  if (low != 0 && light - detail::pixels::light[low - 1] < detail::pixels::light[low] - light) {
    --low;
  }
  return static_cast<std::uint8_t>(low);
}

/** @brief The colours multiplied by alpha, as many graphics systems want them. */
[[nodiscard]] constexpr color premultiply(const color &c) noexcept {
  const auto part = [&c](std::uint8_t v) noexcept { return static_cast<std::uint8_t>((v * c.a + 127U) / 255U); };
  return {part(c.r), part(c.g), part(c.b), c.a};
}
/** @brief And back, as well as it can be done; black for what is transparent. */
[[nodiscard]] constexpr color unpremultiply(const color &c) noexcept {
  if (c.a == 0) {
    return {0, 0, 0, 0};
  }
  const auto part = [&c](std::uint8_t v) noexcept {
    return static_cast<std::uint8_t>(std::min<unsigned>((v * 255U + c.a / 2U) / c.a, 255U));
  };
  return {part(c.r), part(c.g), part(c.b), c.a};
}

} // namespace reloco
