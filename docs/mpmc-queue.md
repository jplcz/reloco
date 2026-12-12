# Lock-free MPMC queue

`include/reloco/mpmc_queue.hpp` provides a bounded, lock-free FIFO that
any number of threads may push to and pop from at once. It never takes a
lock and never allocates after setup. It is Dmitry Vyukov's bounded MPMC
queue.

| Type | Storage |
|---|---|
| `inline_mpmc_queue<T, Capacity>` | Embedded; `constexpr` constructor, so a namespace-scope queue is constant-initialized |
| `outline_mpmc_queue<T>` | Caller-provided `span<mpmc_queue_cell<T>>`, capacity rounded down to a power of two |
| `heap_mpmc_queue<T>` | `allocator_ref`; `try_initialize(capacity)` rounds up to a power of two |

```cpp
reloco::inline_mpmc_queue<work_item, 256> work; // shared by all CPUs

// Any thread or interrupt handler:
if (!work.try_push(work_item{...}))
  count_dropped(); // full: backpressure

// Any worker:
while (auto item = work.try_pop())
  run(*item);
```

## API

- `try_push(T)` / `try_emplace(args...)`: `error::capacity_exceeded` when
  the queue is full.
- `try_pop()` returns `result<T>`: `error::container_empty` when the queue
  is empty.
- `capacity()`, `size_approx()`, `empty_approx()`. The sizes are a recent
  snapshot, exact only while no other thread uses the queue.
- An uninitialized `heap_mpmc_queue`, or an `outline_mpmc_queue` given fewer
  than 2 cells, has capacity 0, and every operation fails with
  `error::invalid_argument`.

Elements need only a `noexcept` move constructor and destructor. They don't
have to be trivially copyable, unlike `spsc_ring_buffer`. Destroying a queue
destroys the elements still in it. Queues are neither copyable nor movable.

## How it works

Each cell holds a sequence number that says whose turn it is:

1. A producer reads the enqueue position `pos`. If cell `pos % capacity`
   has sequence `pos`, the cell is free; the producer claims `pos` with a
   compare-and-swap, constructs the element, then stores sequence
   `pos + 1` (release).
2. A consumer reads the dequeue position `pos`. If the cell has sequence
   `pos + 1`, the cell is filled; the consumer claims it, moves the
   element out, then stores sequence `pos + capacity`, freeing the cell
   for the producer one lap later.

The cell stores the sequence *minus its index*, so all-zero memory is an
empty queue. That's why an `inline_mpmc_queue` at namespace scope works
before any constructor runs. The enqueue position, the dequeue position
and the cell pointer each sit on their own cache line (`cache_line.hpp`,
`RELOCO_CACHE_LINE_SIZE`).

## Never waiting

Neither side ever waits for another thread to finish:

- A producer whose cell still holds an element that a consumer has claimed
  but not yet moved out gets `capacity_exceeded`.
- A consumer whose cell has been claimed but not yet published gets
  `container_empty`.

So an interrupt handler that touches the queue while the thread it
interrupted on the same CPU was midway through `try_push` or `try_pop` gets
an error instead of spinning forever. A thread preempted mid-operation only
holds up the elements behind its own cell. The price is that "full" and
"empty" can also mean "a neighbour is mid-operation". Treat the error as
backpressure, or retry later.

Each operation is lock-free, not wait-free: a compare-and-swap can lose to
another thread and retry, but some thread always makes progress.
