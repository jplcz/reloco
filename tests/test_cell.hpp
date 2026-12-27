// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

// Parts of a test fixture that refer to each other: a device model, the driver given it, handles to both, and the
// buffers in flight. A driver under test re-enters its environment and completes into the test, so a `ref_cell` would
// refuse the nested borrows; Rust tests keep such parts in `UnsafeCell`s of one leaked bench.

#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/mem.hpp>
#include <reloco/send_sync.hpp>

#include <memory>
#include <type_traits>
#include <utility>

/**
 * A fixture member that is used through `const` access: `cell->method()`, `*cell`. Only for fixtures driven by one
 * thread, whose parts are plain objects at fixed addresses for the whole test.
 */
template <typename T> class test_cell {
public:
  /** Built in place, not by make(): on AppleClang 21 a list, which points into itself, arrived from there as a copy. */
  test_cell() : value_() {}
  /** The value built from @p args, or the one that a function returns (for an aggregate with nested braces). */
  template <typename Arg, typename... Args>
  explicit test_cell(Arg &&arg, Args &&...args)
      : value_(make(std::forward<Arg>(arg), std::forward<Args>(args)...)) {}
  test_cell(const test_cell &) = delete;
  test_cell &operator=(const test_cell &) = delete;

  T &operator*() const noexcept {
    RELOCO_UNSAFE("only the thread running the test uses the fixture, and its parts stay in place until it ends") {
      return *reloco::unsafe_unbound(&value_);
    }
  }
  T *operator->() const noexcept { return &**this; }

private:
  /** Whether F() is a T itself, not something a T can be made from. */
  template <typename F, typename = void> struct is_maker : std::false_type {};
  template <typename F>
  struct is_maker<F, std::void_t<std::invoke_result_t<F>>> : std::is_same<std::invoke_result_t<F>, T> {};

  template <typename... Args> static T make(Args &&...args) {
    // The function first: a T that takes callables, or anything, must not swallow it.
    if constexpr (sizeof...(Args) == 1 && (is_maker<Args &&>::value && ...))
      return (std::forward<Args>(args)(), ...);
    else if constexpr (std::is_constructible_v<T, Args &&...>)
      RELOCO_UNSAFE("a test's own arguments: a range of iterators is the range of a live container") {
        return T(std::forward<Args>(args)...);
      }
    else
      return T{std::forward<Args>(args)...}; // an aggregate
  }

  RELOCO_UNSAFE("reached only through operator*, on the terms given there") mutable T value_;
};

/**
 * A test_cell of an object whose handlers start one another: whichever threads run them, they use it in turn.
 */
template <typename T> class test_chain_cell : public test_cell<T> {
public:
  using test_cell<T>::test_cell;
};

/** A test_cell to read a result from that a handler has not delivered yet. */
template <typename T> auto test_pending() noexcept {
  return []() noexcept -> reloco::result<T> { return reloco::unexpected(reloco::error::busy); };
}

/** `const test_cell c(make());` */
template <typename T> test_cell(T) -> test_cell<T>;

/**
 * The object one handler destroys, once, on whichever thread runs it: often the operation that handler belongs to.
 */
template <typename T>
class RELOCO_OWNER RELOCO_SEND RELOCO_UNSAFE("one handler uses it, and destroys it at its end") test_doomed {
public:
  explicit test_doomed(std::unique_ptr<T> what) noexcept : what_(what.release()) {}
  T &operator*() const noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("the handler that destroys it has not run yet: the test starts it through this") { return *what_; }
  }
  T *operator->() const noexcept RELOCO_LIFETIMEBOUND { return &**this; }
  void destroy() const noexcept {
    RELOCO_UNSAFE("called once, by the handler") { delete what_; }
  }

private:
  RELOCO_UNSAFE("a unique_ptr's object, owned until destroy()") T *what_;
};

/**
 * What @p cell holds, to move from. The test may still look at the cell afterwards, which is how it checks the state a
 * move leaves behind.
 */
template <typename T> T &&test_moved(const test_cell<T> &cell) noexcept {
  RELOCO_UNSAFE("a moved-from value stays a value; only the test itself looks at it again") {
    return static_cast<T &&>(*reloco::unsafe_unbound(&*cell));
  }
}

/** The same for what a result, an optional or a smart pointer holds. */
template <typename H> auto &&test_moved(H &holder) noexcept {
  RELOCO_UNSAFE("a moved-from value stays a value; only the test itself looks at it again") {
    return std::move(*reloco::unsafe_unbound(&*holder));
  }
}

/** @p value, to move from where a closure runs once but could run again, or from behind a reference (Rust: FnOnce). */
template <typename T> T &&test_take(T &value) noexcept {
  RELOCO_UNSAFE("a moved-from value stays a value, and the test does not use it again") {
    return static_cast<T &&>(*reloco::unsafe_unbound(&value));
  }
}

/** @p view of an object, for the same object's own change: how a test checks that it copes with aliasing. */
template <typename View> View test_alias(View view) noexcept {
  RELOCO_UNSAFE("the view is given to one call only, on the live object it views") {
    return reloco::unsafe_unbound(view);
  }
}

/** What @p allocator gives out, for a fixture that keeps both on one thread. */
template <typename A> auto test_ref(const A &allocator RELOCO_LIFETIMEBOUND) noexcept {
  RELOCO_UNSAFE("a test uses an allocator that is not synchronized on its own thread only") { return allocator.ref(); }
}

/** A member that pins the object it is in, which stays an aggregate (Rust: `PhantomPinned`). */
struct test_pinned {
  test_pinned() = default;
  test_pinned(const test_pinned &) = delete;
  test_pinned &operator=(const test_pinned &) = delete;
};

/**
 * @p value, tied to no borrow (Rust: `Pin::new_unchecked` over a raw pointer): what a test registers with the object
 * under test, which only links it. The caller unregisters or finishes it before it is destroyed.
 */
template <typename T>
RELOCO_UNSAFE("the caller unregisters value from everything that links it before it is destroyed")
T &test_pin(T &value) noexcept {
  RELOCO_UNSAFE("the caller keeps to the terms above") { return *reloco::unsafe_unbound(&value); }
}

namespace reloco {
template <typename T>
struct RELOCO_UNSAFE("only handlers that start one another use it, so never two at a time")
    is_send<test_chain_cell<T>> : is_send<T> {};
template <typename T>
struct RELOCO_UNSAFE("only handlers that start one another use it, so never two at a time")
    is_sync<test_chain_cell<T>> : is_send<T> {};
} // namespace reloco
