// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Plugins from real modules: PLUGIN_TEST_DIRECTORY holds old/greeter (1.0.0), new/greeter (2.1.0), new/tone, in C, and
// new/not_a_plugin; see tests/plugins.

#include "plugins/interface.hpp"

#include <reloco/plugin_directory.hpp>

#include <gtest/gtest.h>
#include <reloco/array.hpp>
#include <reloco/dynamic_library.hpp>
#include <reloco/string.hpp>

#include <cstdint>
#include <string>

namespace {

using reloco::error;
using reloco::plugin_directories;
using reloco::plugin_directory_tag;
using reloco::plugin_failure;
using reloco::plugin_host_service;
using reloco::plugin_problem;
using reloco::string_view;
using manager = reloco::plugin_manager<plugin_directory_tag>;
using slots = reloco::array<reloco::plugin_slot<plugin_directory_tag>, 8>;

constexpr string_view old_ones = PLUGIN_TEST_DIRECTORY "/old";
constexpr string_view new_ones = PLUGIN_TEST_DIRECTORY "/new";
constexpr string_view no_ones = PLUGIN_TEST_DIRECTORY "/none";

class host_words final : public plugin_test::words {
public:
  [[nodiscard]] string_view hello() const noexcept override { return "hello"; }
};

plugin_directories places(string_view first, string_view second) {
  plugin_directories d;
  RELOCO_UNSAFE("only this test's own plugins are there") {
    EXPECT_TRUE(d.add(first));
    EXPECT_TRUE(d.add(second));
  }
  return d;
}

TEST(PluginDirectory, TakesTheFirstDirectoryThatHasTheVersion) {
  const host_words words;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<plugin_test::words>(words)}};
  auto where = places(old_ones, new_ones);
  slots memory;
  manager plugins(where, memory.as_span(), offers.as_span());
  const auto first = plugins.load("greeter");
  ASSERT_TRUE(first) << std::string(where.explanation());
  EXPECT_EQ(plugins.info(*first)->version.major, 1U);
  EXPECT_EQ(plugins.size(), 2U); // tone came from the other directory
  {
    const auto g = plugins.interface_of<plugin_test::greeter>();
    ASSERT_TRUE(g);
    reloco::array<char, 16> out{};
    const auto n = g->greet(out.as_span());
    ASSERT_TRUE(n);
    EXPECT_EQ(*n, 5U);
    EXPECT_EQ(g->greeting(), "hello");
  }
  RELOCO_UNSAFE("tone.c has this table since 1.0.0") {
    const auto tone = plugins.table<plugin_test::tone_table>("plugin_test.tone", "^1");
    ASSERT_TRUE(tone);
    EXPECT_EQ(tone->call(&plugin_test::tone_table::calls), 1); // by the greeter when it started
  }
  EXPECT_TRUE(plugins.unload(*first));
  const auto second = plugins.load("greeter", "^2");
  ASSERT_TRUE(second) << std::string(where.explanation());
  EXPECT_EQ(plugins.info(*second)->version.minor, 1U);
  EXPECT_TRUE(plugins.unload(*second));
  EXPECT_EQ(plugins.load("greeter", "^3").error(), error::invalid_state);
  EXPECT_EQ(plugins.last_failure().problem, plugin_problem::wrong_version);
  EXPECT_EQ(plugins.load("nobody").error(), error::not_found);
  EXPECT_EQ(plugins.unload_unused(), 1U);
}

TEST(PluginDirectory, LoadsAllThatAreThere) {
  const host_words words;
  const reloco::array<plugin_host_service, 1> offers{{plugin_host_service::of<plugin_test::words>(words)}};
  auto where = places(no_ones, new_ones);
  slots memory;
  manager plugins(where, memory.as_span(), offers.as_span());
  int failed = 0;
  const auto n = plugins.load_all([&](const plugin_failure &f) noexcept {
    ++failed;
    EXPECT_EQ(f.problem, plugin_problem::bad_descriptor);
    EXPECT_EQ(f.plugin.view(), "not_a_plugin");
  });
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 2U);
  EXPECT_EQ(failed, 1);
  const auto tone = plugins.find("tone");
  ASSERT_TRUE(tone);
  EXPECT_TRUE(plugins.info(*tone)->requested);
  EXPECT_EQ(plugins.unload(*tone).error(), error::busy);
}

TEST(PluginDirectory, LooksOnlyForItsSuffix) {
  auto where = places(old_ones, new_ones);
  EXPECT_EQ(where.set_suffix("/x").error(), error::invalid_argument);
  ASSERT_TRUE(where.set_suffix(".addon"));
  slots memory;
  manager plugins(where, memory.as_span());
  EXPECT_EQ(plugins.load("tone").error(), error::not_found);
  const auto n = plugins.load_all();
  ASSERT_TRUE(n);
  EXPECT_EQ(*n, 0U);
}

TEST(DynamicLibrary, FindsWhatAModuleHas) {
  auto path = reloco::string::try_create(new_ones);
  ASSERT_TRUE(path);
  ASSERT_TRUE(path->try_append_all(string_view("/not_a_plugin"), plugin_directories::default_suffix));
  const auto good = reloco::string::try_create("something_else");
  const auto bad = reloco::string::try_create("nothing");
  const auto absent = reloco::string::try_create(PLUGIN_TEST_DIRECTORY "/none/none.so");
  ASSERT_TRUE(good && bad && absent);
  RELOCO_UNSAFE("the module is this test's own, and something_else is an int") {
    auto library = reloco::dynamic_library::open(*path);
    ASSERT_TRUE(library);
    EXPECT_EQ(*library->object<int>(*good), 1);
    EXPECT_EQ(library->object<int>(*bad).error(), error::not_found);
    EXPECT_TRUE(std::move(*library).close());
    reloco::string why;
    EXPECT_EQ(reloco::dynamic_library::open(*absent, {}, why).error(), error::not_found);
    EXPECT_FALSE(why.view().empty());
  }
}

} // namespace
