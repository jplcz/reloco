# Model checking

A test with threads runs them in whatever order the machine happens to choose. A missing `acquire` can pass a million
runs on x86 and fail once a month on Arm. `model.hpp` runs a small test in **every** order instead, and lets each load
return **every** value that the memory model of C++20 allows. It is what `loom` is for Rust.

```cpp
#include <reloco/model.hpp>
#include <reloco/mpmc_queue.hpp>

namespace model = reloco::model;

TEST(Queue, GivesEachItemOnce) {
  const model::report r = model::explore([] {
    reloco::inline_mpmc_queue<model::tracked<int>, 2> q; // new for each execution
    model::run_threads([&] { (void)q.try_push(1); },
                       [&] {
                         if (const auto v = q.try_pop()) {
                           RELOCO_ASSERT(v->get() == 1, "torn");
                         }
                       });
  });
  EXPECT_TRUE(r) << r.text();
}
```

Define `RELOCO_MODEL_CHECK` for the whole program, so give such tests an executable of their own, and build it as C++20:

```cmake
add_executable(model_tests test_model.cpp)
target_compile_definitions(model_tests PRIVATE RELOCO_MODEL_CHECK)
```

## What it finds

| `model::failure` | |
|---|---|
| `assertion` | A `RELOCO_ASSERT` that failed, in the test or in the library |
| `data_race` | Two threads used a `tracked` value with no order between them; an atomic was used by a thread that cannot know yet that it was constructed, or freed while another thread could still be using it |
| `use_after_free` | A use of memory that went back to its `allocator_ref`, or of a `tracked` value after its end |
| `deadlock` | All threads wait. A lost wake-up looks like this too |
| `livelock` | An execution of more than `options::max_steps` steps |

`report::text()` then has every step of the execution that failed. Here `once.hpp` was changed to publish its result with
`relaxed`:

```
thread 2 makes a read of d2, with no order after a use by another thread (execution 1)
0: starts
0: writes d2
    1: starts
    1: load a1 = 0 acquire
    1: exchange a1 = 1 acq_rel
    1: writes d2
    1: store a1 = 2 relaxed
    1: wakes
    1: reads d2
    1: ends
        2: starts
        2: load a1 = 2 acquire
```

## Checking your own code

Use `sync_atomic<T>` and `sync_fence` (`sync_atomic.hpp`) where you would use `std::atomic<T>` and
`std::atomic_thread_fence`. They are the same types, except in a program with `RELOCO_MODEL_CHECK`. reloco's lock-free
containers, reference counts, locks, futexes, events and pauses already are visible to the checker.

It does not see `std::atomic`, `std::mutex`, plain variables, or threads that `run_threads` did not start. Put data that
threads hand to each other into `model::tracked<T>`.

A loop that waits has to pause (`hint::spin_loop`, `this_thread::yield`, `model::yield`, or a futex); without that, the
checker takes it for an endless one.

## Limits

- The number of executions grows quickly. Two or three threads with a few operations each are enough for most bugs.
- By default an execution may interrupt a thread at most twice where it could have gone on. `options::preemptions`
  raises that. `report::complete()` says whether everything within that limit was tried.
- The stores to one atomic are ordered as they were run. What needs another order is not found.
- The body must do the same each time: no random numbers, and no state from the execution before.
