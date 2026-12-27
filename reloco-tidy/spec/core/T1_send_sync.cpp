// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule T1: what moves to another thread is Send, and what threads share by reference is Sync. A thread boundary is
// a parameter declared RELOCO_REQUIRE_SEND (or RELOCO_REQUIRE_SYNC for a shared referent), and the arguments of
// std::thread's and std::jthread's constructors and of std::async.
//
// Rust:      the Send and Sync auto traits, derived from the fields; `unsafe impl Send` where the fields cannot
//            show it.
// Prevents:  data races: a raw pointer or a non-atomic count reached from two threads, a `mutable` cache changed
//            through shared access, a lock released on another thread.
// Derived:   scalars are both; a raw pointer is neither unless its class owns the pointee (then it is the pointee,
//            and neither when the pointee is polymorphic); `const T &` is Send when T is Sync, `T &` when T is Send;
//            a class is what its members and bases are, and a `mutable` member is Sync only when its type
//            synchronizes itself (atomics, mutexes); a closure is what its captures are, a by-reference capture
//            being mutable when the body writes it.
// Declared:  a specialization of reloco::is_send / reloco::is_sync, or RELOCO_SEND / RELOCO_SYNC on a class, is an
//            unsafe impl (rule C16) and replaces the derivation; RELOCO_NOT_SEND is a negative impl.

#include "rules.hpp"
#include "toy.hpp"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>

using rules::sink;

namespace t1 {
// A cache that changes through const access, without synchronization (Rust's Cell).
struct memo {
  long get() const {
    ++hits;
    return value;
  }
  long value = 1;
  RULES_UNSAFE("a counter only get() changes; memo is not Sync, so one thread at a time") mutable long hits = 0;
};

// The same cache, synchronized: its mutable members synchronize themselves.
struct counted {
  long get() const {
    hits.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> g(m);
    return value;
  }
  long value = 1;
  mutable std::atomic<long> hits{0};
  mutable std::mutex m;
};

// A raw pointer it does not own, declared Send: an unsafe impl with its reason.
struct [[clang::annotate("reloco_send")]] RULES_UNSAFE("it points at a static constant, which no thread writes")
    table_ref {
  RULES_UNSAFE("set only to a static constant") const long *row = nullptr;
};
inline const long rows[1] = {7}; // NOLINT

// An engine whose threading policy decides whether it may be shared, and a job that holds one. The declared impl
// covers only a job whose engine is multi-threaded.
struct single_policy {};
struct multi_policy {};
template <typename T, typename Policy> struct engine {
  void bump() const { ++state; }
  RULES_UNSAFE("in the multi-threaded policy the engine is shared only through its job's declared impl")
  mutable long state = 0;
};
template <typename E> struct job {
  void run() const { e.bump(); }
  E e;
};

// A handle whose non-const member changes what it points to, not itself: Rust's `&mut self` all the same.
struct pusher {
  void push() {
    RULES_UNSAFE("slot points at a live counter the test owns") { ++*slot; }
  }
  RULES_UNSAFE("set to a counter that outlives the handle") long *slot = nullptr;
};

// An event loop whose threading policy decides where its callbacks run: on any thread that drives a multi-threaded
// loop, so only there must they be Send (Rust: `impl<F: Send> ... for Loop<Multi>`). async_wait is a front end
// that passes the callback on.
template <typename Policy> struct event_loop {
  static constexpr bool multi = std::is_same_v<Policy, multi_policy>;
  template <typename F> void on_event(F &&f [[clang::annotate("reloco_require_send", multi)]]) { std::forward<F>(f)(); }
};
// A domain whose writer lock its traits name (`typename Traits::lock_type`): Sync when that lock is, as Rust's
// `unsafe impl<T: Tr> Sync for Domain<T> where T::Lock: Sync` states it of the associated type.
struct unsync_cell {
  int v = 0;
};
struct real_lock {};
struct no_lock {};
struct locked_traits {
  using lock_type = real_lock;
};
struct unlocked_traits {
  using lock_type = no_lock;
};
template <typename Traits> struct domain {
  unsync_cell state{};
  typename Traits::lock_type lock{};
  void read() const { sink(state.v); }
};

// A reference that may be missing: specialized on the reference, as `Option<&T>` is Send when `T` is Sync.
template <typename T> struct maybe;
template <typename T> class [[gsl::Pointer]] maybe<T &> {
public:
  explicit maybe(T &t [[clang::lifetimebound]]) : at_(&t) {}
  bool some() const { return at_ != nullptr; }

private:
  T *at_;
};

template <typename Policy, typename F>
void async_wait(event_loop<Policy> &loop, F &&f [[clang::annotate("reloco_require_send", event_loop<Policy>::multi)]]) {
  loop.on_event(std::forward<F>(f));
}
} // namespace t1

namespace reloco {
template <typename T> struct is_send : std::true_type {};
template <typename T> struct is_sync : std::true_type {};
template <typename T>
struct RULES_UNSAFE("a multi-threaded engine synchronizes its own state")
    is_sync<t1::job<t1::engine<T, t1::multi_policy>>> : std::true_type {};
template <>
struct RULES_UNSAFE("only the thread that holds it pushes, and the counter is not shared")
    is_send<t1::pusher> : std::true_type {};
template <> struct is_sync<t1::pusher> : std::false_type {};
template <typename T> inline constexpr bool is_sync_v = is_sync<T>::value;
template <typename T>
struct RULES_UNSAFE("a borrow of a T: moving it shares the T, which is Sync")
    is_send<t1::maybe<T &>> : is_sync<std::remove_const_t<T>> {};
template <> struct is_sync<t1::unsync_cell> : std::false_type {};
template <> struct is_sync<t1::no_lock> : std::false_type {};
template <typename Traits>
struct RULES_UNSAFE("every change to its state happens under its writer lock")
    is_sync<t1::domain<Traits>> : std::bool_constant<is_sync_v<typename Traits::lock_type>> {};
} // namespace reloco

// case: bad raw_pointer_to_thread run tsan
void bad_raw_pointer_to_thread() {
  long n = 0;
  long *p = &n;         // expect: reloco-borrow
  std::thread t([p]() { // expect: reloco-send-sync
    RULES_UNSAFE("n outlives the thread, which is joined below") { ++*p; }
  });
  RULES_UNSAFE("n is alive") { ++*p; }
  t.join();
  sink(n);
}

// case: good owner_moved_to_thread run tsan
void good_owner_moved_to_thread() {
  auto b = toy::box<long>::make(4);
  std::thread t([b = std::move(b)]() { sink(*b); });
  t.join();
}

// case: bad type_erased_callable_to_thread
void bad_type_erased_callable_to_thread() {
  toy::fn<void()> f([]() { sink(1); });
  std::thread t([f = std::move(f)]() { f(); }); // expect: reloco-send-sync
  t.join();
}

// case: good optional_reference_to_sync_moved
// `Option<&i32>` is Send: the trait's specialization names a reference (`is_send<maybe<T &>>`).
void good_optional_reference_to_sync_moved() {
  const int n = 4;
  const t1::maybe<const int &> m(n);
  toy::thread_scope([&](const toy::scope &s) { s.spawn([m]() { sink(m.some()); }); });
}

// case: bad optional_reference_to_unsync_moved
// `Option<&Cell<i32>>` is not: Cell is not Sync.
void bad_optional_reference_to_unsync_moved() {
  const t1::unsync_cell c;
  const t1::maybe<const t1::unsync_cell &> m(c);
  toy::thread_scope([&](const toy::scope &s) {
    s.spawn([m]() { sink(m.some()); }); // expect: reloco-send-sync
  });
}

// case: bad unsynchronized_mutable_shared
void bad_unsynchronized_mutable_shared() {
  const t1::memo m;
  toy::thread_scope([&m](const toy::scope &s) {
    s.spawn([&m]() { sink(m.get()); }); // expect: reloco-send-sync
    sink(m.get());
  });
}

// case: good synchronized_mutable_shared
void good_synchronized_mutable_shared() {
  const t1::counted c;
  toy::thread_scope([&c](const toy::scope &s) {
    s.spawn([&c]() { sink(c.get()); });
    sink(c.get());
  });
}

// case: good atomic_shared
void good_atomic_shared() {
  std::atomic<long> total{0};
  toy::thread_scope([&total](const toy::scope &s) {
    s.spawn([&total]() { total.fetch_add(1); });
    s.spawn([&total]() { total.fetch_add(1); });
  });
  sink(total.load());
}

// case: bad shared_ptr_to_unsynchronized
void bad_shared_ptr_to_unsynchronized() {
  auto shared = std::make_shared<t1::memo>();
  std::thread t([shared]() { // expect: reloco-send-sync
    RULES_UNSAFE("shared is not null: make_shared made it") { sink(shared->get()); }
  });
  RULES_UNSAFE("shared is not null: make_shared made it") { sink(shared->get()); }
  t.join();
}

// case: good shared_ptr_to_synchronized
void good_shared_ptr_to_synchronized() {
  auto shared = std::make_shared<t1::counted>();
  std::thread t([shared]() {
    RULES_UNSAFE("shared is not null: make_shared made it") { sink(shared->get()); }
  });
  RULES_UNSAFE("shared is not null: make_shared made it") { sink(shared->get()); }
  t.join();
}

// case: bad lock_guard_to_thread
void bad_lock_guard_to_thread() {
  static std::mutex m;
  RULES_UNSAFE("a mutex is Sync") {
    std::unique_lock<std::mutex> lock(m);
    std::thread t([lock = std::move(lock)]() {}); // expect: reloco-send-sync
    t.join();
  }
}

// case: good declared_send
void good_declared_send() {
  t1::table_ref r;
  RULES_UNSAFE("rows is a static constant") { r.row = &t1::rows[0]; }
  std::thread t([r]() {
    RULES_UNSAFE("row points at rows") { sink(*r.row); }
  });
  t.join();
}

// case: good string_moved_to_thread run tsan
void good_string_moved_to_thread() {
  std::string s(40, 'x');
  std::thread t([s = std::move(s)]() { sink(static_cast<long>(s.size())); });
  t.join();
}

// case: good declared_impl_over_an_associated_type
void good_declared_impl_over_an_associated_type() {
  const t1::domain<t1::locked_traits> d{};
  toy::thread_scope([&d](const toy::scope &sc) { sc.spawn([&d]() { d.read(); }); });
}

// case: bad declared_impl_over_an_associated_type_that_is_not_sync
void bad_declared_impl_over_an_associated_type_that_is_not_sync() {
  const t1::domain<t1::unlocked_traits> d{};
  toy::thread_scope([&d](const toy::scope &sc) {
    sc.spawn([&d]() { d.read(); }); // expect: reloco-send-sync
  });
}

// case: good declared_impl_for_one_instantiation
void good_declared_impl_for_one_instantiation() {
  const t1::job<t1::engine<int, t1::multi_policy>> j{};
  toy::thread_scope([&j](const toy::scope &sc) { sc.spawn([&j]() { j.run(); }); });
}

// case: bad declared_impl_does_not_cover_another_instantiation
// The declared impl matches the whole pattern, nested arguments included, as the compiler's deduction does.
void bad_declared_impl_does_not_cover_another_instantiation() {
  const t1::job<t1::engine<int, t1::single_policy>> j{};
  toy::thread_scope([&j](const toy::scope &sc) {
    sc.spawn([&j]() { j.run(); }); // expect: reloco-send-sync
  });
}

// case: good non_const_member_needs_only_send
// Calling a non-const member uses the capture exclusively (Rust's &mut self): it needs Send, not Sync.
void good_non_const_member_needs_only_send() {
  long n = 0;
  t1::pusher p;
  RULES_UNSAFE("n outlives p") { p.slot = &n; }
  toy::thread_scope([&p](const toy::scope &sc) { sc.spawn([&p]() { p.push(); }); });
}

// case: bad callback_of_multi_threaded_loop
void bad_callback_of_multi_threaded_loop() {
  t1::event_loop<t1::multi_policy> loop;
  const t1::memo m;
  loop.on_event([&m]() { sink(m.get()); }); // expect: reloco-send-sync
}

// case: good callback_of_single_threaded_loop
// The same callback on a loop that one thread drives crosses no thread.
void good_callback_of_single_threaded_loop() {
  t1::event_loop<t1::single_policy> loop;
  const t1::memo m;
  loop.on_event([&m]() { sink(m.get()); });
}

// case: bad callback_through_front_end
// The front end's own bound is checked at its caller; passing its parameter on is then no second crossing.
void bad_callback_through_front_end() {
  t1::event_loop<t1::multi_policy> loop;
  const t1::memo m;
  t1::async_wait(loop, [&m]() { sink(m.get()); }); // expect: reloco-send-sync
}

// case: good send_callback_of_multi_threaded_loop
void good_send_callback_of_multi_threaded_loop() {
  t1::event_loop<t1::multi_policy> loop;
  const t1::counted c;
  t1::async_wait(loop, [&c]() { sink(c.get()); });
}

namespace t1_impls {
// A polymorphic class, whose objects may be of any derived class at run time, and a final one, which may not.
struct shape {
  virtual ~shape() = default;
  virtual long area() const { return 1; }
};
struct square final : shape {
  long area() const override { return 4; }
};
} // namespace t1_impls

// case: good mutable_span_of_unsync_elements_to_thread
// span<T> is &mut [T]: Send when T is, as memo is (std.rfacts: `impl<T> Send for span<T> where T: Send`).
void good_mutable_span_of_unsync_elements_to_thread() {
  std::array<t1::memo, 2> m;
  toy::thread_scope([&m](const toy::scope &s) {
    const std::span<t1::memo> sp(m);
    s.spawn([sp]() { sink(static_cast<long>(sp.size())); });
  });
}

// case: bad const_span_of_unsync_elements_to_thread
// span<const T> is &[T]: Send only when T is Sync, which memo is not.
void bad_const_span_of_unsync_elements_to_thread() {
  const std::array<t1::memo, 2> m;
  toy::thread_scope([&m](const toy::scope &s) {
    const std::span<const t1::memo> sp(m);
    s.spawn([sp]() { sink(static_cast<long>(sp.size())); }); // expect: reloco-send-sync
  });
}

// case: good mutable_reference_wrapper_to_thread
// reference_wrapper<T> is &mut T: Send when T is.
void good_mutable_reference_wrapper_to_thread() {
  t1::memo m;
  toy::thread_scope([&m](const toy::scope &s) {
    const std::reference_wrapper<t1::memo> r = std::ref(m);
    s.spawn([r]() { sink(r.get().value); });
  });
}

// case: bad const_reference_wrapper_to_thread
// reference_wrapper<const T> is &T: Send only when T is Sync.
void bad_const_reference_wrapper_to_thread() {
  const t1::memo m;
  toy::thread_scope([&m](const toy::scope &s) {
    const std::reference_wrapper<const t1::memo> r = std::cref(m);
    s.spawn([r]() { sink(r.get().get()); }); // expect: reloco-send-sync
  });
}

// case: bad polymorphic_unique_ptr_to_thread
// Box<dyn Trait> is Send only when the trait object says so: a polymorphic pointee may be any derived class.
void bad_polymorphic_unique_ptr_to_thread() {
  std::unique_ptr<t1_impls::shape> p = std::make_unique<t1_impls::shape>();
  std::thread t([p = std::move(p)]() { sink(static_cast<long>(p != nullptr)); }); // expect: reloco-send-sync
  t.join();
}

// case: good final_class_unique_ptr_to_thread
// A final class is what it is: its unique_ptr is Send as its members are.
void good_final_class_unique_ptr_to_thread() {
  std::unique_ptr<t1_impls::square> p = std::make_unique<t1_impls::square>();
  std::thread t([p = std::move(p)]() { sink(static_cast<long>(p != nullptr)); });
  t.join();
}
