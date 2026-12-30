// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file print.hpp
 * @brief `say("worker ", id, " done")` for the demos: a line on the standard output, in one piece also when several
 * threads print. reloco itself has no formatted output; see microfmt for that.
 */

#include <reloco/inline_string.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/string_view.hpp>

#include <array>
#include <charconv>
#include <cstdio>
#include <type_traits>

namespace demo {

using line = reloco::inline_string<240>;

inline void put(line &out, reloco::string_view text) noexcept { (void)out.try_append(text); }

template <typename I, std::enable_if_t<std::is_integral_v<I>, int> = 0> void put(line &out, I value) noexcept {
  if constexpr (std::is_same_v<I, bool>) {
    put(out, value ? reloco::string_view("true") : reloco::string_view("false"));
  } else {
    std::array<char, 24> digits{};
    RELOCO_UNSAFE(
        "to_chars writes within digits, which holds any 64-bit integer, and returns the end of what it wrote") {
      const auto r = std::to_chars(digits.data(), digits.data() + digits.size(), value);
      put(out, reloco::string_view(digits.data(), static_cast<std::size_t>(r.ptr - digits.data())));
    }
  }
}

// A literal is a text; anything else is as `put` takes it.
template <std::size_t N> void put_part(line &out, const char (&text)[N]) noexcept {
  RELOCO_UNSAFE("a literal, which ends in NUL") { put(out, reloco::string_view(text)); }
}
template <typename T> void put_part(line &out, const T &value) noexcept { put(out, value); }

inline void write_line(line &out, bool failure) noexcept {
  put(out, "\n");
  RELOCO_UNSAFE("the standard streams are open until main returns, and the text is out's own") {
    (void)std::fwrite(out.view().data(), 1, out.size(), failure ? stderr : stdout);
  }
}

/** @brief Prints one line made of texts, integers and booleans. */
template <typename... Parts> void say(const Parts &...parts) noexcept {
  line out;
  (put_part(out, parts), ...);
  write_line(out, false);
}

/** @brief `say`, to the standard error output. */
template <typename... Parts> void complain(const Parts &...parts) noexcept {
  line out;
  (put_part(out, parts), ...);
  write_line(out, true);
}

} // namespace demo
