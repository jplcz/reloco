// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule E3: a coroutine frame outlives the call that created it. What the frame refers to must outlive the frame:
// reference parameters (B6), and the captures of a lambda coroutine, which live in the closure object rather than
// in the frame. A borrow of state other tasks can change may not be held across a suspension point.
//
// Rust:      async blocks borrow what they capture for the life of the future; a RefCell borrow held across
//            .await panics when another task borrows.
// Prevents:  a resumed coroutine reading a dead closure or a dead argument; reading through a reference another
//            task invalidated while this one was suspended.
// Derived:   frames from coroutine bodies; what is shared with other tasks from how the task was spawned (its
//            reference and pointer arguments).

#include "rules.hpp"

#include <reloco/coroutine.hpp>
#include <reloco/executor.hpp>
#include <reloco/lifetime.hpp>

#include <coroutine>
#include <string>
#include <utility>
#include <vector>

using rules::sink;

namespace e3 {
struct RELOCO_POINTER yield_now {
  const reloco::waker *self;
  bool await_ready() const noexcept { return false; }
  void await_suspend(std::coroutine_handle<>) const noexcept { self->wake(); }
  void await_resume() const noexcept {}
};
} // namespace e3

// case: bad lambda_coroutine_captures_die run
void bad_lambda_coroutine_captures_die() {
  reloco::static_executor<1> ex;
  // The closure is a temporary: it dies at the end of the statement, and the frame refers to its captures.
  (void)ex.try_spawn([s = std::string(40, 'x')]() -> reloco::task<void> { // expect: reloco-borrow-check
    sink(s[0]);
    co_return;
  }());
  ex.run_until_idle();
}

// case: good coroutine_takes_argument_by_value run
void good_coroutine_takes_argument_by_value() {
  reloco::static_executor<1> ex;
  (void)ex.try_spawn([](std::string s) -> reloco::task<void> {
    sink(s[0]); // a parameter lives in the frame
    co_return;
  }(std::string(40, 'x')));
  ex.run_until_idle();
}

// case: bad borrow_across_suspension run
namespace e3_shared {
inline reloco::task<void> reader(reloco::static_executor<2> *ex, std::vector<int> *shared) {
  const int &first = (*shared)[0];
  co_await e3::yield_now{&ex->current_waker()}; // expect: reloco-borrow-check
  sink(first);
}
inline reloco::task<void> writer(std::vector<int> *shared) {
  for (int i = 0; i < 64; ++i)
    shared->push_back(i);
  co_return;
}
} // namespace e3_shared
void bad_borrow_across_suspension() {
  std::vector<int> shared(1, 7);
  reloco::static_executor<2> ex;
  (void)ex.try_spawn(e3_shared::reader(&ex, &shared));
  (void)ex.try_spawn(e3_shared::writer(&shared));
  ex.run_until_idle();
}

// case: good copy_before_suspension run
namespace e3_copy {
inline reloco::task<void> reader(reloco::static_executor<2> *ex, std::vector<int> *shared) {
  const int first = (*shared)[0];
  co_await e3::yield_now{&ex->current_waker()};
  sink(first);
}
} // namespace e3_copy
void good_copy_before_suspension() {
  std::vector<int> shared(1, 7);
  reloco::static_executor<2> ex;
  (void)ex.try_spawn(e3_copy::reader(&ex, &shared));
  (void)ex.try_spawn(e3_shared::writer(&shared));
  ex.run_until_idle();
}
