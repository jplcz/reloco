// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule D1: only values that are safe to move to another thread (Send) cross a thread boundary, and an object
// reached from several threads at once must be safe to share (Sync): every change to it is atomic or under a lock.
//
// Rust:      the Send and Sync traits, inferred from the fields.
// Prevents:  data races (a torn or stale read of a size or a pointer becomes an out-of-bounds or freed access).
// Derived:   from the fields: atomics, locks and types whose members are Sync are Sync; a plain mutable object
//            shared by reference is not. RELOCO_SEND / RELOCO_SYNC on a class state a claim the fields must support
//            or unsafe code must justify. An allocator_ref is Send and Sync, so it is built only from a Sync
//            allocator context: an unsynchronized one (an arena, a null_mutex lock) gives one only unsafely.

#include "rules.hpp"

#include <reloco/arena_allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/cell.hpp>
#include <reloco/io/coroutine.hpp>
#include <reloco/io/epoll_platform.hpp>
#include <reloco/io/fd_ops.hpp>
#include <reloco/malloc_allocator.hpp>
#include <reloco/scope.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/thread.hpp>
#include <reloco/value_ref.hpp>
#include <reloco/vector.hpp>

#include <atomic>
#include <mutex>
#include <utility>

using rules::sink;

// case: bad shared_plain_counter run tsan
// The thread borrows the counter exclusively until the scope ends: the body's own changes conflict with it.
void bad_shared_plain_counter() {
  long counter = 0;
  auto r = reloco::scope([&counter](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&counter]() noexcept {
      for (int i = 0; i < 1000; ++i)
        ++counter;
    });
    for (int i = 0; i < 1000; ++i)
      ++counter; // expect: reloco-borrow
  });
  sink(r.has_value() ? counter : -1);
}

// case: good shared_atomic_counter run tsan
// Threads that borrow from the caller run in a scope, which joins them before it returns (Rust's thread::scope).
void good_shared_atomic_counter() {
  std::atomic<long> counter{0};
  auto r = reloco::scope([&counter](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&counter]() noexcept {
      for (int i = 0; i < 1000; ++i)
        counter.fetch_add(1, std::memory_order_relaxed);
    });
    for (int i = 0; i < 1000; ++i)
      counter.fetch_add(1, std::memory_order_relaxed);
  });
  sink(r.has_value() ? counter.load() : -1);
}

// case: bad borrow_into_unscoped_thread
// spawn requires F: 'static. Joining the handle by hand proves nothing: a handle can be leaked, and the thread then
// outlives the frame it borrows from.
void bad_borrow_into_unscoped_thread() {
  std::atomic<long> counter{0};
  auto h = reloco::spawn([&counter]() noexcept { // expect: reloco-borrow
    for (int i = 0; i < 1000; ++i)
      counter.fetch_add(1, std::memory_order_relaxed);
  });
  std::move(*h).join();
  sink(counter.load());
}

// case: good moved_into_thread run tsan
void good_moved_into_thread() {
  long total = 5;
  auto h = reloco::spawn([total]() noexcept { return total * 2; }); // a copy: nothing is shared
  sink(std::move(*h).join());
}

// case: good locked_allocator_shared_by_threads run tsan
// A context behind a real lock is Sync: its handle goes to any thread, and so do the containers built from it.
void good_locked_allocator_shared_by_threads() {
  reloco::malloc_allocator<std::mutex> heap{reloco::default_allocator(), 64 * 1024};
  const reloco::allocator_ref a = heap.ref();
  auto r = reloco::scope([a](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([a]() noexcept {
      reloco::vector<int> v(a);
      for (int i = 0; i < 64; ++i)
        (void)v.try_push_back(i);
    });
    reloco::vector<int> w(a);
    for (int i = 0; i < 64; ++i)
      (void)w.try_push_back(i);
  });
  sink(r.has_value() ? 1 : 0);
}

// case: bad unsynchronized_context_behind_a_safe_handle
// An arena's bump pointer has no lock: a safe handle to it would let containers on two threads race on it.
void bad_unsynchronized_context_behind_a_safe_handle() {
  reloco::arena_allocator_context ctx(1024);
  reloco::allocator_ref a(reloco::arena_allocator_tag{}, ctx); // expect: reloco-send-sync
  reloco::vector<int> v(a);
  (void)v.try_push_back(1);
  sink(v.size());
}

// A multi-threaded reactor runs its callbacks on whichever thread drives it, so a callback must be Send (Rust:
// a multi-threaded runtime spawns only `F: Send`); a single-threaded one keeps them on its own thread.
using mt_reactor = reloco::io::basic_reactor<reloco::io::epoll_platform, reloco::io::multi_threaded>;
using st_reactor = reloco::io::basic_reactor<reloco::io::epoll_platform, reloco::io::single_threaded>;

// case: bad unsynchronized_capture_in_multi_threaded_callback
// The callback shares a cell with the code that set it up: a cell is not Sync.
void bad_unsynchronized_capture_in_multi_threaded_callback(const mt_reactor &r) {
  reloco::cell<long> hits(0);
  mt_reactor::completion c(r);
  c.on_run([&hits]() noexcept { hits.set(hits.get() + 1); }); // expect: reloco-send-sync
  (void)c.post();
  sink(hits.get());
}

// case: good unsynchronized_capture_in_single_threaded_callback
void good_unsynchronized_capture_in_single_threaded_callback(const st_reactor &r) {
  reloco::cell<long> hits(0);
  st_reactor::completion c(r);
  c.on_run([&hits]() noexcept { hits.set(hits.get() + 1); });
  (void)c.post();
  sink(hits.get());
}

// case: good atomic_capture_in_multi_threaded_callback
void good_atomic_capture_in_multi_threaded_callback(const mt_reactor &r) {
  std::atomic<long> hits{0};
  mt_reactor::completion c(r);
  c.on_run([&hits]() noexcept { hits.fetch_add(1); });
  (void)c.post();
  sink(hits.load());
}

// case: bad unsynchronized_capture_in_multi_threaded_operation_handler
// The async_* functions carry the same bound, checked where they are called.
void bad_unsynchronized_capture_in_multi_threaded_operation_handler(const mt_reactor &r, int fd) {
  reloco::cell<long> got(0);
  reloco::array<std::byte, 16> buf{}; // before the operation, which keeps it until it ends
  reloco::io::read_some_operation<mt_reactor> op(r);
  reloco::io::async_read_some(op, fd, reloco::span<std::byte>(buf),
                              [&got](reloco::result<std::size_t> n) noexcept { // expect: reloco-send-sync
                                got.set(n.has_value() ? static_cast<long>(*n) : -1);
                              });
  sink(got.get());
}

// A coroutine awaiting a multi-threaded reactor resumes on whichever thread drives it (rule T4): what it holds
// across that co_await must be Send, as Rust requires of a future a multi-threaded runtime polls.
namespace d1 {
inline reloco::task<void> hops(const mt_reactor &re) {
  (void)co_await reloco::io::sleep_for(re, reloco::duration::from_millis(1));
}
inline reloco::task<void> naps(const st_reactor &re) {
  (void)co_await reloco::io::sleep_for(re, reloco::duration::from_millis(1));
}
inline reloco::task<void> counts(const reloco::cell<long> &c) {
  sink(c.get());
  co_return;
}
inline reloco::task<void> counts_to(long n) {
  sink(n);
  co_return;
}
} // namespace d1

// case: bad thread_bound_reference_across_multi_threaded_sleep
reloco::task<void> bad_thread_bound_reference_across_multi_threaded_sleep(const mt_reactor &re) {
  reloco::cell<long> hits(0);
  const reloco::cell<long> &view = hits;
  (void)co_await reloco::io::sleep_for(re, reloco::duration::from_millis(1)); // expect: reloco-send-sync
  sink(view.get());
}

// case: good thread_bound_reference_across_single_threaded_sleep
reloco::task<void> good_thread_bound_reference_across_single_threaded_sleep(const st_reactor &re) {
  reloco::cell<long> hits(0);
  const reloco::cell<long> &view = hits;
  (void)co_await reloco::io::sleep_for(re, reloco::duration::from_millis(1));
  sink(view.get());
}

// case: good owned_values_across_multi_threaded_sleep
reloco::task<void> good_owned_values_across_multi_threaded_sleep(const mt_reactor &re) {
  reloco::cell<long> hits(0);
  (void)co_await reloco::io::sleep_for(re, reloco::duration::from_millis(1));
  sink(hits.get());
}

// case: bad child_on_multi_threaded_reactor_moves_the_parent
reloco::task<void> bad_child_on_multi_threaded_reactor_moves_the_parent(const mt_reactor &re) {
  reloco::cell<long> hits(0);
  const reloco::cell<long> &view = hits;
  co_await d1::hops(re); // expect: reloco-send-sync
  sink(view.get());
}

// case: bad when_all_over_a_child_that_moves
reloco::task<void> bad_when_all_over_a_child_that_moves(const mt_reactor &re) {
  reloco::cell<long> hits(0);
  const reloco::cell<long> &view = hits;
  (void)co_await reloco::io::when_all(d1::hops(re)); // expect: reloco-send-sync
  sink(view.get());
}

// case: bad migrating_task_on_single_threaded_reactor
// A single-threaded reactor keeps its tasks on its thread, so the task must finish there.
void bad_migrating_task_on_single_threaded_reactor(const st_reactor &st, const mt_reactor &mt) {
  (void)reloco::io::spawn(st, d1::hops(mt)); // expect: reloco-send-sync
}

// case: good staying_task_on_single_threaded_reactor
void good_staying_task_on_single_threaded_reactor(const st_reactor &st) { (void)reloco::io::spawn(st, d1::naps(st)); }

// case: bad thread_bound_parameter_spawned_on_multi_threaded_reactor
void bad_thread_bound_parameter_spawned_on_multi_threaded_reactor(const mt_reactor &mt) {
  reloco::cell<long> hits(0);
  (void)reloco::io::spawn(mt, d1::counts(hits)); // expect: reloco-send-sync
}

// case: good send_parameter_spawned_on_multi_threaded_reactor
void good_send_parameter_spawned_on_multi_threaded_reactor(const mt_reactor &mt) {
  (void)reloco::io::spawn(mt, d1::counts_to(3));
}

// case: good views_shared_with_a_scoped_thread run tsan
// A string_view is &str and a span of Sync elements is &[T]: both are Send and Sync, as is a static string
// (RELOCO_STATIC_STR, &'static str) held in a record.
namespace d1 {
struct tagged_text {
  const char *RELOCO_STATIC_STR tag = "d1";
  reloco::string_view text;
};
} // namespace d1
void good_views_shared_with_a_scoped_thread() {
  const reloco::array<int, 3> values{{1, 2, 3}};
  const reloco::span<const int> all(values);
  const d1::tagged_text record{"d1", "shared text"};
  long seen = 0;
  auto r = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&all, &record]() noexcept { sink(all[0] + static_cast<int>(record.text.size())); });
    seen = all[2] + static_cast<long>(record.text.size());
  });
  sink(r.has_value() ? seen : -1);
}

// case: bad span_of_cells_shared_with_a_scoped_thread
// A cell is not Sync, so neither is a span over cells: the thread could change them while the caller reads.
void bad_span_of_cells_shared_with_a_scoped_thread() {
  const reloco::array<reloco::cell<int>, 2> counters{{reloco::cell<int>(0), reloco::cell<int>(0)}};
  const reloco::span<const reloco::cell<int>> all(counters);
  auto r = reloco::scope([&](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&all]() noexcept { all[0].set(1); }); // expect: reloco-send-sync
    sink(all[0].get());
  });
  sink(r.has_value() ? 1 : 0);
}

// case: good value_ref_to_sync_shared_across_threads run tsan
// value_ref<const T> is Rust's &T: Send when T is Sync, so an object that keeps one is Sync too.
struct shared_hits {
  explicit shared_hits(const std::atomic<int> &hits RELOCO_LIFETIMEBOUND) noexcept : hits_(hits) {}
  void hit() const noexcept { hits_->load(std::memory_order_relaxed); }

private:
  reloco::value_ref<const std::atomic<int>> hits_;
};

void good_value_ref_to_sync_shared_across_threads() {
  const std::atomic<int> hits{0};
  const shared_hits shared(hits);
  auto r = reloco::scope([&shared](reloco::thread_scope &s) noexcept {
    auto h = s.spawn([&shared]() noexcept { shared.hit(); });
    shared.hit();
  });
  sink(r.has_value());
}

// case: bad value_ref_to_cell_moved_to_thread
// A cell is not Sync: a shared reference to it stays on its thread.
void bad_value_ref_to_cell_moved_to_thread() {
  const reloco::cell<int> count{0};
  auto r = reloco::scope([&count](reloco::thread_scope &s) noexcept {
    const reloco::value_ref<const reloco::cell<int>> ref(count);
    auto h = s.spawn([ref]() noexcept { ref->set(1); }); // expect: reloco-send-sync
  });
  sink(r.has_value());
}
