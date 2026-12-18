# `poll`, `waker`, `context` and `poll_task`

Headers: `reloco/poll.hpp`, `reloco/waker.hpp`, `reloco/poll_task.hpp`
(the last needs C++20 coroutines)

## Why

A kernel or scheduler often needs to run many pieces of work from one loop,
without a thread per task and without blocking. Rust solves this with
*futures*: something you can ask "are you done yet?" by calling `poll`. The
answer is either "done, here is the result" or "not yet". If it is not yet,
the future arranges to be told when to try again. That notification is the
*waker*.

reloco's `task<T>` is a lazy coroutine you drive with `resume()`. These
headers add the standard polling interface on top, so a scheduler can treat
hand-written state machines and coroutines the same way.

Not included: an executor (the loop itself), timers, and Rust's `Pin`.
Coroutine frames never move, and a hand-written future should simply not be
moved after its first poll.

## `poll<T>`: done or not yet

```cpp
auto r = reloco::poll<int>::ready(7);
auto p = reloco::poll<int>::pending();

r.is_ready();                    // true
r.value();                       // 7 (checked: only valid when ready)
std::move(r).into_ready();       // optional<int>
r.map([](int v) { return v + 1; });
```

## `waker` and `context`

A `waker` is a function pointer plus a data pointer. It is trivially
copyable and never allocates, so it can sit in an interrupt-handler table.
`wake()` is `noexcept` and may be called from an interrupt if your callback is
interrupt-safe. The data it points to must outlive every copy of the waker;
reloco does not reference-count it.

```cpp
void mark_ready(void* data) noexcept { *static_cast<bool*>(data) = true; }

bool ready = false;
reloco::waker w(&mark_ready, &ready);
reloco::context cx(w);          // passed to future::poll
```

`will_wake(other)` tells whether two wakers would do the same thing, so a
future can skip re-registering an unchanged waker.

## Writing a future

C++17 has no concepts, so the check is a trait: `is_future_v<F>` is true when
`F` has a member `poll(context&)` returning a `poll<T>`.
`future_output_t<F>` gives `T`.

```cpp
struct countdown {
  int left;
  reloco::poll<int> poll(reloco::context& cx) noexcept {
    if (left == 0) return reloco::poll<int>::ready(0);
    --left;
    cx.get_waker().wake_by_ref();   // ask to be polled again right away
    return reloco::poll<int>::pending();
  }
};
```

## `poll_task<T>`: driving a coroutine

`poll_task` wraps a `task<T>`. Each `poll` resumes the coroutine once and
returns `ready(result<T>)` when it finishes, or `pending` if it suspended.

A coroutine that suspends on something external needs the waker to be woken
later. Every `poll` resumes the task with the context's waker
(`task::resume(waker)`), and tasks it awaits inherit it. A leaf awaiter copies
`reloco::current_waker(handle)` in `await_suspend` and calls `wake()` when its
event happens; the scheduler then polls again, which resumes the coroutine.

Polling after the result has been delivered is a checked failure.
