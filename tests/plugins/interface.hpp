// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// What test_plugin_directory.cpp and its plugins both know.

#include <reloco/expected.hpp>
#include <reloco/plugin.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <cstddef>
#include <cstdint>

namespace plugin_test {

class greeter {
public:
  [[nodiscard]] virtual reloco::string_view greeting() const noexcept = 0;
  [[nodiscard]] virtual reloco::result<std::size_t> greet(reloco::span<char> out) const noexcept = 0;

protected:
  ~greeter() = default;
};

/** What the program offers. */
class words {
public:
  [[nodiscard]] virtual reloco::string_view hello() const noexcept = 0;

protected:
  ~words() = default;
};

/** The table of tone.c. */
struct tone_table {
  std::int32_t (*frequency)(void *state, std::int32_t key);
  std::int32_t (*calls)(void *state);
};

} // namespace plugin_test

RELOCO_PLUGIN_INTERFACE(plugin_test::greeter, "plugin_test::greeter", "1.0.0");
RELOCO_PLUGIN_INTERFACE(plugin_test::words, "plugin_test::words", "1.0.0");
