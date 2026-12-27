// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/**
 * @file intrusive_iteration_demo.cpp
 * @brief Demo: `extract_if_iterator`/`isolated_node_tx`
 * (`intrusive_iteration.hpp`) driving an RTOS-scheduler-style pipeline
 * over a `boost::intrusive::list`, plus `RELOCO_DEFER` (`scope_guard.hpp`).
 *
 * Simulates one scheduler "tick" over a queue of statically allocated
 * `Task` nodes: `reloco::extract_if()` walks the active queue once,
 * atomically detaching every task that finished or is now blocked into an
 * `isolated_node_tx` (safely unlinked from all graphs), and the
 * `.for_each()` pipeline then routes each isolated task to either the
 * blocked queue (`relink_to`) or back to a simulated memory pool
 * (`release_to`) -- never leaving a node reachable from two containers at
 * once, and asserting immediately if a caller forgets to route one.
 */

#include "print.hpp"

#include <boost/intrusive/list.hpp>
#include <iterator>
#include <reloco/boost_intrusive_adapter.hpp>
#include <reloco/scope_guard.hpp>

using namespace boost::intrusive;

// ========================================================================
// The Intrusive Node Structure
// ========================================================================
struct Task : public list_base_hook<link_mode<auto_unlink>> {
  int id;
  int ticks_remaining;
  bool is_blocked;

  Task(int i, int ticks, bool blocked = false) : id(i), ticks_remaining(ticks), is_blocked(blocked) {}

  // Executes some work. Returns true if the task finishes.
  bool tick() {
    if (ticks_remaining > 0)
      --ticks_remaining;
    return ticks_remaining == 0;
  }
};

// Define an O(1) size-untracked list, perfect for RTOS queues
using TaskList = list<Task, constant_time_size<false>>;

// ========================================================================
// The Demo Execution
// ========================================================================
int main() {
  // Our RTOS Queues
  TaskList active_queue;
  TaskList blocked_queue;

  // Statically allocated tasks (simulating an RTOS memory pool)
  Task t1(101, 1);       // Will finish on tick 1
  Task t2(102, 5);       // Will survive tick 1
  Task t3(103, 2, true); // Starts blocked

  active_queue.push_back(t1);
  active_queue.push_back(t2);
  active_queue.push_back(t3);

  demo::say("--- Scheduler Tick Start ---");

  // Reusable routing helpers: `boost_intrusive_adapter.hpp`'s stock
  // Inserter/Disposer factories, since this demo's own routing needs
  // nothing beyond "push_back onto the destination" / "reclaim the node".
  auto list_inserter = reloco::boost_intrusive::push_back_inserter();

  auto memory_pool_disposer = [](Task *t) {
    // In a real system, this returns the memory to the slab allocator.
    RELOCO_UNSAFE("t is the task just unlinked, which outlives the queues") {
      demo::say("[SYSTEM] Task ", t->id, " memory reclaimed.");
    }
  };

  RELOCO_DEFER([&]() { demo::say("This would put blocked tasks back"); });

  // ========================================================================
  // 3. The Functional Pipeline
  // ========================================================================
  reloco::extract_if(active_queue, [](Task &t) {
    // Evaluate state
    if (t.is_blocked)
      return true;                 // Extract immediately
    return t.tick();               // Or extract if it finishes this tick
  }).for_each([&](auto tx) { // 'tx' is isolated_node_tx<TaskList, Task>

    // 1. Safe Mutation Phase (Node is isolated from all graphs)
    Task &t = tx.get_mut();

    // 2. Routing Phase
    if (t.is_blocked) {
      demo::say("[ROUTER] Task ", t.id, " is blocked. Moving to Blocked Queue.");
      std::move(tx).relink_to(blocked_queue, list_inserter);
    } else {
      demo::say("[ROUTER] Task ", t.id, " finished execution.");
      std::move(tx).release_to(memory_pool_disposer);
    }

    // If you tried to call std::move(tx).relink_to(active_queue, ...) here,
    // the assert(&container != m_container) would instantly abort the program!
  });

  demo::say();
  demo::say("--- Scheduler Tick Complete ---");

  // Verify Topological State
  demo::say("Active Queue size:  ", std::distance(active_queue.begin(), active_queue.end()));
  demo::say("Blocked Queue size: ", std::distance(blocked_queue.begin(), blocked_queue.end()));

  // The remaining task (t2) is still safely in the active queue!
  if (!active_queue.empty()) {
    demo::say("Task remaining in active queue: ", active_queue.front().id);
  }

  return 0;
}