<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar

SPDX-License-Identifier: BSD-2-Clause
-->

# I/O reactor: `reloco::io`

`#include <reloco/io/platform.hpp>` gives you `reloco::io::reactor`, an event loop on the best kernel interface
the system has. `#include <reloco/io/reactor.hpp>` gives you `basic_reactor<Platform>` alone, so you can supply
your own platform, a kernel's for example.

## What it is for

One loop that waits for three kinds of things and runs a callback when one happens:

- **Readiness** of a source (`watch`): a descriptor became readable, a device has data, a peer hung up.
- **Time** (`timer`): a deadline passed, once or periodically.
- **Posted work** (`completion`): another thread, an interrupt handler or a signal handler asked the loop to run
  something.

The same loop runs in a process (on epoll, kqueue, poll, select, `io_uring` or a Windows completion port) and inside a kernel, on the kernel's own sleep
and wakeup primitives. The core contains no system calls, descriptors, threads or globals. Everything that depends
on the environment sits in a small *platform* class, and the [kernel ports](io-kernel-ports.md) page shows what
such a platform looks like on FreeBSD and Haiku.

## A first example

```cpp
#include <reloco/io/platform.hpp>

reloco::io::reactor r;
if (!r.open()) { /* the platform could not start (no epoll instance, ...) */ }

reloco::io::reactor::watch rx;
rx.on_ready([&](reloco::io::io_events ev) noexcept {
  if (ev.is_hangup()) { (void)rx.cancel(); return; }
  // read from fd until EAGAIN ...
});
(void)rx.arm(r, fd, reloco::io::interest::readable());

reloco::io::reactor::timer tick;
tick.on_expiry([]() noexcept { /* once a second */ });
tick.start_periodic(r, reloco::duration::from_secs(1));

(void)r.run(); // until stop(), or until nothing is armed, pending or posted
```

## Objects

| Type | Armed by | Callback | Safe from any thread or interrupt |
| --- | --- | --- | --- |
| `reactor::watch` | `arm(r, source, interest, trigger)` | `on_ready(void(io_events))` | `notify` (platform glue) |
| `reactor::timer` | `start_at`, `start_after`, `start_periodic` | `on_expiry(void())` | nothing |
| `reactor::completion` | `post()` | `on_run(void())` | `post` |
| `reactor::poller` | `start(r)` | `on_poll(void())` | nothing |
| `reactor::event_waiter` | `wait(event)`; `event::set()` wakes it | `on_set(void())` | nothing |

They are all intrusive. You own them: as globals, inside your own structures, inside a coroutine frame. The reactor
only links them, and nothing allocates. They cannot be copied or moved. A callback is a `reloco::inplace_function`
with room for `RELOCO_IO_HANDLER_CAPACITY` bytes of captures (four pointers by default). A larger lambda fails to
compile; capture a pointer to a structure instead.

The reactor itself is also neither copyable nor movable, because objects point to it.

### Events and triggers

`io_events` is a small set of flags: `readable`, `writable`, `priority`, `error`, `hangup`. A watch asks for some of
the first three (its *interest*) and always also gets `error` and `hangup`.

| Trigger | Meaning |
| --- | --- |
| `trigger::level` (default) | The callback runs again after it returns, for as long as the source stays ready. |
| `trigger::edge` | The callback runs when the source *becomes* ready. Read until it would block. |
| `trigger::oneshot` | The callback runs once, then the watch is disarmed until `rearm`. |

`rearm(interest)` also changes what a watch asks for. A oneshot watch that fired stays attached but does not count
as work: `run` can return while it waits for `rearm`.

### Timers

Timers are kept in a red-black tree ordered by deadline. Timers with the same deadline fire in the order they were
started. A periodic timer counts its next deadline from the previous one, not from when its callback ran, so it does
not drift. If the loop was busy and whole periods passed, the timer runs once and `overruns()` says how many
deadlines it skipped.

`interval` (`<reloco/io/interval.hpp>`) is a periodic timer with a choice of what to do about ticks that were missed:
`burst` (they all come at once), `delay` (they are dropped, and the next one is a period from now) or `skip` (they are
dropped, and the next one is when it was planned). It calls a handler, or a coroutine awaits `tick(interval)`.

### Completions

`post()` queues the completion and wakes the loop. It is one atomic operation and a lock-free push, so it is safe
from another thread, from an interrupt handler and, on the user-space platforms, from a signal handler. Posting a
completion that is already queued does nothing and returns `false`. That makes a completion a coalescing "something
changed, look again" signal as well as a way to hand work to the loop.

### Pollers

Hardware that cannot wake the loop (a device without an interrupt, a controller the driver must poll) is served by
a `poller`: while it is armed, its callback runs once every round of the loop, taking turns with the other ready
callbacks, and the loop does not sleep. Each round also lets the platform collect readiness without waiting, so
watches and timers keep firing. An armed poller counts as work, so `run` keeps going; `stop()` it, or destroy it, to
let the loop sleep again.

```cpp
reactor::poller nic_poll;
nic_poll.on_poll([&nic]() noexcept { nic.poll(); }); // receive what arrived, complete sends
nic_poll.start(r);
```

### Events

An `event` is a manual-reset flag. Each `event_waiter` waits on one event; `set()` posts every waiting callback (as a
completion) and leaves the flag set, so a later `wait` is posted at once, until `reset()`. A waiter keeps `run`
going while it waits; `cancel()` or its destructor ends the wait and takes back a callback posted but not yet run.
Coroutines use `wait_event(r, ev[, cancel])`, and `with_timeout` for a time limit.

### Cancellation

`reactor::cancel_signal` is a stop request that can be raised from anywhere and is answered on the reactor.
`emit()` is lock-free and safe in interrupt handlers. Every `reactor::cancel_slot` connected to the signal then
runs its callback on the reactor, as an ordinary object: serialized, on its strand if it has one, and safe to
destroy from any thread.

The signal is sticky. Once emitted it stays emitted until `reset()`, and a slot connected afterwards runs at once,
so it does not matter whether the operation started before or after the stop request. Slots queued by one emit run
in the same `poll()` pass as the emit.

```cpp
// A read that gives up after 5 seconds.
reactor::cancel_signal timed_out(r);
reactor::timer deadline;
deadline.on_expiry([&]() noexcept { timed_out.emit(); });

reactor::cancel_slot stop_read;
stop_read.on_cancel([&]() noexcept { (void)rx.cancel(); /* report the timeout */ });
stop_read.connect(timed_out);

deadline.start_after(r, reloco::duration::from_secs(5));
```

One signal can stop many operations: give every operation of a connection its own slot on the connection's signal,
and emit it when the connection goes away. `slot.disconnect()` drops a callback that was queued but has not run. The
signal must outlive its slots.

`reactor::timeout_signal` is a cancel signal with a timer: `start_after(d)` or `start_at(t)`, and it emits itself
when the time is up. Pass `timeout.signal()` to any operation that takes a signal; `expired()` then tells a timeout
from another cancellation. `link(outer)` makes it follow another signal as well, so one signal covers both.

```cpp
reactor::timeout_signal timeout(r);
timeout.start_after(reloco::duration::from_secs(5));
io::async_read_some(rd, fd, buf, [&timeout](reloco::result<std::size_t> n) noexcept {
  timeout.stop();
  if (!n && timeout.expired()) { /* timed out */ }
}, timeout.signal());
```

This is separate from `reloco::cancellation_source`, which work checks by polling or waits on by blocking.
Code that has a `cancellation_source` and also wants to stop reactor operations emits a signal next to
`source.cancel()`.

### Lifetime rules

- A callback may cancel, restart or destroy its own object. The reactor touches nothing after a callback returns.
- `cancel()` removes an object completely, including readiness that was noticed but not yet dispatched, and
  returns whether a callback was still to come.
- Destroying an armed object cancels it.
- Destroying the reactor while objects are still armed is a bug, and asserts.
- On the descriptor platforms, cancel a watch *before* closing its descriptor.

## Running the loop

| Call | Sleeps? | Returns |
| --- | --- | --- |
| `run()` | yes | at `stop()`, or when nothing is armed, pending or posted |
| `run_for(d)`, `run_until(t)` | yes | like `run`, or at the deadline |
| `run_one()` | yes | after one callback |
| `poll()` | no | after one pass over what is ready now |
| `poll_one()` | no | after at most one callback |

All of them return `result<std::size_t>`, the number of callbacks run, or the platform's error.

`poll()` makes exactly one pass. Work that becomes ready during the pass waits for the next call: a level-triggered
source that is still ready, a completion posted from its own callback, a timer restarted with no delay. So `poll()`
always returns, which matters when it is called from a kernel's soft interrupt or idle hook, or from inside another
event loop.

`stop()` can be called from anywhere and makes the running `run*` return as soon as the current callback does.
`restart()` clears it. A `reactor::work_guard` keeps `run` from returning for lack of work, for a loop that waits
for posts from elsewhere.

`next_expiry()` gives the earliest timer deadline, for a loop driven from outside by `poll`: see the
[kernel ports](io-kernel-ports.md#two-ways-to-drive-the-reactor).

### Threads

The second template argument picks the threading policy.

- **`single_threaded`** (the default): one context runs the reactor and also does everything else: arming,
  starting, cancelling and destroying objects. Nothing is locked.
- **`multi_threaded`**: any number of threads call `run` or `poll` on the same reactor, and objects can be armed,
  started, posted, cancelled and destroyed from any thread. The locks come from the platform (`Platform::sync`),
  so a kernel uses its own mutexes and condition variables.

With either policy three things are safe from anywhere, including interrupt handlers: `watch_base::notify`,
`completion::post` and `stop`.

```cpp
using mt_reactor = reloco::io::basic_reactor<reloco::io::epoll_platform, reloco::io::multi_threaded>;
mt_reactor r;
(void)r.open();
mt_reactor::work_guard guard(r);
std::thread workers[4];
for (auto &t : workers) t = std::thread([&r] { (void)r.run(); });
// ... arm, post, start from anywhere ...
r.stop();
for (auto &t : workers) t.join();
```

What `multi_threaded` asks of the callbacks: they must be **Send**, because each runs on whichever thread drives the
reactor (Rust's multi-threaded runtimes take only `F: Send` for the same reason). `on_ready`, `on_expiry`, `on_run`,
`on_cancel`, the `async_*` functions and `signal_set::async_wait` state the bound with `RELOCO_REQUIRE_SEND_IF`, so
reloco-tidy's `reloco-send-sync` reports a callback that captures, say, a `cell` or an `rc`, but only for a
`multi_threaded` reactor. Capture atomics, a `guarded_mutex`, or values moved in.

What `multi_threaded` guarantees:

- **One object's callbacks never overlap.** A watch that becomes ready again, or a completion posted again, while its
  callback runs on one thread is held back and dispatched after that callback returns.
- **Strands.** Objects put on the same `reactor::strand` (`set_strand(s)` on a watch or timer, or a completion
  constructed with the strand) never run concurrently with each other either. Ready objects of a busy strand wait
  their turn, in the order they became ready.
- **`cancel()` does not wait.** It stops future callbacks and returns whether one was still to come, but a callback
  already running on another thread finishes.
- **Destroying waits.** The destructor cancels and then, if the object's callback is running on another thread,
  waits for it to return. Called from inside the object's own callback, it does not wait (the reactor then touches
  nothing of the object). Do not destroy an object from a callback that the object's own callback is waiting for.
- **Leader and followers.** One thread at a time sleeps in the platform's `wait`. The others wait on a condition
  variable and take over as work arrives, so a burst of readiness spreads over the threads.

Platform costs in `multi_threaded` mode:

- **epoll and kqueue** collect readiness inside `wait`. A watch cancelled while another thread is in `wait` may
  already be in that wait's event buffer, so `cancel` interrupts the wait and lets it finish first. Arming and
  re-arming need nothing extra.
- **poll and select** hand the whole watch table to the kernel. Every arm, re-arm and cancel interrupts the
  thread in `wait` and keeps all threads out of the kernel until the table has changed.
- Kernel ports, whose sources call `notify` directly, need neither.

## Reading and writing descriptors

The reactor reports readiness; `<reloco/io/fd_ops.hpp>` (C++17) adds the operations that most code wants on
top of it: `async_read_some`, `async_read`, `async_write_some`, `async_write`, `async_accept` and `async_connect`.
Each is run by an operation object that the caller owns and that holds everything the operation needs: a watch, a
completion, a cancel slot and the handler. Starting one allocates nothing.

On Windows, with `iocp_platform`, the first four work on sockets in the same way, but hand whole requests to the system
instead of waiting for readiness; accept and connect through [`sockets.hpp`](#sockets).

```cpp
struct session {
  session(reactor &r, int fd) noexcept : fd(fd), rd(r), wr(r) {}
  void read() noexcept {
    io::async_read_some(rd, fd, reloco::span<std::byte>(buf), [this](reloco::result<std::size_t> n) noexcept {
      if (!n || n.value() == 0) return; // error, cancelled, or end of file
      io::async_write(wr, fd, reloco::span<const std::byte>(buf).first(n.value()),
                      [this](reloco::result<std::size_t> w) noexcept { if (w) read(); });
    });
  }
  int fd;
  reloco::array<std::byte, 4096> buf{};
  io::read_some_operation<reactor> rd;
  io::write_operation<reactor> wr;
};
```

| Operation object | Started by | Handler gets |
|---|---|---|
| `read_some_operation<R>` | `async_read_some(op, fd, buf, h[, cancel])` | bytes read, at most `buf.size()`; 0 at end of file |
| `read_operation<R>` | `async_read(op, fd, buf, h[, cancel])` | bytes read: `buf.size()`, or fewer at end of file |
| `write_some_operation<R>` | `async_write_some(op, fd, data, h[, cancel])` | bytes written |
| `write_operation<R>` | `async_write(op, fd, data, h[, cancel])` | `data.size()` |
| `accept_operation<R>` | `async_accept(op, listen_fd, h[, cancel])` | a new `owned_c_fd`, non-blocking and close-on-exec |
| `connect_operation<R>` | `async_connect(op, fd, sockaddr, h[, cancel])` | success once connected, or the error |

How they behave:

- **The handler runs exactly once per start, and always from the reactor**, never inside the `async_*` call. When
  the system call succeeds at once, the outcome is posted. So a handler that starts the next operation, as above,
  never recurses: the stack stays flat however long the chain.
- Each operation tries the system call first and waits for readiness only if it would block. It then tries again
  from the reactor, rearming after a spurious wakeup or partial progress. A descriptor that is already ready costs
  no reactor round trip.
- `op.cancel()`, or emitting the `cancel_signal` passed at the start, ends the operation with
  `operation_canceled`. If the operation has already moved data, it completes normally instead, so nothing read from
  the descriptor is thrown away. `async_read` and `async_write` may have moved part of the buffer before an error or
  cancellation; use the `_some` forms to account for every byte.
- Start an operation object again only from its handler or after its handler has run (`busy()` tells). Run one read
  and one write at a time per descriptor. Destroying an operation object drops a handler that has not run.
- The descriptor must be non-blocking. Writes to sockets use `MSG_NOSIGNAL` where it exists, so a closed peer gives
  `broken_pipe` rather than `SIGPIPE`; elsewhere (macOS), and for pipes, ignore `SIGPIPE` or set `SO_NOSIGPIPE`.
- Constructed with a strand (`read_some_operation<R> rd(r, strand)`), the handler runs on that strand.

## Signals

`<reloco/io/signals.hpp>` (C++17, POSIX) delivers POSIX signals on the reactor, as an ordinary handler call rather
than inside a signal handler.

```cpp
io::signal_set<reactor> sigs(r);
(void)sigs.add(SIGINT);
(void)sigs.add(SIGTERM);
sigs.async_wait([&r](reloco::result<int> signo) noexcept {
  if (signo) r.stop();
});
(void)r.run();
```

- **reloco changes a signal's action only when you `add` it**, and never installs, ignores or blocks a signal by
  itself, `SIGPIPE` included. The first set to add a signal saves its previous action; the last to remove it
  restores that action. Leave the action alone while a set has it.
- The signal handler does only async-signal-safe things: it counts the signal for every set that added it and wakes
  that set's descriptor (an eventfd or a pipe). Waiting is a descriptor operation, so it works on every platform.
- `async_wait(handler[, cancel])` waits for one signal; the handler gets its number, exactly once and always from
  the reactor. One wait at a time per set; only a pending wait keeps `run()` going. `cancel()` ends it.
- Signals that arrive while nobody waits are counted and handed out by the next waits, one per occurrence. The
  kernel itself merges a standard signal sent again while it is still pending.
- Several sets, on one reactor or several, may add the same signal: each gets every occurrence. At most
  `RELOCO_IO_MAX_SIGNAL_SETS` (16) sets have signals at a time, and only signals below 64; `SIGKILL` and `SIGSTOP`
  cannot be caught.
- Threads should not block a signal a set waits for, or no thread receives it.

## Blocking work

`<reloco/io/blocking_pool.hpp>` (C++17, hosted) runs work that cannot help blocking on threads of its own: name
lookup, a library without an asynchronous interface, a long computation. The outcome comes back through the reactor.

```cpp
io::blocking_pool pool;
(void)pool.start(4);                                   // four threads, for any number of reactors

io::blocking_op<reactor, int> op(r, pool);
op.start([]() noexcept { return slow(); }, [](reloco::result<int> v) noexcept { /* ... */ });

auto v = co_await io::run_blocking(r, pool, [&]() noexcept { return slow(); }, stop);      // C++20
```

- The pool never grows: work beyond its threads waits in a queue. `start` is the only call that allocates; the work
  is kept in the operation. `pool.serve()` lends it a thread the program made itself.
- The work must be Send and `noexcept`. If it returns a `result<T>`, the handler gets that, not a nested one.
- **Work that has begun cannot be stopped.** Cancelling takes back only work still in the queue, and destroying the
  operation or the coroutine waits for work that runs. So the work may borrow from the coroutine that awaits it.
- `pool.stop()`, which the destructor calls, runs what is queued and ends the threads.

## Files

A disk file is always "ready", so waiting for readiness does not keep a read from blocking. `<reloco/io/file.hpp>` has
one set of operations for every platform: they are requests on `io_uring` and IOCP where the system has one, and run on
a `blocking_pool` otherwise. Pass a pool that is running in either case:

```cpp
auto f = co_await io::async_open(r, pool, std::move(path), reloco::fd_open_options::read_only());
auto n = co_await io::async_read_at(r, pool, *f, offset, buf);          // buf.size(), or fewer at the end
auto all = co_await io::async_read_file(r, pool, std::move(name), limit);   // vector<std::byte>
```

- Every read and write names its offset, so several can run on one file at the same time. Files opened to append are
  refused.
- `async_write_at`, `async_sync_all`, `async_sync_data`, `async_file_size` and `async_set_file_size` complete the set.
  In C++17 each has an operation object made from the reactor and the pool, such as `read_at_operation<reactor>`.
- On Windows a file works only with the first reactor that uses it.

## Child processes

`<reloco/io/child.hpp>` (C++17, POSIX) waits for a `posix::child` to end.

```cpp
io::wait_child_operation<reactor> op(r);
io::async_wait_child(op, child, [](reloco::result<reloco::posix::exit_status> s) noexcept { /* ... */ });

auto status = co_await io::async_wait_child(r, child, stop);                               // C++20
```

- It watches a descriptor for that one process (a pidfd on Linux 5.3 or later, a kqueue on the BSDs and macOS), so
  it works on every platform that watches descriptors and needs no `SIGCHLD` handler. Elsewhere it ends with
  `unsupported_operation`; run `child.wait()` on a `blocking_pool` instead.
- Cancelling ends the wait, not the child.
- Unlike `child::wait`, it leaves the input pipe alone. Close it (`take_input()`) if the child reads to its end.

On Windows, `<reloco/io/handle_wait.hpp>` waits for any handle that gets signaled, a process among them:
`handle_waiter<reactor>`, and `co_await io::wait_handle(r, process[, cancel])`.

## File changes

`<reloco/io/file_watch.hpp>` (C++17) tells when files and directories change, through inotify, `EVFILT_VNODE` or
`ReadDirectoryChangesW`.

```cpp
io::file_watcher<reactor> w(r);
(void)w.open();
auto id = w.add(path, io::file_events::created() | io::file_events::removed());
w.async_next([](reloco::result<io::file_change> c) noexcept { /* c->watch, c->kinds, c->name */ });

auto c = co_await io::next(w, stop);                                                       // C++20
```

| | Linux | BSDs, macOS | Windows |
|---|---|---|---|
| Can watch | anything | anything that opens for reading | directories |
| An entry of a directory comes or goes | its name | the directory is `modified`, no name | its name |
| A file in a directory is written | `modified` | not told: watch the file | `modified` |
| Each watch holds | nothing | an open file | a handle and 4 KiB |

- **Take a change as a hint and look at what is there now.** Changes may be merged or split, and `overflow` says that
  some were lost.
- Directories below a watched one are not included.
- Many programs save a file by renaming a new one over it. A watch on the file then follows the old one, so watch the
  directory.
- `c->name` is valid until the next wait starts.

## Coroutines

`<reloco/io/coroutine.hpp>` (C++20) lets a `reloco::task` wait on the reactor. Each awaitable keeps the watch,
timer or completion it needs inside itself, so inside the coroutine frame: waiting allocates nothing beyond the
frame, which comes from `default_allocator()` like every `task` frame.

| Awaitable | Yields | Ends when |
|---|---|---|
| `wait_ready(r, source, what[, cancel])` | `result<io_events>` | the source has `what` (or `error`/`hangup`); a oneshot watch |
| `sleep_until(r, at[, cancel])`, `sleep_for(r, d[, cancel])` | `result<void>` | the deadline passes |
| `tick(interval[, cancel])` | `result<interval_tick>` | the next tick is due (`<reloco/io/interval.hpp>`) |
| `schedule(r)` | nothing | the reactor gets to it: moves onto the reactor, or lets queued work run first |
| `schedule(r, strand)` | nothing | as `schedule(r)`, and the code up to the next suspension runs on the strand |
| `async_read_some(r, fd, buf[, cancel])`, `async_read`, `async_write_some`, `async_write` | `result<std::size_t>` | as in [Reading and writing descriptors](#reading-and-writing-descriptors) (`<reloco/io/async_fd.hpp>`) |
| `async_accept(r, fd[, cancel])` | `result<owned_c_fd>` | a connection is accepted |
| `async_connect(r, fd, sockaddr[, cancel])` | `result<void>` | the connection is established |
| `wait_signal(set[, cancel])` | `result<int>` | a signal of the `signal_set` arrives (`<reloco/io/signals.hpp>`) |
| `async_wait_child(r, child[, cancel])` | `result<posix::exit_status>` | the [child process](#child-processes) has ended (`<reloco/io/child.hpp>`) |
| `wait_handle(r, handle[, cancel])` | `result<void>` | the Windows handle is signaled (`<reloco/io/handle_wait.hpp>`) |
| `next(watcher[, cancel])` | `result<file_change>` | [something changed](#file-changes) (`<reloco/io/file_watch.hpp>`) |
| `next(acceptor[, cancel])`, `next(receiver[, cancel])` | `result<owned_c_fd>`, `result<uring_buffer>` | a connection or data has arrived ([io_uring streams](#io_uring-streams-and-registered-memory) only) |
| `run_blocking(r, pool, work[, cancel])` | `result<T>` | the [blocking work](#blocking-work) has returned (`<reloco/io/blocking_pool.hpp>`) |
| `wait_event(r, ev[, cancel])` | `result<void>` | the event is set (at once if it already is) |
| `with_timeout(r, d, make[, cancel])`, `with_deadline(r, at, make[, cancel])` | what the wrapped wait yields | the wrapped wait ends, or the time is up: `timed_out` |
| `when_all(tasks...)` | `tuple<result<T>...>` | every task has finished |
| `when_any(stop, tasks...)` | `when_any_result<T>{index, value}` | the first task has finished, `stop` is emitted, and the others have ended |
| `try_when_all(stop, tasks...)` | `result<tuple<T...>>` | every task has finished; at the first error `stop` is emitted, and the error is the result (`<reloco/io/task_group.hpp>`) |
| `group.join()` | `result<void>` | every task of the `task_group` has ended |
| `acquire(semaphore, n[, cancel])` | `result<semaphore_permit>` | `n` permits are free (`<reloco/io/async_sync.hpp>`) |
| `lock(async_mutex[, cancel])` | `result<async_mutex_guard>` | the mutex is free |
| `send(channel, value[, cancel])` | `result<void>` | the [channel](#channels) has room (`<reloco/io/async_channel.hpp>`) |
| `receive(channel[, cancel])`, `receive(r, broadcast_receiver[, cancel])` | `result<T>` | there is a value |
| `changed(r, watch_receiver[, cancel])` | `result<void>` | the `async_watch` has a value not seen yet |
| `async_read_line(r, fd, in[, cancel])`, `async_read_until`, `async_read_frame` | `result<optional<...>>` | a [whole message](#buffered-messages) is there; empty at the end (`<reloco/io/buffered.hpp>`) |
| `async_read_exact(r, fd, in, buf[, cancel])`, `async_write_buffered(r, fd, out, data[, cancel])`, `async_flush(r, fd, out[, cancel])` | `result<void>` | everything is read, taken or written |
| `async_accept(r, listener[, cancel])`, `async_tcp_connect(r, address[, cancel])` | `result<tcp_connection>`, `result<tcp_stream>` | there is a [connection](#sockets) (`<reloco/io/sockets.hpp>`) |
| `async_receive_from(r, socket, buf[, cancel])`, `async_send_to(r, socket, data, to[, cancel])` | `result<datagram>`, `result<std::size_t>` | a datagram has arrived, or is sent |
| `resolve(r, pool, host, port[, cancel])` | `result<vector<socket_address>>` | the name is looked up |
| `connect_any(r, addresses[, cancel])` | `result<tcp_stream>` | one of the addresses has answered |
| `serve(r, listener, options, make, shutdown)` (a `task<void>`) | `result<void>` | the [server](#servers) has shut down (`<reloco/io/server.hpp>`) |
| `copy(r, from, to, buffer[, cancel])` | `result<std::uint64_t>` | `from` has ended, and [everything is written](#copying) (`<reloco/io/copy.hpp>`) |
| `copy_both(r, a, b, buffer, buffer[, cancel])` | `result<copy_totals>` | both directions have ended |
| `send_file(r, socket, file, offset, length[, cancel])` | `result<std::uint64_t>` | that part of the file is sent |
| `submit(r, request[, cancel])` | `result<std::size_t>` | the kernel has carried out the request (`<reloco/io/op.hpp>`, [io_uring and IOCP](#whole-operations-io_uring-and-iocp) only) |

With a `cancel_signal`, a wait also ends when the signal is emitted, before or during the wait, with
`error::operation_canceled`, and its watch or timer is cancelled. Awaiting the result again (`co_await
std::move(r)`) passes an error up to the caller, as with every `result` in a `task`.

```cpp
reloco::task<void> serve(reactor &r, int fd, reactor::cancel_signal &stop) {
  for (;;) {
    auto ev = co_await reloco::io::wait_ready(r, fd, reloco::io::interest::readable(), stop);
    co_await std::move(ev); // operation_canceled ends serve() once `stop` is emitted
    // read until EAGAIN, write the replies ...
  }
}

reactor::cancel_signal stop(r);
(void)reloco::io::spawn(r, serve(r, fd, stop), [](reloco::result<void> &&) noexcept { /* finished */ });
(void)r.run(); // returns once serve() has ended
```

These are additions: every one has a C++17 form, which is the primary API. A coroutine form may still be
implemented on its own, inside the coroutine frame, where that is cheaper. `with_timeout` matches
`reactor::timeout_signal`. `when_all` and `when_any` combine tasks, so they exist only for coroutines.

`with_timeout` wraps any wait that takes a cancel signal. It calls `make` with a signal of its own and turns the
wait's `operation_canceled` into `timed_out` when the time ran out:

```cpp
auto n = co_await io::with_timeout(r, reloco::duration::from_secs(5),
                                   [&](auto &sig) noexcept { return io::async_read_some(r, fd, buf, sig); });
```

`when_all` and `when_any` run several tasks at once. The tasks start inside the `co_await`, and the awaiting
coroutine resumes on the thread that finishes the last one. Each child needs a small frame of its own. `when_any`
emits its `stop` signal when the first task finishes and still waits for the others, so give `stop` to their waits;
all its tasks yield the same `T`.

`spawn(r, task[, done])` runs a task detached; a `local_task` only on a single-threaded reactor. On a single-threaded
reactor, `task_handle<Reactor, T>` runs a task the caller keeps hold of (tokio's `JoinHandle`): `h.spawn(task)`,
`co_await h.join()` for its `result<T>`, and `h.abort()` (`abort_now()` from outside the task, at once), which destroys the suspended task from the reactor loop
(cancelling the waits it is in) and finishes it with `operation_canceled`. It starts from the reactor, not inside `spawn`, keeps `run()` going
until the task ends, then calls `done` with its `result<T>` on the reactor and frees the frame. It fails with
`allocation_failed` when the frame cannot be allocated.

### Task groups

`task_group` (`<reloco/io/task_group.hpp>`) runs any number of tasks, started as you go, that all end before the
group does:

```cpp
reloco::task<void> fetch_all(const reactor &r, reloco::span<const int> fds, const reactor::cancel_signal &shutdown) {
  io::task_group<reactor> group(r, shutdown);            // the outer signal is optional
  for (int fd : fds) {
    if (!group.spawn(fetch(r, fd, group.stop_signal()))) break;
  }
  auto all = co_await group.join();                      // the first error, once every task has ended
  co_return co_await std::move(all);
}
```

- The first task that fails emits `stop_signal()`; so do `stop()` and the outer signal. Give it to the tasks' waits.
  After `stop()`, tasks that end with `operation_canceled` do not count as failures.
- Tasks are asked to end, never destroyed, so a group works on a multi-threaded reactor too. A task that ignores the
  signal is waited for.
- `co_await join()` on every path out of the scope. Destroying a group whose tasks still run aborts the program, since
  they may use what the scope owns.
- A task of the group may spawn more tasks into it.

### Semaphores and mutexes

`semaphore<Reactor>` and `async_mutex<Reactor, T>` (`<reloco/io/async_sync.hpp>`) make callbacks and coroutines wait
instead of threads. A guard may be held across a `co_await`, which a `guarded_mutex` guard must not be:

```cpp
io::semaphore<reactor> slots(r, 8);
io::async_mutex<reactor, connection> shared(r, std::move(c));

auto permit = co_await io::acquire(slots);     // given back when it is destroyed
auto held = co_await io::lock(shared, stop);   // unlocked when it is destroyed
```

Waiters are served in order, and one that wants many permits is not overtaken. Cancelling a wait loses no permit. In
C++17, `semaphore_waiter` and `async_mutex_waiter` give the permit or guard to a handler, which always runs from the
reactor.

### Channels

`<reloco/io/async_channel.hpp>` has three channels, for one reactor's callbacks and coroutines:

- `async_channel<Reactor, T>` queues values for one receiver each, up to the capacity given to `open`. Senders wait
  while it is full. With a capacity of one it serves as a oneshot.
- `async_watch<Reactor, T>` keeps only the latest value, which every receiver sees.
- `async_broadcast<Reactor, T>` gives every value to every receiver. A receiver that falls too far behind gets
  `capacity_exceeded` once and goes on with the oldest value kept; `take_missed()` tells how many it lost.

```cpp
io::async_channel<reactor, job> jobs(r);
if (!jobs.open(64)) return;

auto sent = co_await io::async_send(jobs, std::move(j));  // invalid_state once it is closed
auto next = co_await io::async_receive(jobs);             // container_empty once it is closed and empty
```

A cancelled `async_receive` takes no value. In C++17, `async_send`, `async_receive` and `async_changed` do the same with a
handler, run by a `send_operation`, `receive_operation`, `changed_operation` or `broadcast_operation`. With a
`multi_threaded` reactor, a thread that runs no reactor uses `blocking_send` and `blocking_receive`
(`<reloco/io/blocking_channel.hpp>`). A wait on a channel does not keep `run()` going.

### Buffered messages

`<reloco/io/buffered.hpp>` reads whole messages from a descriptor through a `read_buffer`, whose size, chosen when it
is made, is also the longest message:

```cpp
auto line = co_await io::async_read_line(r, peer, in);   // result<optional<string_view>>: empty at the end
auto frame = co_await io::async_read_frame(r, peer, in, io::length_prefix(4));
```

- What a read gives refers to the buffer, and is valid until the next read with it.
- A message that cannot fit fails with `capacity_exceeded` (lines) or `message_too_large` (frames), and one cut off by
  the end of the stream with `out_of_bounds`, except that a last line needs no newline.
- Cancelling a read loses nothing: what has arrived stays in the buffer for the next one.
- `write_buffer` collects small writes. Nothing flushes it by itself: end with `async_flush`.

### Sockets

`<reloco/io/sockets.hpp>` runs the sockets of `net/socket.hpp`, which are the same on POSIX and Windows, on a reactor:

```cpp
auto server = co_await io::connect_host(r, pool, std::move(host), 443, stop);   // result<net::tcp_stream>
```

`connect_host` (in C++17, `host_connector`) looks the name up on a thread of a `blocking_pool` (`resolve`) and connects
to one of its addresses (`connect_any`, `tcp_connector`). That tries the addresses in turn, alternating between IPv6 and IPv4. It starts the
next one when one fails or has not answered for 250 ms, up to four at a time. The first connection wins and the others
are closed (RFC 8305). `tcp_listen` and `udp_bind` make sockets that do not block, which the operations need. On
Windows a socket works only with the first reactor that uses it.

`async_receive_many` waits for datagrams and takes all that are there, up to the number of your buffers, in one system
call where there is one for it (`recvmmsg`). `udp_socket::send_many` is the same for sending. `bind_shared`,
`join_group` and the `set_multicast_` functions are for multicast.

#### Names without threads

`<reloco/io/dns.hpp>` asks DNS servers from the reactor itself, so a lookup needs no thread and can be cancelled at once:

```cpp
const auto names = io::system_resolver();                                       // once: /etc/resolv.conf, /etc/hosts
auto server = co_await io::connect_host(r, *names, std::move(host), 443);
const io::tcp_dialer dialer(r, *names);                                         // for http_client
```

Give it where a `blocking_pool` would go; `resolve` (in C++17, `dns_lookup`) gives only the addresses. It knows search
domains, several servers with timeouts, aliases, and TCP for long answers. It does not know mDNS (`.local`: see below),
`nsswitch.conf` or DNSSEC, and remembers nothing. Elsewhere than on POSIX, fill in a `net::dns::resolver_config`.

#### Names and services on the local network

`<reloco/io/mdns.hpp>` speaks mDNS and DNS-SD, as Bonjour and Avahi do, without a server:

```cpp
const auto socket = io::mdns_socket();                                          // one for each runner and interface
net::mdns::responder offer({"lamp", addresses}, services);                      // {"Lamp", "_http._tcp", 80}
io::mdns_runner<io::reactor, net::mdns::responder> runner(r);
runner.start(*socket, offer, random, [](auto &) noexcept {}, on_end);           // lamp.local, until runner.leave()
```

`net::mdns::browser` finds the services of a type, and `net::mdns::host_query` the addresses of a name; run them the same
way, or with `co_await io::mdns_run(...)`. A name that another host has already gets a number: ask `host_name` and
`instance_name`. Anybody on the network can answer, so what is found is a hint and no proof of who it is.

### Unix sockets

`<reloco/io/unix_sockets.hpp>` (POSIX) adds what is special to Unix sockets: `async_unix_connect`, datagrams
(`async_send`, `async_send_to`, `async_receive_from`), and `async_write_with_fds`/`async_read_with_fds`, which pass open
descriptors to another process. Everything else works on a `unix_stream` as on any descriptor.

On Linux, a path that begins with `@` is a name in the abstract namespace: no file, and gone with its socket. A file
whose name begins with `@` is `./@name`. Elsewhere `@name` is `unsupported_operation`.

`async_send_to` gives `try_again` when the receiver's queue is full, because the system cannot wait for that. A
connected socket can: use `async_send`.

### Servers

`<reloco/io/server.hpp>` accepts connections until it is told to stop:

```cpp
reloco::task<void> session(net::tcp_connection peer, io::server_signals<reactor> end);

io::server_options options;
options.max_connections = 500;                       // more wait in the listener's queue
options.grace = reloco::duration::from_secs(10);     // for open connections, once `shutdown` is emitted
auto ended = co_await io::serve(r, listener, options, session, shutdown);
```

- `end.closing()` is emitted when the shutdown begins: finish the current request. `end.stop()` is emitted when the
  grace period is over: give it to every wait.
- When the system is out of descriptors or memory, it tries again after 5 ms, then after longer pauses up to 1 s.
- In C++17, `accept_loop` does the accepting: it gives a handler each connection with a permit of a `semaphore`.

### Copying

`<reloco/io/copy.hpp>` moves bytes between streams through a buffer of yours: `async_copy` one way, `async_copy_both` both ways, as
a proxy does. When one side of `async_copy_both` stops writing, it tells the other (`shutdown`) and goes on with the opposite
direction. On Linux `async_copy` also takes a `splice_pipe` instead of the buffer, and the bytes never leave the kernel.
`async_send_file` has the kernel read the file (`sendfile`, `TransmitFile`). In C++17: `async_copy`, `async_copy_both`,
`async_send_file`.

`splice` and `sendfile` raise `SIGPIPE` when the peer is gone: ignore it in a program that uses them.

Either side of a copy may also be a stream.

### Streams

What reads, writes, splits messages and copies also takes a *stream* in place of the descriptor: any type with the
functions that `<reloco/io/stream.hpp>` lists, such as an encrypted or a compressed connection. So one function
template serves them all:

```cpp
template <typename Reactor, typename Stream>
reloco::task<void> session(const Reactor &r, const Stream &peer);       // a net::tcp_stream, or a stream

io::memory_stream_pair<reactor> pair(r);                                // <reloco/io/memory_stream.hpp>
(void)pair.open(4096);
(void)io::spawn(r, session(r, pair.first()));                           // a test without sockets
```

- `memory_stream_pair` is two connected streams in memory. A small capacity makes everything arrive in pieces, which
  finds code that expects whole messages.
- `sim_stream_pair` (`<reloco/io/network_sim.hpp>`) is the same with a bad network between them: bytes take time, and
  the connection hangs or breaks where you say. `sim_network` has UDP sockets on such a network.
- `socket_stream` makes a socket a stream, for a type that wraps another stream.
- `async_finish` tells the other side that nothing more will come, as `shutdown` does on a socket.
- In C++17 the operation objects are named for the stream: `stream_read_line_operation<Stream>`.

### HTTP and WebSocket

`<reloco/io/http.hpp>` and `<reloco/io/websocket.hpp>` read the messages of `http.hpp` and `websocket.hpp` from a
descriptor or a stream. They are the parts of a server or client; for whole ones see the next two sections.

```cpp
auto head = co_await io::async_read_head(r, peer, in);                  // result<optional<span<const std::byte>>>
reloco::array<http::header, 32> storage{};
auto request = http::parse_request(**head, storage.as_span());          // views into `in`, until the next read
http::body_decoder body(*framing);                                      // from http::framing_of(*request)
auto part = co_await io::async_read_body(r, peer, in, body);            // empty at the end

websocket::message_reader messages(websocket::role::server, longest);   // after the handshake, with the same `in`
auto m = co_await io::async_read_message(r, peer, in, messages);        // result<optional<websocket::message>>
```

- The `read_buffer` limits the head, the header storage their number, and the `message_reader`'s storage a message. A
  body is only as long as you go on reading: count it.
- Give every wait a `cancel_signal` or a `with_timeout`; a peer that sends nothing otherwise keeps its connection.
- Write with a `write_buffer`: `append` the bytes of a `head_writer`, then `append_chunk` or `append_message`.
- WebSocket messages can be compressed: see [`websocket.hpp`](reference.md#websockethpp).

### MQTT

`<reloco/io/mqtt.hpp>` is an MQTT client, 3.1.1 or 5, over any stream:

```cpp
io::mqtt_client<reactor> client;
const auto on_event = [&client](const mqtt::event &e) noexcept {
  if (e.kind == mqtt::event_kind::connected) (void)client.subscribe("greenhouse/3/set/#");
  if (e.kind == mqtt::event_kind::message) apply(e.topic, e.data);
};
auto end = co_await io::run_mqtt(r, client, server, options, on_event);          // as long as the connection lasts

(void)client.publish("greenhouse/3/temperature", "21.5");                       // meanwhile, from anywhere
```

- `publish` and `subscribe` only put a packet in a buffer. `capacity_exceeded`: try again after the next `published`.
- Acknowledgements and pings are sent for you. A server that is silent for `keep_alive` ends the run with `timed_out`.
- After the run, connect again and run the same client: it knows which messages have to go to `publish_again`.
- In C++17, `mqtt_run` does this with a handler.

### CoAP and Modbus

`<reloco/io/coap.hpp>` sends CoAP requests until they are answered, and answers them:

```cpp
coap::message_writer w(request);
w.begin(coap::type::confirmable, coap::code::get, id, coap::token::of(random));
w.uri_path("sensors/temperature");
auto m = co_await io::coap_request(r, socket, server, *w.finish(), buffer);     // m->payload() is in buffer

io::coap_server<reactor> server(r);
server.start(socket, [&](io::coap_call &c) noexcept {
  if (!c.request().path_is("sensors/temperature")) return c.respond(coap::code::not_found);
  auto &out = c.begin(coap::code::content);
  if (auto n = write_cbor(reading, out.payload_room())) c.finish(*n);
}, on_end, shutdown);
```

The server gives its last answers again to whoever asks twice, so a request is done once. Both also work with a `dtls_socket`
(below) in place of the UDP socket.

`<reloco/io/modbus.hpp>` works on any stream, with `modbus::tcp` or, for a serial line, `modbus::rtu`:

```cpp
const io::modbus_client<modbus::tcp> client;                                    // one for each stream
auto a = co_await io::modbus_request(r, client, stream, unit, modbus::read_holding_registers(100, 4));
if (a) use(modbus::registers_in(a->bytes(), 4));

io::modbus_server<transport, modbus::tcp, pump> server(r);                      // one for each connection
server.start(stream, my_pump, on_end, shutdown);
```

In C++17, `coap_exchange` and `modbus_call` do what the coroutines do, with a handler.

### Serial ports

`<reloco/io/serial_port.hpp>` makes a stream of a serial port, on Linux, macOS, the BSDs and Windows (with IOCP):

```cpp
auto port = io::serial_port::open("/dev/ttyUSB0", {19200, 8, serial_parity::even});     // or "COM3"
if (!port) co_return port.error();
io::serial_transport<reactor> line(std::move(*port));
const io::modbus_client<modbus::rtu> client;
auto a = co_await io::modbus_request(r, client, line, unit, modbus::read_holding_registers(100, 4));
```

- `set` changes speed and format later; `unsupported_operation` if the port cannot do that. On Linux, any speed will do
  that the hardware has.
- `set_dtr`, `set_rts`, `set_break` and `lines` are the control lines; `discard` drops what is in the queues.
- A port is open once: another `open` gives `busy`.

### CAN, ISO-TP and diagnostics

`<reloco/io/can.hpp>`, on Linux, has the frames of a CAN bus, and messages of up to 4095 bytes over them:

```cpp
auto bus = io::can_open("can0");
io::isotp_options_for<> options;
options.link.send_id = 0x7E0;
options.link.receive_id = 0x7E8;
auto answer = co_await io::isotp_ask(r, options, *bus, question, buffer);       // a span within buffer

io::isotp_server<reactor, 512> server(r, options_of_the_device);
server.start(*bus, [&](span<const std::byte> question, span<std::byte> out) noexcept -> std::size_t {
  auto a = my_device.answer(uds::answer_writer(out, question));                 // reloco/uds.hpp
  return a ? a->size() : 0;
}, on_end, shutdown);
```

With `io::uds_options` (`<reloco/io/uds.hpp>`), `isotp_ask` knows vehicle diagnostics: it waits on while the device says
"response pending", and does not wait after a request that wants no answer. In C++17, `isotp_exchange` and `uds_exchange`
do the same with a handler. Give each exchange that runs at the same time a socket of its own, and set filters.

### The time

```cpp
auto a = co_await io::sntp_ask(r, socket, server, random);                      // <reloco/io/sntp.hpp>
if (a) { sntp::clock clock(*a); log(clock.at(r.now())); }
```

`random` is any 64 bits that nobody can guess. In C++17, use `sntp_query`.

### The address that others see

Behind a router, a device does not know by which address and port the internet sees its socket. A STUN server tells it:

```cpp
auto me = co_await io::stun_ask(r, socket, server, random);                     // <reloco/io/stun.hpp>
```

Ask with the socket that others will talk to, and send something every 15 seconds or so, or the router forgets it. In
C++17, use `stun_query`; `net/stun.hpp` has the messages, also for a server.

### Trying again

`<reloco/io/retry.hpp>` starts an operation again until it succeeds, after growing pauses:

```cpp
reloco::retry_options options;
options.attempt_timeout = reloco::duration::from_secs(2);
options.deadline = reloco::duration::from_secs(20);                             // for all attempts together
auto stream = co_await io::retry(r, options, [&](const auto &stop) noexcept {
  return io::async_tcp_connect(r, address, stop);
}, shutdown, breaker);                                                          // optional: a circuit_breaker
```

Only errors that may go away count (`is_transient`, or `options.should_retry`). In C++17, `retry_operation` gives each
attempt a handle to say what came of it.

### HTTP servers

`<reloco/io/http_server.hpp>` serves HTTP/1.1 on `serve`:

```cpp
using connection = io::http_connection_of<reactor>;

io::http_router<connection> routes;
(void)routes.add("GET", "/users/:id", [](connection &c, const http::path_params &params) -> reloco::task<void> {
  const auto id = params.find("id");                          // still percent-encoded
  co_await co_await c.respond(200, headers, id->as_bytes());
});

io::http_server_options options;
options.max_body = 64 * 1024;
auto ended = co_await io::serve_http(r, listener, options, routes, shutdown);
```

- The handler may be any coroutine that takes a connection; `http_router` is one. It answers 404, 405 and HEAD by itself.
- `c.request()` is the head. `read_all` reads the body into a vector, `read_body` piece by piece.
- `respond` sends a whole response; `begin_response`, `write` and `finish` one that is made as it goes, in chunks if its
  length is not known. A handler that gives no response has the client told 500.
- Limits: the size of heads and bodies, how long a connection may be idle, and how long each step may take. What
  breaks them is answered with 431, 413 or 408, and closed.
- On `shutdown` the requests that have begun are finished, within `options.connections.grace`.
- `run_http_session` serves one connection on any stream. In C++17, `http_server_connection` has the steps with handlers.

### HTTP client

`<reloco/io/http_client.hpp>` fetches URLs:

```cpp
const io::tcp_dialer<reactor> dialer(r, pool);
const io::http_client client(r, dialer);                      // for many requests, also at once

io::http_request request;
request.url = "http://example.org/items?page=2";
auto got = co_await client.fetch(request, stop);              // result<http_response>: status(), headers(), body()
```

- Connections are kept and used again. The server may close one at any time, so a request that must not be sent twice
  (POST and PATCH, unless you say `repeatable`) gets a new one, and others are sent again if that happens.
- It follows up to 10 redirects. `Authorization` and `Cookie` do not go along to another server.
- `http_client_options` has the limits: 60 s for everything, 16 MiB for a body.
- In C++17, `http_fetch` does the same with a handler. For a body that is too large for memory, use
  `http_client_connection`: `send`, `receive`, `read_body`.

For `https`, see the next part. A dialer of your own can make any other kind of connection; the file comment says what it
needs.

### Server-sent events

`<reloco/io/sse.hpp>` reads and writes the events that a server sends in a response that does not end:

```cpp
co_await co_await c.begin_response(200, io::sse_headers.as_span());                    // the server
co_await co_await c.write(co_await reloco::write_sse_event(room.as_span(), event));

io::sse_reader events(r, connection, parser);                                          // the client
while (auto e = co_await co_await events.next()) use(e->type, e->data);
```

When the connection ends, wait for `parser.retry()` and connect again with `parser.last_id()` as `Last-Event-ID`. In C++17,
`start_next` takes a handler.

### TLS and HTTPS

`<reloco/io/tls.hpp>` has `tls_stream`, which encrypts any stream. The TLS library is your choice: include the header for
it and link the library yourself. reloco never looks for one.

| Header | Library |
|---|---|
| `io/tls_openssl.hpp` | OpenSSL 1.1.1 or later, LibreSSL; wolfSSL through its OpenSSL functions |
| `io/tls_mbedtls.hpp` | Mbed TLS 3.6 or later; TLS 1.2 only if it is built without PSA |
| `io/tls_botan.hpp` | Botan 3; needs C++20 and exceptions, and uses the global heap |
| `io/tls_schannel.hpp` | Windows itself (SChannel); link `secur32` and `crypt32` |
| your own | anything that can work on memory; the comment in `tls.hpp` lists the few functions a session needs |

```cpp
auto tls = io::openssl_tls::client();                         // trusts the system's certificates
const io::tcp_dialer<io::reactor> tcp(r, pool);
const io::tls_dialer dialer(tcp, *tls);                       // <reloco/io/https.hpp>: http and https
const io::http_client client(r, dialer);

auto server = io::openssl_tls::server(chain_pem, key_pem);
io::http_router<io::https_connection_of<io::reactor, io::openssl_tls>> routes;
auto ended = co_await io::serve_https(r, listener, *server, {}, routes, shutdown);
```

Through a proxy, put `io::proxy_dialer` (`<reloco/io/proxy.hpp>`) between the two:

```cpp
const io::proxy_dialer proxy(tcp, reloco::net::socks5_proxy{"localhost", 1080}); // or net::http_proxy
const io::tls_dialer dialer(proxy, *tls);
```

The dialers, `serve_http` and `serve_https` take an allocator as their last argument, for everything that their
connections need. Only the frames of coroutines come from the default allocator. A lookup of a name
(`dns_lookup`, `resolve`, `connect_host`) uses the allocator of the string that it is given.

- A client always checks the server's certificate and name; a wrong one is `security_violation`. `failure()` of the stream
  says what was wrong. Only TLS 1.2 and later are allowed.
- Mbed TLS does not know the system's certificates: give its `client` the ones to trust.
- On macOS and iOS, `io::keychain_client()` (`<reloco/io/tls_keychain.hpp>`) makes OpenSSL settings that trust what the
  system does.
- `schannel_tls::server` takes a `PCCERT_CONTEXT` from a Windows certificate store or PFX file, not PEM.
- The end of a stream is real: a connection cut without TLS's goodbye gives `connection_reset`, not the end.
- Settings: `trust`, `set_certificate` (also for clients), `require_client_certificate`, `set_protocols` (ALPN), and
  `native()` for the library's own functions. Set them before the first connection. The settings must outlive the streams.
- Each stream has two buffers of 17 KiB, or what `tls_stream_options` says.
- For other protocols, make a `tls_stream` yourself. The handshake comes with the first read or write, or on its own with
  `async_handshake`.

### DTLS

`<reloco/io/dtls.hpp>` has `dtls_socket`, which encrypts the datagrams of a UDP socket (DTLS 1.2), with a certificate or
with a key that both sides know. The library is again your choice: `io/dtls_openssl.hpp` for OpenSSL 1.1.1 or later, or
`io/dtls_mbedtls.hpp` for Mbed TLS 3.6 or later, with or without PSA.

```cpp
auto tls = io::mbedtls_dtls::client_with_key("device-7", key);                  // or client(ca_pem)
const io::dtls_socket<io::reactor, io::mbedtls_dtls> s(r, udp);
if (!s.open() || !s.connect(server, *tls->client_session())) return;            // or client_session("example.org")
auto m = co_await io::coap_request(r, s, server, request, buffer);              // or async_send_to, async_receive_from

auto known = io::mbedtls_dtls::server_with_keys();                              // or server(chain_pem, key_pem)
known->add_key("device-7", key);
hub.serve(*known);                                                              // a dtls_socket for many clients
io::coap_server<io::reactor, 4, 1152, decltype(hub)> answers(r);                // hub.identity(call.from()): "device-7"
```

- Nothing is read, answered or sent again unless some operation waits, so a server should always be receiving.
- A failed connection ends sends with `security_violation` for a certificate that is not to be trusted, `timed_out`, or
  `protocol_error`. For a wrong key it can be either of the last two, as some libraries only drop what they cannot read.
- A server sends no more than it gets until a client has shown that it receives what goes to its address.
- `dtls_options` sets how many peers there may be, the largest datagram, and the time limits.

### Tracing

`<reloco/io/tracer.hpp>` finds what holds a reactor up:

```cpp
io::stall_detector<256> stalls(reloco::duration::from_millis(20));
stalls.on_slow_handler([](const io::traced_handler &h) noexcept { log(h.object, h.took); });
r.set_tracer(stalls);                                         // before the reactor runs
```

`for_each_wait` lists the operations that have waited longer than you say, and `for_each_handler` the handlers that run
now, from a timer or another thread. A `reactor_tracer` of your own gets every event.

### Things to know

- A coroutine is resumed from a reactor callback, on whichever thread runs it, and runs on that thread until it
  next suspends. With `multi_threaded` it can continue on a different thread after every `co_await`, so the
  coroutine must be Send: nothing it holds across such a `co_await` may be tied to one thread (an `rc`, a lock
  guard, a reference to a `cell`). reloco-tidy's `reloco-send-sync` checks it (rule T4): the reactor's awaiters
  state on their handle parameter that they resume the coroutine on another thread, and the check looks at what is
  alive across each such `co_await`: parameters, locals in scope, temporaries. Awaiting a task whose coroutine does
  that moves the awaiting coroutine too.
- `spawn` on a `multi_threaded` reactor takes a task whose coroutine's parameters are Send, and a `done` that is
  Send. On a `single_threaded` reactor it takes only a task that finishes on the reactor's thread: one that awaits a
  multi-threaded reactor is reported (`static_executor` and `poll_task` ask the same).
- One wait, one winner. If readiness and cancellation arrive together, exactly one of them ends the wait. Even when
  an event fires on another thread while the wait is still being set up, the coroutine is resumed only once it has
  really suspended.
- Parameters of a coroutine are copied into its frame, but what they refer to is not. Pass the reactor, sources and
  signals by reference only if they outlive the task. A coroutine *lambda's* captures live in the lambda object, not
  the frame, so prefer plain functions for spawned coroutines.
- Destroying a suspended task cancels the wait it is in. With `multi_threaded`, end the task through its cancel
  signal instead, so nothing resumes it while it is being destroyed.

## User-space platforms

| Platform | Header | Triggers | Notes |
| --- | --- | --- | --- |
| `epoll_platform` | `epoll_platform.hpp` | level, edge, oneshot | Linux. One watch for `writable` and one for the rest per descriptor. Woken through an `eventfd`. |
| `kqueue_platform` | `kqueue_platform.hpp` | level, edge, oneshot | BSDs, macOS. One watch per descriptor and filter. Woken through `EVFILT_USER`, or a pipe on older systems. `priority` needs `EVFILT_EXCEPT`. |
| `poll_platform` | `poll_platform.hpp` | level, oneshot | Any Unix. A fixed table of `RELOCO_IO_POLL_CAPACITY` (64) watches; then `capacity_exceeded`. |
| `select_platform` | `select_platform.hpp` | level, oneshot | Descriptors below `FD_SETSIZE` only. Errors and hangups show up as readable or writable. |
| `uring_platform` | `uring_platform.hpp` | level, edge, oneshot | Linux 5.13 or later, no liburing. Watches descriptors and runs whole operations. Often forbidden in containers: `open` then fails. |
| `iocp_platform` | `iocp_platform.hpp` | oneshot | Windows. Runs whole operations only: a completion port has no readiness. Link `ws2_32`. |

`edge` on poll or select fails with `unsupported_operation`, because those calls only report levels. Each platform
is a template with a size (`basic_epoll_platform<MaxEvents>`, `basic_poll_platform<Capacity>`, ...). Its buffers
live inside the reactor, never on the stack. A failed system call is reported as a `reloco::error` translated from
`errno`.

### Whole operations: `io_uring` and IOCP

On these two platforms a watch's source can be a request that the kernel carries out: `uring_request` (`read`,
`write`, `recv`, `send`, `send_zero_copy`, `accept`, `sync_all`, `sync_data`) or `iocp_request` (`read`, `write`,
`recv`, `send`, `receive_from`, `send_to`, `transmit`, `accept`, `connect`, `watch_directory`). `<reloco/io/op.hpp>` runs them:

```cpp
using request = reactor::platform_type::request_type;

io::io_op<reactor> op(r);                                                    // C++17
op.start(request::read(file, buf, 4096), [](reloco::result<std::size_t> n) noexcept { /* ... */ });

auto n = co_await io::submit(r, request::read(file, buf, 4096), stop);       // C++20
```

This is how to read regular files without blocking the loop, which readiness cannot do.

- The kernel owns the buffer until the request ends. Cancelling or destroying the `io_op` or the coroutine takes it
  back first, so the buffer only has to outlive them. That can block: a disk read already started finishes first.
- A request that had finished before it was cancelled reports its real outcome, so data is not lost.
- On `uring_platform` everything written for descriptors works too: `wait_ready`, `fd_ops.hpp`, `async_fd.hpp`. A
  descriptor that cannot be watched is reported to the callback as `error`, not by `arm`.
- On `iocp_platform`, `fd_ops.hpp` and `async_fd.hpp` work on sockets, and `wait_ready` does not compile. Open handles for overlapped I/O, and use each with one reactor only.
- With `multi_threaded`, starting and cancelling wake the waiting thread first, as on poll. One single-threaded
  reactor per thread scales better.

### `io_uring` streams and registered memory

These need `uring_platform` and a newer kernel, and save system calls and memory when there are many connections.

```cpp
io::uring_buffer_pool pool;
(void)pool.open(r, 256, 4096);                       // buffers the kernel picks from, for all receivers

io::uring_acceptor<reactor> clients(r, listen_fd);   // one request, any number of connections
clients.async_next([](reloco::result<reloco::owned_c_fd> c) noexcept { /* ... */ });

io::uring_receiver<reactor> in(r, fd, pool);         // one request, any amount of data
auto got = co_await io::next(in, stop);              // result<uring_buffer>; empty at the end
```

| | Header | Linux |
|---|---|---|
| `uring_acceptor`, `uring_receiver`, `uring_buffer_pool` | `uring_stream.hpp` | 5.19 to accept, 6.0 to receive |
| `uring_file_table`, `uring_file`: requests that skip the descriptor lookup | `uring_files.hpp` | 5.19 |
| `request::send_zero_copy` | `uring_platform.hpp` | 6.0 |

- An acceptor or receiver keeps going between the waits: what arrives is kept and handed out in order. While it
  runs, `run()` does not return; `stop()` ends it, and the next wait starts it again.
- A receiver holds no buffer while nothing arrives, so the pool can be much smaller than one buffer per connection.
  `uring_buffer` gives its buffer back when it dies. While all of them are held, a wait ends with `capacity_exceeded` and the
  data stays in the socket.
- An acceptor with `Backlog` (64) connections waiting stops accepting; the rest wait in the listener's backlog.
- `send_zero_copy` finishes once the network no longer needs the buffer: for TCP, when the peer has acknowledged the
  data. Cancelling it, or destroying its owner, waits for that too.
- A pool, a table and everything using them must be gone before the reactor is closed.

### Choosing the platform

`reloco::io::reactor` is `basic_reactor<default_platform>`, where `default_platform` is chosen in this order:

1. `RELOCO_IO_PLATFORM` defined as a type name: that type. `RELOCO_IO_PLATFORM_HEADER`, if defined, names the
   header that declares it, which `platform.hpp` then includes, so compile definitions alone can choose it:
   `-DRELOCO_IO_PLATFORM=::reloco::io::manual_platform -DRELOCO_IO_PLATFORM_HEADER='<reloco/io/manual_platform.hpp>'`
   runs code written for `reloco::io::reactor` on simulated time in tests.
2. `RELOCO_IO_BACKEND_EPOLL`, `RELOCO_IO_BACKEND_KQUEUE`, `RELOCO_IO_BACKEND_POLL`, `RELOCO_IO_BACKEND_SELECT`,
   `RELOCO_IO_BACKEND_URING` or `RELOCO_IO_BACKEND_IOCP`: that platform. Defining more than one is an error.
3. Otherwise epoll on Linux, kqueue on the BSDs and macOS, poll on other Unix systems, and IOCP on Windows.

Kernel builds (`RELOCO_KERNEL`) have no default. When nothing is chosen, `RELOCO_IO_HAS_DEFAULT_PLATFORM` is 0 and
neither name exists.

## Writing a platform

A platform is a class with static functions. The reactor calls nothing else.

```cpp
struct my_platform {
  using source_type = ...;   // what a watch watches
  struct backend_type {...}; // per-reactor state, stored inside the reactor
  struct watch_data {...};   // per-watch state, stored inside every watch

  static result<void> open(backend_type &) noexcept;
  static void close(backend_type &) noexcept;
  static reloco::instant now(backend_type &) noexcept;

  template <typename Watch> static result<void> attach(backend_type &, Watch &, source_type, interest, trigger) noexcept;
  template <typename Watch> static result<void> modify(backend_type &, Watch &, interest, trigger) noexcept;
  template <typename Watch> static void detach(backend_type &, Watch &) noexcept;
  template <typename Watch> static void repoll(backend_type &, Watch &) noexcept;

  static result<void> wait(backend_type &, const optional<reloco::instant> &deadline) noexcept;
  static void interrupt(backend_type &) noexcept;

  // Only for basic_reactor<my_platform, multi_threaded>:
  struct sync {
    class mutex;      // lock(), unlock()
    class condition;  // wait(mutex &, const optional<reloco::instant> &deadline), notify_one(), notify_all()
    using thread_id = ...;  // == and !=
    static thread_id current_thread() noexcept;
  };
  static constexpr bool delivers_in_wait = ...;   // default true
  static constexpr bool concurrent_control = ...; // default false
};
```

The rules:

- **Reporting readiness.** Call `w.notify(events)` from wherever the source becomes ready. It is lock-free and
  wakes the reactor, so it is safe in an interrupt handler or with a spinlock held. From inside `wait`, which runs
  on the reactor's own context, call `w.deliver(events)`, which does the same without the wakeup. Both are members
  of the non-template base `watch_base`, so a C callback can reach them. `w.platform_data()` is your `watch_data`.
- **attach / modify.** A source that is already ready must be reported, either at once or by the next `wait`.
  `modify` also re-enables a oneshot watch.
- **detach** is synchronous. Once it returns, nothing reports the watch any more. A wake callback still running on
  another CPU has finished, and readiness a `wait` collected has all been delivered.
- **repoll** runs after a level-triggered callback returns, while the watch is still armed. Report the source
  again if it is still ready. Kernel wait objects usually wake only on changes, and this hook is what makes `level`
  mean level. A platform whose kernel already re-reports levels (epoll, kqueue, poll) leaves it empty.
- **wait** sleeps until `interrupt`, readiness or the deadline. No deadline means no limit. A deadline that is not
  after `now()` means do not sleep at all, just collect what is ready. Returning early is always allowed; the
  reactor looks again.
- **interrupt** makes a sleeping `wait` return, or the next `wait` return at once. It must be safe in every context
  where `notify` and `post` are.
- **sync** is needed only by `multi_threaded`. `mutex` is the reactor's lock: it is held only briefly, never
  around a callback or a `wait`, and never taken from interrupt context. `condition` waits release the mutex,
  may wake early, and take an absolute deadline on the platform's clock. `current_thread()` identifies the caller,
  so a destructor called from inside its own callback is recognized. The user-space platforms use `posix_sync`
  (pthreads).
- **delivers_in_wait** says `wait` calls `deliver`. Then `cancel` lets a wait in progress finish before it
  returns, because that wait may hold readiness for the watch being cancelled. A kernel port whose sources call
  `notify` sets it to `false`.
- **concurrent_control** says `attach`, `modify` and `detach` may run while another thread is in `wait`, as
  epoll, kqueue and a kernel source with its own lock allow. When it is `false` (poll, select), the reactor gets
  every thread out of `wait` before changing a watch.

`io/manual_platform.hpp` is a complete small platform with simulated time, written the way a kernel platform would
be. It is meant for tests of code built on the reactor. Its `manual_source` plays the part of a kernel wait queue.
