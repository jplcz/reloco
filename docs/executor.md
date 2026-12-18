# Executor and timers

C++20 only (needs coroutines, see [coroutine.md](coroutine.md)).

## Why

A `task<T>` does nothing until someone resumes it, and a task that waits for
something (a timer, an interrupt) must be resumed again when that thing happens.
Writing that loop by hand for every program is repetitive and easy to get wrong.
`static_executor` is that loop: it owns a fixed number of tasks, resumes the ones
that were woken, and never allocates memory itself (apart from each task's own
coroutine frame, see [coroutine.md](coroutine.md)). It never sleeps on its own,
so it works in a kernel, an interrupt-driven firmware or a plain test.

## How

```cpp
reloco::task<void> blink(const reloco::timer_queue<4> &timers) {
  (void)co_await reloco::sleep_until(timers, timers.now() + 100);
  // ... 100 ticks later ...
}

reloco::timer_queue<4> timers;     // room for 4 pending sleepers
reloco::static_executor<4> ex;     // room for 4 tasks at once; declared after what its tasks borrow

(void)ex.try_spawn(blink(timers));
for (;;) {
  ex.run_until_idle();             // resume everything that was woken
  timers.advance_to(read_hardware_tick()); // wakes the sleepers that are due
}
```

- `try_spawn(task<void>)` stores a task and marks it ready. It fails with
  `error::capacity_exceeded` when all slots are busy.
- `run_until_idle()` resumes ready tasks until none is ready and returns how
  many resumes happened. Finished tasks free their slot.
- Each resume hands the task its slot's waker, as a Rust executor passes a
  `Context` to `poll`. Tasks never name the executor: a leaf awaitable reads the
  waker in `await_suspend` with `reloco::current_waker(handle)` and keeps a copy
  (`sleep_until` does this). Awaited tasks inherit the waker of the task that
  awaits them. A waker's `wake()` is a single atomic store, so an interrupt
  handler may call it.
- Tasks borrow what they were given until they finish, so declare the executor
  after the objects its tasks borrow: it is destroyed, with its tasks, first.
- `block_on(task<T>, idle)` runs one task to completion and returns its
  `result<T>`. When nothing is ready it calls `idle()` (for example a
  wait-for-interrupt instruction, or advancing a fake clock in a test).
- `timer_queue<N>` is a flat table of (deadline, waker) pairs scanned linearly;
  `advance_to(tick)` wakes every due entry and returns how many. Ticks are
  whatever unit you choose (milliseconds, clock cycles). `try_register` fails
  with `error::capacity_exceeded` when the table is full, and `co_await
  sleep_until(...)` yields that error as a `result<void>`.

## Notes

- Not thread-safe except `waker::wake()`: call `try_spawn` and `run_until_idle`
  from one context.
- A spawned `task<void>` cannot report an error; use `block_on` to get a result.
- Awaiting a task inside a task is supported: `task::resume()` restarts the
  innermost suspended coroutine, so a nested task may wait on a timer.
