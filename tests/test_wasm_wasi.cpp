// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// wasm_wasi.hpp: each function, called with good and with bad arguments. Programs in C, C++ and Rust, compiled with the
// libraries of these languages, do here what they do with the WASI of Node.js; they are not in this repository.

#include "wasi_module.hpp"

#include <reloco/wasm_wasi.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace wasm = reloco::wasm;
namespace wasi = reloco::wasm::wasi;
using reloco::array;
using reloco::error;
using reloco::result;
using reloco::span;
using reloco::string_view;
using wasi::state;
using namespace std::string_literals;

/** @brief What the program can reach, and what it did there. */
struct recorder {
  std::string output{};
  std::string errors{};
  std::string input{};
  std::uint64_t time{1'000'000'000};
  std::size_t most{1000};            // in one write or read
  reloco::optional<error> trouble{}; // for each call

  result<std::size_t> write(unsigned stream, span<const std::byte> b) noexcept {
    if (trouble) {
      return reloco::unexpected(*trouble);
    }
    const std::size_t n = b.size() < most ? b.size() : most;
    for (const char c : b.first(n).as_chars()) {
      (stream == 1 ? output : errors).push_back(c);
    }
    return n;
  }
  result<std::size_t> read(span<std::byte> b) noexcept {
    if (trouble) {
      return reloco::unexpected(*trouble);
    }
    std::size_t n = 0;
    while (n < b.size() && n < most && n < input.size()) {
      b[n] = static_cast<std::byte>(input.at(n));
      ++n;
    }
    input.erase(0, n);
    return n;
  }
  result<void> random(span<std::byte> b) noexcept {
    if (trouble) {
      return reloco::unexpected(*trouble);
    }
    b.fill(std::byte{0xA5});
    return {};
  }
  std::uint64_t now(wasi::clock which) const noexcept {
    return which == wasi::clock::realtime ? time + 1'800'000'000'000'000'000U : time;
  }
};

constexpr array<string_view, 2> arguments{string_view("prog"), string_view("two words")};
constexpr array<string_view, 1> environment{string_view("HOME=/")};

/** @brief A file, and the numbers of WASI that tests look for. */
enum : std::uint32_t {
  good = 0,
  bad_descriptor = 8,
  fault = 21,
  invalid = 28,
  input_output = 29,
  is_directory = 31,
  too_many_files = 33,
  no_entry = 44,
  not_directory = 54,
  not_socket = 57,
  not_supported = 58,
  read_only = 69,
  no_seek = 70,
  not_capable = 76,
};
constexpr std::uint64_t can_read = 1U << 1U;

class WasmWasi : public testing::Test {
protected:
  WasmWasi() {
    files_[0] = {string_view("etc/config.txt"), string_view("alpha=1\nbeta=2\n").as_bytes()};
    files_[1] = {string_view("/./data//a"), string_view("A").as_bytes()};
  }
  void SetUp() override {
    const auto m = wasm::program::load(span<const std::byte>(code_), span<std::uint64_t>(notes_));
    ASSERT_TRUE(m);
    program_ = *m;
    words_.resize(static_cast<std::size_t>(program_->words_for(100)));
    const auto i =
        wasm::instance::make(*program_, {wasi::functions}, span<std::uint64_t>(words_), span<std::byte>(memory_));
    ASSERT_TRUE(i);
    run_ = *i;
  }
  /** @brief Calls one of the functions, as far as it goes. */
  template <typename... T> state start(string_view name, T... with) {
    const auto f = program_->find_function(name);
    EXPECT_TRUE(f) << name.to_std();
    if (!f) {
      return state::trap;
    }
    EXPECT_TRUE(run_->begin(*f, with...)) << name.to_std();
    return process_.run(*run_, 1000);
  }
  /** @brief Calls one of the functions: its result. */
  template <typename... T> std::uint32_t call(string_view name, T... with) {
    EXPECT_EQ(start(name, with...), state::done) << name.to_std();
    return run_->returned<std::uint32_t>().value_or(999);
  }
  void put(std::uint32_t at, std::uint64_t value, std::uint32_t size) {
    for (std::uint32_t i = 0; i < size; ++i) {
      memory_.at(std::size_t{at} + i) = static_cast<std::byte>(value >> (8U * i));
    }
  }
  std::uint64_t get(std::uint32_t at, std::uint32_t size) const {
    std::uint64_t v = 0;
    for (std::uint32_t i = size; i-- != 0;) {
      v = v << 8U | std::to_integer<std::uint64_t>(memory_.at(std::size_t{at} + i));
    }
    return v;
  }
  void put_text(std::uint32_t at, const std::string &s) {
    for (const char c : s) {
      memory_.at(at++) = static_cast<std::byte>(c);
    }
  }
  std::string text(std::uint32_t at, std::uint32_t size) const {
    std::string s;
    for (std::uint32_t i = 0; i < size; ++i) {
      s.push_back(static_cast<char>(memory_.at(std::size_t{at} + i)));
    }
    return s;
  }
  /** @brief A list of one part of memory, at 64. */
  void part(std::uint32_t at, std::uint32_t size) {
    put(64, at, 4);
    put(68, size, 4);
  }
  std::uint32_t open(const std::string &name, std::uint32_t how = 0, std::uint64_t rights = can_read) {
    put_text(2000, name);
    return call("path_open", 3U, 0U, 2000U, static_cast<std::uint32_t>(name.size()), how, rights, std::uint64_t{0}, 0U,
                100U);
  }

  std::uint32_t seek(std::uint64_t by, std::uint32_t from) { return call("fd_seek", 4U, by, from, 8U); }

  recorder host_{};
  array<wasi::file, 2> files_{};
  wasi::process<recorder, 3> process_{host_, {arguments, environment, files_}};
  std::vector<std::byte> code_ = wasi_module::make();
  std::vector<std::uint64_t> notes_ = std::vector<std::uint64_t>(1000);
  std::vector<std::uint64_t> words_{};
  std::vector<std::byte> memory_ = std::vector<std::byte>(65536);
  reloco::optional<wasm::program> program_{};
  reloco::optional<wasm::instance> run_{};
};

TEST_F(WasmWasi, ArgumentsAndEnvironment) {
  EXPECT_EQ(call("args_sizes_get", 0U, 4U), good);
  EXPECT_EQ(get(0, 4), 2U);
  EXPECT_EQ(get(4, 4), 15U);
  EXPECT_EQ(call("args_get", 16U, 100U), good);
  EXPECT_EQ(get(16, 4), 100U);
  EXPECT_EQ(get(20, 4), 105U);
  EXPECT_EQ(text(100, 15), "prog\0two words\0"s);
  EXPECT_EQ(call("environ_sizes_get", 0U, 4U), good);
  EXPECT_EQ(get(0, 4), 1U);
  EXPECT_EQ(get(4, 4), 7U);
  EXPECT_EQ(call("environ_get", 16U, 100U), good);
  EXPECT_EQ(text(100, 7), "HOME=/\0"s);
  for (const std::uint32_t at : {65536U, 65533U, 0xFFFFFFFFU}) {
    EXPECT_EQ(call("args_sizes_get", 0U, at), fault);
    EXPECT_EQ(call("args_sizes_get", at, 0U), fault);
    EXPECT_EQ(call("args_get", at, 100U), fault);
    EXPECT_EQ(call("args_get", 16U, at), fault);
  }
}

TEST_F(WasmWasi, Writes) {
  put_text(200, "hello, world");
  put(64, 200, 4);
  put(68, 7, 4);
  put(72, 0, 4); // nothing
  put(76, 0, 4);
  put(80, 207, 4);
  put(84, 5, 4);
  EXPECT_EQ(call("fd_write", 1U, 64U, 3U, 0U), good);
  EXPECT_EQ(get(0, 4), 12U);
  EXPECT_EQ(call("fd_write", 2U, 64U, 1U, 0U), good);
  EXPECT_EQ(host_.output, "hello, world");
  EXPECT_EQ(host_.errors, "hello, ");
  host_.most = 3; // the program has to call again for the rest
  EXPECT_EQ(call("fd_write", 1U, 64U, 3U, 0U), good);
  EXPECT_EQ(get(0, 4), 3U);
  for (const std::uint32_t d : {0U, 3U, 4U, 99U, 0xFFFFFFFFU}) {
    EXPECT_EQ(call("fd_write", d, 64U, 1U, 0U), bad_descriptor);
  }
  EXPECT_EQ(call("fd_write", 1U, 64U, 1025U, 0U), invalid);
  EXPECT_EQ(call("fd_write", 1U, 64U, 0xFFFFFFFFU, 0U), invalid);
  EXPECT_EQ(call("fd_write", 1U, 65530U, 1U, 0U), fault);
  EXPECT_EQ(call("fd_write", 1U, 64U, 1U, 65534U), fault);
  part(65530, 7);
  EXPECT_EQ(call("fd_write", 1U, 64U, 1U, 0U), fault);
  part(0xFFFFFFFF, 0xFFFFFFFF);
  EXPECT_EQ(call("fd_write", 1U, 64U, 1U, 0U), fault);
}

TEST_F(WasmWasi, WaitsForTheHost) {
  put_text(200, "later");
  part(200, 5);
  host_.trouble = error::try_again;
  EXPECT_EQ(start("fd_write", 1U, 64U, 1U, 0U), state::waits);
  EXPECT_FALSE(process_.delay());
  EXPECT_EQ(process_.run(*run_, 1000), state::waits);
  EXPECT_EQ(host_.output, "");
  host_.trouble = reloco::nullopt;
  EXPECT_EQ(process_.run(*run_, 1000), state::done);
  EXPECT_EQ(host_.output, "later");

  host_.trouble = error::try_again;
  EXPECT_EQ(start("fd_read", 0U, 64U, 1U, 0U), state::waits);
  host_.trouble = reloco::nullopt;
  host_.input = "abcdefgh";
  EXPECT_EQ(process_.run(*run_, 1000), state::done);
  EXPECT_EQ(get(0, 4), 5U);
  EXPECT_EQ(text(200, 5), "abcde");
  EXPECT_EQ(call("fd_read", 0U, 64U, 1U, 0U), good);
  EXPECT_EQ(get(0, 4), 3U);
  EXPECT_EQ(call("fd_read", 0U, 64U, 1U, 0U), good); // the end
  EXPECT_EQ(get(0, 4), 0U);

  host_.trouble = error::broken_pipe;
  EXPECT_EQ(call("fd_write", 1U, 64U, 1U, 0U), input_output);
  EXPECT_EQ(call("random_get", 300U, 4U), input_output);
  host_.trouble = error::try_again;
  EXPECT_EQ(start("random_get", 300U, 4U), state::waits);
  host_.trouble = reloco::nullopt;
  EXPECT_EQ(process_.run(*run_, 1000), state::done);
  EXPECT_EQ(get(300, 8), 0xA5A5A5A5U);
  EXPECT_EQ(call("random_get", 65530U, 7U), fault);
}

TEST_F(WasmWasi, ReadsFiles) {
  EXPECT_EQ(open("etc/config.txt"), good);
  EXPECT_EQ(get(100, 4), 4U);
  EXPECT_EQ(open("//etc/./config.txt"), good);
  EXPECT_EQ(get(100, 4), 5U);
  EXPECT_EQ(open("data/a"), good);
  EXPECT_EQ(open("data/a"), too_many_files);
  put(64, 200, 4); // two parts
  put(68, 5, 4);
  put(72, 300, 4);
  put(76, 4, 4);
  EXPECT_EQ(call("fd_read", 4U, 64U, 2U, 0U), good);
  EXPECT_EQ(get(0, 4), 9U);
  EXPECT_EQ(text(200, 5) + text(300, 4), "alpha=1\nb");
  EXPECT_EQ(call("fd_tell", 4U, 8U), good);
  EXPECT_EQ(get(8, 8), 9U);
  EXPECT_EQ(call("fd_tell", 5U, 8U), good); // each has its own place
  EXPECT_EQ(get(8, 8), 0U);
  EXPECT_EQ(call("fd_read", 4U, 64U, 2U, 0U), good);
  EXPECT_EQ(get(0, 4), 6U);
  EXPECT_EQ(call("fd_read", 4U, 64U, 2U, 0U), good);
  EXPECT_EQ(get(0, 4), 0U);
  EXPECT_EQ(call("fd_pread", 4U, 64U, 1U, std::uint64_t{8}, 0U), good);
  EXPECT_EQ(text(200, 5), "beta=");
  EXPECT_EQ(call("fd_pread", 4U, 64U, 1U, ~std::uint64_t{0}, 0U), good);
  EXPECT_EQ(get(0, 4), 0U);
  EXPECT_EQ(call("fd_pread", 0U, 64U, 1U, std::uint64_t{8}, 0U), no_seek);
  EXPECT_EQ(call("fd_read", 3U, 64U, 1U, 0U), is_directory);
  EXPECT_EQ(call("fd_read", 9U, 64U, 1U, 0U), bad_descriptor);
  EXPECT_EQ(call("fd_close", 4U), good);
  EXPECT_EQ(call("fd_close", 4U), bad_descriptor);
  EXPECT_EQ(call("fd_read", 4U, 64U, 1U, 0U), bad_descriptor);
  EXPECT_EQ(open("data/a"), good);
  EXPECT_EQ(get(100, 4), 4U);
}

TEST_F(WasmWasi, Seeks) {
  ASSERT_EQ(open("etc/config.txt"), good);
  const auto minus = [](std::uint64_t n) { return ~n + 1U; };
  EXPECT_EQ(seek(10, 0), good);
  EXPECT_EQ(seek(minus(3), 1), good);
  EXPECT_EQ(get(8, 8), 7U);
  EXPECT_EQ(seek(minus(8), 1), invalid);
  EXPECT_EQ(seek(minus(15), 2), good);
  EXPECT_EQ(get(8, 8), 0U);
  EXPECT_EQ(seek(minus(1), 0), invalid);
  EXPECT_EQ(seek(std::uint64_t{1} << 63U, 2), invalid);
  EXPECT_EQ(seek((std::uint64_t{1} << 63U) - 1U, 0), good);
  EXPECT_EQ(seek(1, 1), invalid);
  EXPECT_EQ(seek(0, 3), invalid);
  EXPECT_EQ(call("fd_seek", 4U, std::uint64_t{0}, 0U, 65530U), fault);
  EXPECT_EQ(call("fd_tell", 4U, 8U), good);
  EXPECT_EQ(get(8, 8), (std::uint64_t{1} << 63U) - 1U); // not moved by what failed
  EXPECT_EQ(call("fd_seek", 1U, std::uint64_t{0}, 1U, 8U), no_seek);
  EXPECT_EQ(call("fd_tell", 3U, 8U), bad_descriptor);
}

TEST_F(WasmWasi, NamesLeadNowhereElse) {
  for (const auto &name : {"../etc/passwd"s, "etc/../etc/config.txt"s, ".."s, "data/.."s}) {
    EXPECT_EQ(open(name), not_capable) << name;
  }
  for (const auto &name : {"etc/config"s, "etc/config.txt2"s, "etc/config.txt/x"s, "et"s, "config.txt"s, "etc\0x"s}) {
    EXPECT_EQ(open(name), no_entry) << name;
  }
  EXPECT_EQ(open("etc"), not_supported);
  EXPECT_EQ(open("."), not_supported);
  EXPECT_EQ(open("etc/config.txt", 2), not_directory);
  EXPECT_EQ(open("etc/config.txt", 8), read_only);
  EXPECT_EQ(open("etc/new", 1), read_only);
  EXPECT_EQ(open("etc/config.txt", 1), good); // is there, so nothing is made
  EXPECT_EQ(open("etc/config.txt", 0, can_read | 1U << 6U), read_only);
  EXPECT_EQ(call("path_open", 4U, 0U, 2000U, 1U, 0U, can_read, can_read, 0U, 100U), not_directory);
  EXPECT_EQ(call("path_open", 7U, 0U, 2000U, 1U, 0U, can_read, can_read, 0U, 100U), bad_descriptor);
  EXPECT_EQ(call("path_open", 3U, 0U, 65530U, 100U, 0U, can_read, can_read, 0U, 100U), fault);
}

TEST_F(WasmWasi, Describes) {
  ASSERT_EQ(open("etc/config.txt"), good);
  memory_.at(401) = std::byte{0xFF}; // between two fields
  for (const auto &[d, type] : {std::pair{0U, 2U}, std::pair{1U, 2U}, std::pair{3U, 3U}, std::pair{4U, 4U}}) {
    EXPECT_EQ(call("fd_fdstat_get", d, 400U), good);
    EXPECT_EQ(get(400, 2), type);
    EXPECT_EQ((get(408, 8) >> 6U & 1U) != 0, d == 1) << d;
    EXPECT_EQ(call("fd_filestat_get", d, 400U), good);
    EXPECT_EQ(get(416, 8), type);
    EXPECT_EQ(get(432, 8), d == 4 ? 15U : 0U);
  }
  EXPECT_EQ(call("fd_fdstat_get", 5U, 400U), bad_descriptor);
  EXPECT_EQ(call("fd_fdstat_get", 1U, 65520U), fault);
  put_text(2000, "etc/config.txt");
  EXPECT_EQ(call("path_filestat_get", 3U, 0U, 2000U, 14U, 400U), good);
  EXPECT_EQ(get(432, 8), 15U);
  EXPECT_EQ(call("path_filestat_get", 3U, 0U, 2000U, 3U, 400U), good);
  EXPECT_EQ(get(416, 1), 3U);
  EXPECT_EQ(call("path_filestat_get", 3U, 0U, 2000U, 2U, 400U), no_entry);
  EXPECT_EQ(call("fd_prestat_get", 3U, 400U), good);
  EXPECT_EQ(get(404, 4), 1U);
  EXPECT_EQ(call("fd_prestat_get", 4U, 400U), bad_descriptor); // where a library stops looking
  EXPECT_EQ(call("fd_prestat_get", 3U, 0xFFFFFFFFU), fault);
  EXPECT_EQ(call("fd_prestat_dir_name", 3U, 500U, 1U), good);
  EXPECT_EQ(text(500, 1), "/");
}

TEST_F(WasmWasi, Time) {
  EXPECT_EQ(call("clock_time_get", 1U, std::uint64_t{0}, 8U), good);
  EXPECT_EQ(get(8, 8), 1'000'000'000U);
  EXPECT_EQ(call("clock_time_get", 0U, std::uint64_t{0}, 8U), good);
  EXPECT_EQ(get(8, 8), 1'800'000'001'000'000'000U);
  EXPECT_EQ(call("clock_time_get", 2U, std::uint64_t{0}, 8U), invalid);
  EXPECT_EQ(call("clock_res_get", 1U, 8U), good);
}

TEST_F(WasmWasi, Sleeps) {
  put(1000, 77, 8);        // the user's number
  put(1008, 0, 1);         // a clock
  put(1016, 1, 4);         // the monotonic one
  put(1024, 5'000'000, 8); // from now
  put(1040, 0, 2);
  EXPECT_EQ(start("poll_oneoff", 1000U, 3000U, 1U, 0U), state::waits);
  ASSERT_TRUE(process_.delay());
  EXPECT_EQ(process_.delay()->as_nanos(), 5'000'000U);
  host_.time += 3'000'000;
  EXPECT_EQ(process_.run(*run_, 1000), state::waits);
  EXPECT_EQ(process_.delay()->as_nanos(), 2'000'000U);
  host_.time += 2'000'000;
  EXPECT_EQ(process_.run(*run_, 1000), state::done);
  EXPECT_FALSE(process_.delay());
  EXPECT_EQ(get(0, 4), 1U);
  EXPECT_EQ(get(3000, 8), 77U);
  EXPECT_EQ(get(3008, 2), 0U);
  EXPECT_EQ(start("poll_oneoff", 1000U, 3000U, 1U, 0U), state::waits); // another sleep begins anew
  EXPECT_EQ(process_.delay()->as_nanos(), 5'000'000U);
  run_->abandon();

  put(1016, 0, 4); // a time of day
  put(1024, 1'800'000'002'000'000'000U, 8);
  put(1040, 1, 2);
  EXPECT_EQ(start("poll_oneoff", 1000U, 3000U, 1U, 0U), state::waits);
  EXPECT_EQ(process_.delay()->as_nanos(), 995'000'000U);
  run_->abandon();
  put(1048, 78, 8); // or until there is input, which there always can be
  put(1056, 1, 1);
  put(1064, 0, 4);
  EXPECT_EQ(call("poll_oneoff", 1000U, 3000U, 2U, 0U), good);
  EXPECT_EQ(get(0, 4), 1U);
  EXPECT_EQ(get(3000, 8), 78U);
  EXPECT_EQ(get(3010, 1), 1U);
  put(1064, 50, 4);
  EXPECT_EQ(call("poll_oneoff", 1000U, 3000U, 2U, 0U), good);
  EXPECT_EQ(get(3008, 2), bad_descriptor);

  EXPECT_EQ(call("poll_oneoff", 1000U, 3000U, 0U, 0U), invalid);
  EXPECT_EQ(call("poll_oneoff", 1000U, 3000U, 257U, 0U), invalid);
  EXPECT_EQ(call("poll_oneoff", 65500U, 3000U, 1U, 0U), fault);
  EXPECT_EQ(call("poll_oneoff", 1000U, 65510U, 1U, 0U), fault);
  put(1008, 3, 1);
  EXPECT_EQ(call("poll_oneoff", 1000U, 3000U, 1U, 0U), invalid);
}

TEST_F(WasmWasi, Ends) {
  EXPECT_FALSE(process_.exit_code());
  EXPECT_EQ(start("proc_exit", 42U), state::exited);
  EXPECT_EQ(process_.exit_code(), 42U);
  EXPECT_FALSE(run_->is_running());
}

TEST_F(WasmWasi, WhatIsNotHere) {
  const std::uint64_t n = 0;
  EXPECT_EQ(call("sched_yield"), good);
  EXPECT_EQ(call("fd_sync", 1U), good);
  EXPECT_EQ(call("fd_advise", 9U, n, n, 0U), bad_descriptor);
  EXPECT_EQ(call("path_unlink_file", 3U, 0U, 1U), read_only);
  EXPECT_EQ(call("path_rename", 3U, 0U, 1U, 3U, 0U, 1U), read_only);
  EXPECT_EQ(call("fd_pwrite", 1U, 64U, 1U, n, 0U), read_only);
  EXPECT_EQ(call("fd_readdir", 3U, 0U, 100U, n, 0U), not_supported);
  EXPECT_EQ(call("proc_raise", 6U), not_supported);
  EXPECT_EQ(call("sock_shutdown", 1U, 0U), not_socket);
  EXPECT_EQ(call("sock_accept", 6U, 0U, 0U), bad_descriptor);
}

TEST_F(WasmWasi, WithOtherFunctions) {
  constexpr array<wasm::host_function, 1> mine{{{"env", "beep", "i>", 5}}};
  constexpr auto all = wasi::functions_and(mine);
  EXPECT_EQ(all.size(), wasi::functions.size() + 1U);
  EXPECT_EQ(all[0].id, 5U);
  EXPECT_TRUE(all[1].name == string_view("args_get"));
  EXPECT_EQ(all[1].id, wasi::first_id);
  EXPECT_TRUE(all[46].name == string_view("sock_shutdown"));
  // A call that is not of WASI comes out.
  static constexpr auto changed = [] {
    auto with = wasi::functions;
    with[0].id = 5;
    return with;
  }();
  std::vector<std::uint64_t> words(static_cast<std::size_t>(program_->words_for(100)));
  std::vector<std::byte> memory(65536);
  auto i = wasm::instance::make(*program_, {changed}, span<std::uint64_t>(words), span<std::byte>(memory));
  ASSERT_TRUE(i);
  const auto f = program_->find_function("args_get");
  ASSERT_TRUE(f);
  ASSERT_TRUE(i->begin(*f, 1U, 2U));
  EXPECT_EQ(process_.run(*i, 1000), state::host_call);
  EXPECT_EQ(i->host_id(), 5U);
  EXPECT_TRUE(i->give(9U));
  EXPECT_EQ(process_.run(*i, 1000), state::done);
}

} // namespace
