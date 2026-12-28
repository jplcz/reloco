// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule E3: a coroutine frame outlives the call that created it. What the frame refers to must outlive the frame:
// reference parameters (B6), and the captures of a lambda coroutine, which live in the closure object rather than
// in the frame. A task borrows its reference arguments for its whole life, so two tasks may share state only through
// a cell, whose borrows end before the task suspends.
//
// Rust:      async blocks borrow what they capture for the life of the future; two futures cannot hold `&mut` and `&`
//            of the same value; shared state goes through RefCell, whose borrow held across .await panics.
// Prevents:  a resumed coroutine reading a dead closure or a dead argument; reading through a reference another
//            task invalidated while this one was suspended.
// Derived:   frames from coroutine bodies; what a task borrows from its reference parameters.

#include "rules.hpp"

#include <reloco/cell.hpp>
#include <reloco/coroutine.hpp>
#include <reloco/executor.hpp>
#include <reloco/optional_ref.hpp>

#include <coroutine>
#include <string>
#include <utility>
#include <vector>

using rules::sink;

namespace e3 {
// Suspends once and asks to be resumed right away, with the waker of the task's poll.
struct yield_now {
  bool await_ready() const noexcept { return false; }
  template <typename P> void await_suspend(std::coroutine_handle<P> h) const noexcept { reloco::current_waker(h).wake(); }
  void await_resume() const noexcept {}
};
} // namespace e3

// case: bad lambda_coroutine_captures_die run
void bad_lambda_coroutine_captures_die() {
  reloco::static_executor<1> ex;
  // The closure is a temporary: it dies at the end of the statement, and the frame refers to its captures.
  (void)ex.try_spawn([s = std::string(40, 'x')]() -> reloco::task<void> { // expect: reloco-borrow
    sink(s.at(0));
    co_return;
  }());
  ex.run_until_idle();
}

// case: good coroutine_takes_argument_by_value run
void good_coroutine_takes_argument_by_value() {
  reloco::static_executor<1> ex;
  (void)ex.try_spawn([](std::string s) -> reloco::task<void> {
    sink(s.at(0)); // a parameter lives in the frame
    co_return;
  }(std::string(40, 'x')));
  ex.run_until_idle();
}

// case: bad borrow_across_suspension run
namespace e3_shared {
inline reloco::task<void> reader(const std::vector<int> &shared) {
  const int &first = shared.at(0);
  co_await e3::yield_now{};
  sink(first);
}
inline reloco::task<void> writer(std::vector<int> &shared) {
  for (int i = 0; i < 64; ++i)
    shared.push_back(i);
  co_return;
}
} // namespace e3_shared
void bad_borrow_across_suspension() {
  std::vector<int> shared(1, 7);
  reloco::static_executor<2> ex;
  (void)ex.try_spawn(e3_shared::reader(shared));
  (void)ex.try_spawn(e3_shared::writer(shared)); // expect: reloco-borrow
  ex.run_until_idle();
}

// case: good copy_before_suspension run
namespace e3_copy {
inline reloco::task<void> reader(const reloco::ref_cell<std::vector<int>> &shared) {
  int first = 0;
  {
    auto guard = shared.borrow();
    first = guard->at(0);
  } // the borrow ends here, before the suspension
  co_await e3::yield_now{};
  sink(first);
}
inline reloco::task<void> writer(const reloco::ref_cell<std::vector<int>> &shared) {
  for (int i = 0; i < 64; ++i) {
    auto guard = shared.borrow_mut();
    guard->push_back(i);
  }
  co_return;
}
} // namespace e3_copy
void good_copy_before_suspension() {
  reloco::ref_cell<std::vector<int>> shared(std::vector<int>(1, 7));
  reloco::static_executor<2> ex;
  (void)ex.try_spawn(e3_copy::reader(shared));
  (void)ex.try_spawn(e3_copy::writer(shared));
  ex.run_until_idle();
}

// case: bad coroutine_stores_its_argument_in_the_object run
// An async method that keeps its argument in the object (Rust: `async fn attach(&mut self, s: &'a str)` on a
// `Holder<'a>`): the object borrows the argument past the task, so the signature says so, and the argument must
// outlive the object.
namespace e3_attach {
struct holder {
  reloco::optional<const std::string &> name;
  reloco::task<void> attach(const std::string &s RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    name = s;
    co_return;
  }
};
} // namespace e3_attach
void bad_coroutine_stores_its_argument_in_the_object() {
  e3_attach::holder h;
  reloco::static_executor<1> ex;
  {
    const std::string s(40, 'x');
    (void)ex.try_spawn(h.attach(s)); // expect: reloco-borrow @dies
    ex.run_until_idle();
  }
  sink(h.name->at(0));
}

// case: good wrapped_awaiter_passes_the_handle_on
// A coroutine handle is a raw pointer to the frame: Copy, and no owner though it has a destroy(). What an awaiter
// keeps of it is not a borrow of the variable that held it.
namespace e3_wrap {
struct RELOCO_POINTER keeps_the_handle {
  std::coroutine_handle<> handle{};
  void await_suspend(std::coroutine_handle<> h RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept { handle = h; }
};
struct RELOCO_POINTER wrapper {
  keeps_the_handle inner;
  template <typename H> void await_suspend(H h) noexcept { inner.await_suspend(h); }
};
inline reloco::task<void> nothing() { co_return; }
} // namespace e3_wrap
void good_wrapped_awaiter_passes_the_handle_on() {
  const reloco::task<void> t = e3_wrap::nothing();
  sink(static_cast<int>(t.done()));
}
void e3_wrap_use(e3_wrap::wrapper &w, std::coroutine_handle<reloco::task<void>::promise_type> h) { w.await_suspend(h); }
