// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A plugin in C++, built in two versions (PLUGIN_TEST_VERSION); it needs that of tone.c.

#include "interface.hpp"

#include <reloco/array.hpp>
#include <reloco/value_ref.hpp>

namespace {

class RELOCO_POINTER greeter_plugin final : public plugin_test::greeter {
public:
  static reloco::result<greeter_plugin> start(const reloco::plugin_host &host RELOCO_LIFETIMEBOUND) noexcept {
    const auto words = host.interface_of<plugin_test::words>();
    if (!words) {
      return reloco::unexpected(words.error());
    }
    RELOCO_UNSAFE("tone.c has this table since 1.0.0") {
      const auto tone = host.table<plugin_test::tone_table>("plugin_test.tone", "^1");
      if (!tone || tone->call(&plugin_test::tone_table::frequency, 69) != 440) {
        return reloco::unexpected(reloco::error::unsupported_operation);
      }
    }
    return greeter_plugin(*words);
  }
  [[nodiscard]] reloco::string_view greeting() const noexcept override { return words_->hello(); }
  [[nodiscard]] reloco::result<std::size_t> greet(reloco::span<char> out) const noexcept override {
    const reloco::string_view text = greeting();
    if (out.size() < text.size()) {
      return reloco::unexpected(reloco::error::capacity_exceeded);
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
      out[i] = text[i];
    }
    return text.size();
  }

private:
  explicit greeter_plugin(const plugin_test::words &words RELOCO_LIFETIMEBOUND) noexcept : words_(words) {}
  reloco::value_ref<const plugin_test::words> words_;
};

constexpr reloco::array<reloco_plugin_dependency, 1> needs{{reloco::plugin_needs("tone", "^1.0")}};
constexpr reloco::array<reloco_plugin_service, 1> offers{
    {reloco::plugin_offer<greeter_plugin, plugin_test::greeter>()}};

} // namespace

RELOCO_PLUGIN(reloco::plugin_descriptor<greeter_plugin>("greeter", PLUGIN_TEST_VERSION, needs.as_span(),
                                                        offers.as_span()));
