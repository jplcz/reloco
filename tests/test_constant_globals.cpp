// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Global objects behind a lock that are there without any code at the start of the program, as a kernel without static
// constructors needs them: the compiler rejects this file if one is not constant-initialized.

#include <gtest/gtest.h>

#include <reloco/guarded_mutex.hpp>
#include <reloco/pin_list.hpp>
#include <reloco/rw_lock.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/spin_lock.hpp>

#include <type_traits>
#include <utility>

#if defined(__cpp_constinit)
#define TEST_CONSTINIT constinit
#elif defined(__clang__)
#define TEST_CONSTINIT [[clang::require_constant_initialization]]
#else
#define TEST_CONSTINIT
#endif

namespace {

struct task {
  explicit task(int n) noexcept : number(n) {}
  int number;
  reloco::pin_list_hook hook{};
};
using task_list = reloco::pin_list<task, &task::hook>;

struct run_queue {
  int switches{0};
  task_list ready{};
};

} // namespace

template <>
struct RELOCO_UNSAFE("a test: tasks are on a list only under its lock, and off it before they go") reloco::is_send<task>
    : std::true_type {};

namespace {

TEST_CONSTINIT const reloco::guarded_mutex<int, reloco::spin_lock> counter;
TEST_CONSTINIT const reloco::guarded_mutex<int, reloco::spin_lock> with_value(7);
TEST_CONSTINIT const reloco::guarded_mutex<int, reloco::spin_lock> in_place(std::in_place, 8);
TEST_CONSTINIT const reloco::guarded_mutex<run_queue, reloco::spin_lock> queue;

int count() noexcept {
  const auto g = counter.lock();
  return ++*g;
}
void make_ready(const task &t) noexcept {
  const auto q = queue.lock();
  q->ready.push_back(t);
  ++q->switches;
}
int first_ready() noexcept {
  const auto q = queue.lock();
  const auto t = q->ready.front();
  return t ? t->number : 0;
}

TEST(ConstantGlobals, BehindASpinLock) {
  EXPECT_EQ(count(), 1);
  EXPECT_EQ(count(), 2);
  EXPECT_EQ(*with_value.lock(), 7);
  EXPECT_EQ(*in_place.lock(), 8);
}

TEST(ConstantGlobals, AListOfNodes) {
  EXPECT_EQ(first_ready(), 0);
  {
    const task a(1);
    const task b(2);
    make_ready(a);
    make_ready(b);
    EXPECT_EQ(first_ready(), 1);
  }
  EXPECT_EQ(first_ready(), 0); // they took themselves off
}

} // namespace
