// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <gtest/gtest.h>
#include <reloco/posix/process.hpp>

#include <cstddef>
#include <cstdlib>
#include <string>
#include <utility>

#if RELOCO_HAS_POSIX_OS

namespace {

using namespace reloco::posix;
using reloco::error;

std::string text_of(const reloco::vector<std::byte> &bytes) {
  std::string text;
  for (const std::byte b : bytes) {
    text.push_back(static_cast<char>(b));
  }
  return text;
}

command shell(reloco::string_view script) {
  auto cmd = command::create("sh");
  EXPECT_TRUE(cmd && cmd->arg("-c") && cmd->arg(script));
  return std::move(*cmd);
}

TEST(PosixProcess, ReportsHowTheChildEnded) {
  auto exits = shell("exit 3").spawn();
  ASSERT_TRUE(exits);
  const auto status = exits->wait();
  ASSERT_TRUE(status);
  EXPECT_EQ(status->code(), 3);
  EXPECT_FALSE(status->success());
  EXPECT_FALSE(status->signal());
  const auto again = exits->wait(); // remembered
  ASSERT_TRUE(again);
  EXPECT_EQ(again->code(), 3);
  EXPECT_TRUE(exits->kill()); // a no-op: the id may be another process's by now

  auto dies = shell("kill -KILL $$").spawn();
  ASSERT_TRUE(dies);
  const auto killed = dies->wait();
  ASSERT_TRUE(killed);
  EXPECT_EQ(killed->signal(), SIGKILL);
  EXPECT_FALSE(killed->code());

  auto missing = command::create("reloco-no-such-program");
  ASSERT_TRUE(missing);
  auto started = missing->spawn();
  if (started) { // OpenBSD only finds out in the child
    const auto failed = started->wait();
    ASSERT_TRUE(failed);
    EXPECT_EQ(failed->code(), 127);
  } else {
    EXPECT_EQ(started.error(), error::not_found);
  }
}

TEST(PosixProcess, PipesInputAndOutput) {
  auto cmd = command::create("sort");
  ASSERT_TRUE(cmd);
  cmd->set_input(child_stdio::piped());
  cmd->set_output(child_stdio::piped());
  auto sort = cmd->spawn();
  ASSERT_TRUE(sort);
  {
    auto input = sort->take_input();
    ASSERT_TRUE(input);
    EXPECT_FALSE(sort->take_input());
    ASSERT_TRUE(input->borrow().write_all("b\na\n"));
  }
  const auto got = std::move(*sort).wait_with_output();
  ASSERT_TRUE(got);
  EXPECT_TRUE(got->status.success());
  EXPECT_EQ(text_of(got->output), "a\nb\n");
}

TEST(PosixProcess, CollectsBothOutputsWithoutDeadlock) {
  // More than a pipe holds on both, error output first: reading them one after the other would hang.
  auto cmd =
      shell("(dd if=/dev/zero bs=1000 count=300 2>/dev/null) >&2; dd if=/dev/zero bs=1000 count=200 2>/dev/null; cat");
  cmd.set_input(child_stdio::piped()); // cat ends only because waiting closes this
  cmd.set_output(child_stdio::piped());
  cmd.set_error_output(child_stdio::piped());
  auto running = cmd.spawn();
  ASSERT_TRUE(running);
  const auto got = std::move(*running).wait_with_output();
  ASSERT_TRUE(got);
  EXPECT_TRUE(got->status.success());
  EXPECT_EQ(got->output.size(), 200000U);
  EXPECT_EQ(got->error_output.size(), 300000U);
}

TEST(PosixProcess, PassesArgumentsAndEnvironment) {
  auto cmd = shell(R"(printf '%s|%s|%s|%s' "$1" "$2" "$RELOCO_A" "${HOME+set}")");
  ASSERT_TRUE(cmd.arg("sh") && cmd.arg("a b\"$x") && cmd.arg(""));
  ASSERT_TRUE(cmd.env("RELOCO_A", "old") && cmd.env("RELOCO_A", "new=1") && cmd.env("PATH", "/usr/bin:/bin"));
  EXPECT_EQ(cmd.env("A=B", "").error(), error::invalid_argument);
  EXPECT_EQ(cmd.env("", "x").error(), error::invalid_argument);
  EXPECT_EQ(cmd.arg(reloco::string_view("a\0b", 3)).error(), error::invalid_argument);
  cmd.set_output(child_stdio::piped());
  RELOCO_UNSAFE("test code: no other thread uses the environment") { ::setenv("HOME", "/", 1); }
  for (const char *home : {"set", ""}) {
    auto running = cmd.spawn(); // the same command twice
    ASSERT_TRUE(running);
    const auto got = std::move(*running).wait_with_output();
    ASSERT_TRUE(got);
    EXPECT_EQ(text_of(got->output), std::string("a b\"$x||new=1|") + home);
    cmd.clear_env();
  }
}

#if RELOCO_HAS_SPAWN_CHDIR
TEST(PosixProcess, StartsInADirectory) {
  auto cmd = shell("pwd");
  cmd.set_output(child_stdio::piped());
  ASSERT_TRUE(cmd.set_directory("/"));
  auto running = cmd.spawn();
  ASSERT_TRUE(running);
  const auto got = std::move(*running).wait_with_output();
  ASSERT_TRUE(got);
  EXPECT_EQ(text_of(got->output), "/\n");
  ASSERT_TRUE(cmd.set_directory("/reloco-no-such-directory"));
  EXPECT_EQ(cmd.spawn().error(), error::not_found);
}
#endif

TEST(PosixProcess, GivesTheChildNoOtherDescriptors) {
  auto secret = make_pipe();
  ASSERT_TRUE(secret);
  auto log = make_pipe();
  ASSERT_TRUE(log);
  const std::string fd = std::to_string(secret->writer.borrow().as_raw());
  auto cmd = shell(("if (: >&" + fd + ") 2>/dev/null; then echo leaked; else echo closed; fi").c_str());
  cmd.set_input(child_stdio::null());
  cmd.set_output(child_stdio::from(std::move(log->writer)));
  {
    auto running = cmd.spawn();
    ASSERT_TRUE(running);
    ASSERT_TRUE(running->wait());
  }
  cmd.set_output(child_stdio::inherit()); // closes the command's copy
  reloco::vector<std::byte> out;
  ASSERT_TRUE(log->reader.borrow().read_to_end(out));
  EXPECT_EQ(text_of(out), "closed\n");
}

TEST(PosixProcess, KillsOnDropWhenAsked) {
  auto cmd = command::create("sleep");
  ASSERT_TRUE(cmd && cmd->arg("60"));
  cmd->kill_on_drop(true);
  pid_t id = -1;
  {
    auto running = cmd->spawn();
    ASSERT_TRUE(running);
    id = running->id();
    const auto status = running->try_wait();
    ASSERT_TRUE(status);
    EXPECT_FALSE(*status);
    const child moved = std::move(*running);
  }
  EXPECT_EQ(::kill(id, 0), -1); // gone, and not a zombie
  EXPECT_EQ(errno, ESRCH);
}

} // namespace

#endif // RELOCO_HAS_POSIX_OS
