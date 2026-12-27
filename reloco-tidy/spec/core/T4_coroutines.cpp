// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule T4: what a coroutine holds across a suspension that may resume it on another thread is Send. Alive across a
// suspension are the coroutine's parameters (and its object), every local in scope and the temporaries of the
// statement: C++ destroys them only after the coroutine resumed.
//
// Rust:      a future spawned on a multi-threaded runtime must be Send, which the compiler derives from what the
//            async body holds across each .await.
// Prevents:  a value tied to one thread (a pointer into its data, an unsynchronized count) used from another
//            after the coroutine moved there.
// Derived:   a suspension moves the coroutine when its awaiter hands the handle to another thread, which the
//            handle parameter of await_suspend states as any thread boundary does (RELOCO_REQUIRE_SEND, and its
//            Send-ness is checked inside await_suspend), or when it awaits a task whose coroutine may finish on
//            another thread, derived from that coroutine's body. A task handed to a thread boundary is Send when
//            its coroutine's parameters are: it is lazy, so they are all its frame holds.
// Declared:  a coroutine whose body is not visible states whether it may finish on another thread
//            (RELOCO_MAY_MIGRATE, RELOCO_MAY_MIGRATE_IF(cond), RELOCO_STAYS_ON_THREAD); a declaration the visible
//            body contradicts is reported.
// checks: reloco-send-sync

#include "rules.hpp"

#include <atomic>
#include <coroutine>
#include <utility>

#define REQUIRE_SEND [[clang::annotate("reloco_require_send")]]
#define MAY_MIGRATE [[clang::annotate("reloco_may_migrate", true)]]
#define STAYS_ON_THREAD [[clang::annotate("reloco_may_migrate", false)]]
#define STAYS_ON_THREAD_IF(cond) [[clang::annotate("reloco_stays_on_thread", cond)]]

using rules::sink;

namespace t4 {

// A lazy task, as reloco::task: it starts when awaited, and resumes its awaiter wherever it finishes.
struct task {
  struct promise_type {
    std::coroutine_handle<> cont = std::noop_coroutine();
    task get_return_object() noexcept { return task{std::coroutine_handle<promise_type>::from_promise(*this)}; }
    std::suspend_always initial_suspend() noexcept { return {}; }
    struct final_awaiter {
      bool await_ready() noexcept { return false; }
      std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept { return h.promise().cont; }
      void await_resume() noexcept {}
    };
    final_awaiter final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
  };
  explicit task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}
  task(task &&o) noexcept : h_(std::exchange(o.h_, {})) {}
  ~task() {
    if (h_)
      h_.destroy();
  }
  bool await_ready() noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<> parent) noexcept {
    h_.promise().cont = parent;
    return h_;
  }
  void await_resume() noexcept {}
  std::coroutine_handle<promise_type> h_;
};

// A thread pool: post() resumes the coroutine on one of its threads, so the handle crosses a thread boundary.
struct pool {
  void post(std::coroutine_handle<> h REQUIRE_SEND) const noexcept;
};
// Moves the coroutine to the pool. The handle parameter states the boundary await_suspend hands it to.
struct to_pool {
  const pool &p;
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h REQUIRE_SEND) noexcept { p.post(h); }
  void await_resume() noexcept {}
};

// An event loop run by the coroutine's own thread: suspending on it never changes thread.
struct local_loop {
  void post(std::coroutine_handle<> h) const noexcept;
};
struct to_loop {
  const local_loop &l;
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h) noexcept { l.post(h); }
  void await_resume() noexcept {}
};

// A pointer into the data of the thread that made it: not Send.
struct local_ref {
  long *n;
};
inline long read(const local_ref &r) { return r.n ? 1 : 0; }

// A boundary for whole tasks: the task runs on a pool thread.
void spawn(task t REQUIRE_SEND) noexcept;

// Children awaited below.
inline task hop(const pool &p) { co_await to_pool{p}; }
inline task stay(const local_loop &l) { co_await to_loop{l}; }
task elsewhere(const pool &p);              // body not visible, nothing declared
STAYS_ON_THREAD task stays_put(const local_loop &l);
MAY_MIGRATE task moves_on(const pool &p);
inline task worker(local_ref r) {
  sink(read(r));
  co_return;
}
inline task counter(long n) {
  sink(n);
  co_return;
}

} // namespace t4

using namespace t4;

// case: bad local_across_pool_hop
task bad_local_across_pool_hop(const pool &p) {
  long n = 0;
  const local_ref r{&n};
  co_await to_pool{p}; // expect: reloco-send-sync
  sink(read(r));
}

// case: good local_across_loop_hop
// The loop resumes the coroutine on its own thread.
task good_local_across_loop_hop(const local_loop &l) {
  long n = 0;
  const local_ref r{&n};
  co_await to_loop{l};
  sink(read(r));
}

// case: good local_scope_ends_before_hop
task good_local_scope_ends_before_hop(const pool &p) {
  long n = 0;
  {
    const local_ref r{&n};
    sink(read(r));
  }
  co_await to_pool{p};
  sink(n);
}

// case: bad parameter_across_pool_hop
// A parameter lives in the frame for the whole coroutine.
task bad_parameter_across_pool_hop(const pool &p, local_ref r) {
  co_await to_pool{p}; // expect: reloco-send-sync
  sink(read(r));
}

// case: good synchronized_reference_across_pool_hop
// A shared reference is Send when what it refers to is Sync.
task good_synchronized_reference_across_pool_hop(const pool &p, std::atomic<long> &count) {
  co_await to_pool{p};
  count.fetch_add(1);
}

// case: bad temporary_across_pool_hop
// The temporary lives until the end of the statement, after the coroutine resumed.
task bad_temporary_across_pool_hop(const pool &p) {
  long n = 0;
  sink(read(local_ref{&n}) + (co_await to_pool{p}, 0)); // expect: reloco-send-sync
}

// case: bad child_finishes_elsewhere
// Awaiting a task resumes the awaiter where the task's coroutine finishes: on the pool.
task bad_child_finishes_elsewhere(const pool &p) {
  long n = 0;
  const local_ref r{&n};
  co_await hop(p); // expect: reloco-send-sync
  sink(read(r));
}

// case: good child_stays
task good_child_stays(const local_loop &l) {
  long n = 0;
  const local_ref r{&n};
  co_await stay(l);
  sink(read(r));
}

// case: bad undeclared_child
// Whether elsewhere() finishes on another thread cannot be derived: its declaration must say.
task bad_undeclared_child(const pool &p) {
  co_await elsewhere(p); // expect: reloco-send-sync
}

// case: good declared_staying_child
task good_declared_staying_child(const local_loop &l) {
  long n = 0;
  const local_ref r{&n};
  co_await stays_put(l);
  sink(read(r));
}

// case: bad declared_migrating_child
task bad_declared_migrating_child(const pool &p) {
  long n = 0;
  const local_ref r{&n};
  co_await moves_on(p); // expect: reloco-send-sync
  sink(read(r));
}

// case: bad declaration_contradicts_body
STAYS_ON_THREAD task bad_declaration_contradicts_body(const pool &p) { // expect: reloco-send-sync
  co_await to_pool{p};
}

// case: bad unknown_task_awaited
// Where a task parameter's coroutine finishes is not known here, so the coroutine may resume anywhere.
task bad_unknown_task_awaited(task t REQUIRE_SEND) {
  long n = 0;
  const local_ref r{&n};
  co_await std::move(t); // expect: reloco-send-sync
  sink(read(r));
}

// case: good unknown_task_bounded
// Its callers pass a Send task (the parameter's bound), and nothing else in the frame is tied to the thread.
task good_unknown_task_bounded(task t REQUIRE_SEND) {
  long n = 0;
  co_await std::move(t);
  sink(n);
}

// case: bad unbounded_task_parameter
// A task parameter without the bound may hold anything.
task bad_unbounded_task_parameter(task t) {
  co_await std::move(t); // expect: reloco-send-sync
}

// case: bad spawn_with_thread_bound_parameter
void bad_spawn_with_thread_bound_parameter() {
  long n = 0;
  spawn(worker(local_ref{&n})); // expect: reloco-send-sync
}

// case: good spawn_with_send_parameters
void good_spawn_with_send_parameters() { spawn(counter(3)); }

// case: bad awaiter_hides_its_boundary
// The awaiter hands the handle to the pool without stating it on its own parameter: the handle is checked as it
// crosses, and a bare coroutine handle is not Send (the coroutine behind it was never checked).
struct sloppy_awaiter {
  const pool &p;
  bool await_ready() noexcept { return false; }
  void await_suspend(std::coroutine_handle<> h) noexcept {
    p.post(h); // expect: reloco-send-sync
  }
  void await_resume() noexcept {}
};

// An awaiter that wraps another and passes the handle on, as a time limit around a wait does. Its own parameter
// states the boundary or not.
struct stating_wrapper {
  to_pool inner;
  bool await_ready() noexcept { return false; }
  template <typename H> void await_suspend(H h REQUIRE_SEND) noexcept { inner.await_suspend(h); }
  void await_resume() noexcept {}
};

// case: good wrapped_awaiter_states_its_boundary
// `coroutine_handle<promise>` becomes `coroutine_handle<>` on the way in: the same coroutine, checked where it suspends.
task good_wrapped_awaiter_states_its_boundary(const pool &p) { co_await stating_wrapper{to_pool{p}}; }

// case: bad local_across_wrapped_hop
task bad_local_across_wrapped_hop(const pool &p) {
  long n = 0;
  const local_ref r{&n};
  co_await stating_wrapper{to_pool{p}}; // expect: reloco-send-sync
  sink(read(r));
}

// case: bad wrapped_awaiter_hides_its_boundary
struct sloppy_wrapper {
  to_pool inner;
  bool await_ready() noexcept { return false; }
  template <typename H> void await_suspend(H h) noexcept {
    inner.await_suspend(h); // expect: reloco-send-sync
  }
  void await_resume() noexcept {}
};
task bad_wrapped_awaiter_hides_its_boundary(const pool &p) { co_await sloppy_wrapper{to_pool{p}}; }

namespace t4_local {
// A thread-bound task type (reloco::local_task): every coroutine returning it stays on the thread that runs it,
// which reloco-tidy checks in each body and relies on where the coroutine is not visible.
template <bool Local> struct STAYS_ON_THREAD_IF(Local) basic_task {
  struct promise_type {
    std::coroutine_handle<> cont = std::noop_coroutine();
    basic_task get_return_object() noexcept {
      return basic_task{std::coroutine_handle<promise_type>::from_promise(*this)};
    }
    std::suspend_always initial_suspend() noexcept { return {}; }
    struct final_awaiter {
      bool await_ready() noexcept { return false; }
      std::coroutine_handle<> await_suspend(std::coroutine_handle<promise_type> h) noexcept { return h.promise().cont; }
      void await_resume() noexcept {}
    };
    final_awaiter final_suspend() noexcept { return {}; }
    void return_void() noexcept {}
    void unhandled_exception() noexcept {}
  };
  explicit basic_task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}
  basic_task(basic_task &&o) noexcept : h_(std::exchange(o.h_, {})) {}
  ~basic_task() {
    if (h_)
      h_.destroy();
  }
  bool await_ready() noexcept { return false; }
  std::coroutine_handle<> await_suspend(std::coroutine_handle<> parent) noexcept {
    h_.promise().cont = parent;
    return h_;
  }
  void await_resume() noexcept {}
  std::coroutine_handle<promise_type> h_;
};
using local_task = basic_task<true>;
using any_task = basic_task<false>;

// Type-erased steps: which coroutine they run is not known here.
local_task (*next_local_step)() noexcept = nullptr;
any_task (*next_any_step)() noexcept = nullptr;
} // namespace t4_local

// case: good thread_bound_task_through_pointer
// The type says the step finishes on this thread, though its coroutine is not visible.
task good_thread_bound_task_through_pointer() {
  long n = 0;
  const local_ref r{&n};
  RULES_UNSAFE("reads the step pointer, set once before any task runs") { co_await t4_local::next_local_step(); }
  sink(read(r));
}

// case: bad plain_task_through_pointer
// The same step without the bound may finish anywhere.
task bad_plain_task_through_pointer() {
  long n = 0;
  const local_ref r{&n};
  RULES_UNSAFE("reads the step pointer, set once before any task runs") {
    co_await t4_local::next_any_step(); // expect: reloco-send-sync
  }
  sink(read(r));
}

// case: bad thread_bound_task_hops
t4_local::local_task bad_thread_bound_task_hops(const pool &p) { // expect: reloco-send-sync
  co_await to_pool{p};
}

// case: good thread_bound_task_stays
t4_local::local_task good_thread_bound_task_stays(const local_loop &l) { co_await to_loop{l}; }

// Runs a task on the calling thread, which it must finish on.
template <bool Local> void run_here(t4_local::basic_task<Local> t STAYS_ON_THREAD) { sink(t.await_ready() ? 1 : 0); }

// case: good thread_bound_task_passed_on
// A parameter of a thread-bound type needs no mark of its own to be passed on: whatever made it, its type says it.
void good_thread_bound_task_passed_on(t4_local::local_task t) { run_here(std::move(t)); }

// case: bad plain_task_passed_on
void bad_plain_task_passed_on(t4_local::any_task t) {
  run_here(std::move(t)); // expect: reloco-send-sync
}
