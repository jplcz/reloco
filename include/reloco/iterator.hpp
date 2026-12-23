// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file iterator.hpp
 * @brief Lazy, zero-allocation iterator adaptors mirroring Rust's
 * `std::iter::Iterator` adapter chain (`Fuse`, `Zip`, `Map`, `Filter`,
 * `Enumerate`, `Take`, `Skip`, `Chain`), plus `std::iter` *source*
 * (generating) iterators (`from_fn`, `once_item`, `repeat`, `successors`,
 * `empty`), layered on top of ordinary C++
 * `begin()`/`end()` range-for support.
 *
 * Every adaptor in this file is, at the same time:
 *
 * - **A Rust-style pull iterator**: `next()` returns `optional<Item>`
 *   (empty once exhausted), matching Rust's `Iterator::next(&mut self)
 *   -> Option<Self::Item>` exactly -- repeatedly calling `next()` after
 *   exhaustion is well-defined (keeps returning an empty `optional`), the
 *   same guarantee Rust's `FusedIterator` documents (every adaptor here
 *   already behaves as if fused; `.fuse()` exists mainly so a *foreign*
 *   iterator that does not already guarantee this can be wrapped safely).
 * - **A C++ range**: `begin()`/`end()` return a single-pass
 *   `std::input_iterator_tag` cursor plus a distinct sentinel type (this
 *   has been legal for a C++ range-for loop since C++11 -- the loop only
 *   ever compares `__begin != __end`, it never requires the two to share
 *   a type), so every adaptor chain is directly usable in a range-for
 *   loop: `for (auto &x : reloco::iter(v).filter(pred)) ...`.
 *
 * **Item shape.** An adaptor that only *borrows* from an underlying range
 * (the root `reloco::iter(range)`, `filter`, `take`, `skip`, `fuse`,
 * `chain`) has `item_type = std::reference_wrapper<T>` (or `const T`) --
 * reloco's established "nullable reference" idiom for anything that must
 * fit inside an `optional<...>` (see `variant.hpp`'s `as<T>()`, which uses
 * the exact same shape for the same reason: `optional<T&>` is not a thing
 * reloco's `optional<T>` supports, since it manages storage by value).
 * The range-for cursor transparently unwraps this back to `T &` before
 * handing it to the loop body, so callers only ever see `reference_wrapper`
 * if they call `next()` directly. An adaptor that *produces new values*
 * (`map`, `enumerate`, `zip`) has a plain, owned `item_type` instead (the
 * callable's return type, or a `std::pair` of the upstream item types).
 *
 * **Consuming, single-pass, lvalue-only.** Every adaptor factory method
 * (`map`/`filter`/`fuse`/`zip`/`enumerate`/`take`/`skip`/`chain`) moves
 * `*this` into the returned adaptor, matching Rust's `self`-by-value
 * adapter methods -- the original binding is left moved-from and should
 * not be reused, exactly like a consumed Rust iterator. `next()` and
 * `begin()`/`end()` are all lvalue-`&`-qualified only, with an explicit
 * `= delete`d rvalue overload: an adaptor's C++ cursor holds a pointer
 * back into the adaptor object itself (to call `next()` through it on
 * every `operator++`), so handing back a live cursor/iterator from a
 * temporary adaptor (`reloco::iter(v).map(f).begin()`) would immediately
 * dangle once that temporary is destroyed at the end of the full
 * expression -- the same hazard, and the same fix (delete the rvalue
 * overload), `rvalue_safety.hpp`'s `RELOCO_BLOCK_RVALUE_ACCESS` applies to
 * every reloco container's own `begin()`/`end()`. This does *not* get in
 * the way of the common case, `for (auto &x : reloco::iter(v).map(f))`:
 * the range-for loop binds the range-expression to a hidden `auto &&`
 * local first (lifetime-extending the temporary adaptor chain for the
 * loop's duration), so `begin()`/`end()` are always called through that
 * lvalue, never directly on the rvalue expression.
 *
 * **No allocation, no exceptions, no RTTI**: every adaptor stores its
 * upstream adaptor(s)/iterators and callable(s) inline by value; nothing
 * here allocates, so this header is safe to use in kernel/bare-metal code
 * exactly like the rest of reloco.
 *
 * **Writing your own generating (source) iterator.** `iterator_adaptor`
 * is a CRTP base, not a closed set of adaptors: any class publicly
 * derived from `iterator_adaptor<Derived, Item>` that implements
 * `optional<Item> next_impl() noexcept` -- called once per `next()`/
 * cursor-increment, never again once it has returned empty -- is a full
 * citizen of the adaptor chain (`.map()`, `.take()`, range-for, etc. all
 * work on it for free), infinite generators included (see `repeat()`
 * below for why an infinite one must always be paired with `.take(n)` or
 * another early-stopping adaptor). `from_fn()`/`once_item()`/`repeat()`/
 * `successors()`/`empty()` are exactly such classes, provided so most
 * generating iterators never need a hand-written one at all.
 */

#include "array.hpp"
#include "control_flow.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "ordering.hpp"

#include <cstddef>
#include <functional>
#include <iterator>
#include <type_traits>
#include <utility>

namespace reloco {

namespace detail {

template <typename T> struct is_reference_wrapper : std::false_type {};
template <typename T> struct is_reference_wrapper<std::reference_wrapper<T>> : std::true_type {};
template <typename T> inline constexpr bool is_reference_wrapper_v = is_reference_wrapper<T>::value;

template <typename T, bool IsWrapper = is_reference_wrapper_v<std::remove_reference_t<T>>> struct unwrap_return {
  using type = T &;
};

// If it's a wrapper, it always returns an lvalue reference to the inner type
template <typename T> struct unwrap_return<T, true> {
  using type = typename std::remove_reference_t<T>::type &;
};

template <typename Item> using unwrap_return_t = typename unwrap_return<Item>::type;

template <typename Item>
[[nodiscard]] constexpr unwrap_return_t<Item> unwrap_item(Item &item RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (is_reference_wrapper_v<std::remove_reference_t<Item>>) {
    return item.get();
  } else {
    return (item);
  }
}

// An iterator is double-ended when it provides `next_back_impl()`. Adaptors
// declare it as a constrained template, so the trait is only true when their
// upstream is double-ended too.
template <typename T, typename = void> struct is_double_ended : std::false_type {};
template <typename T>
struct is_double_ended<T, std::void_t<decltype(std::declval<T &>().next_back_impl())>> : std::true_type {};

// Moves an owned item out, but copies the target of a `std::reference_wrapper`
// (the element still belongs to the source container).
template <typename Item> constexpr decltype(auto) forward_item(Item &item RELOCO_LIFETIMEBOUND) noexcept {
  if constexpr (is_reference_wrapper_v<Item>) {
    return item.get();
  } else {
    return std::move(item);
  }
}

// Return type of a callable that yields `optional<U>` for an upstream item (used by `filter_map`/`map_while`).
template <typename Upstream, typename F>
using mapped_option_t =
    std::decay_t<decltype(std::declval<F &>()(forward_item(std::declval<typename Upstream::item_type &>())))>;

} // namespace detail

/** @brief `true` if `It` supports `next_back()` (it is a double-ended iterator, like Rust's `DoubleEndedIterator`). */
template <typename It> inline constexpr bool is_double_ended_v = detail::is_double_ended<It>::value;

template <typename Upstream> class fuse_iterator;
template <typename A, typename B> class zip_iterator;
template <typename Upstream, typename F> class map_iterator;
template <typename Upstream, typename F> class filter_iterator;
template <typename Upstream> class enumerate_iterator;
template <typename Upstream> class take_iterator;
template <typename Upstream> class skip_iterator;
template <typename A, typename B> class chain_iterator;
template <typename It, typename Sentinel> class range_iterator;
template <typename Upstream> class peekable_iterator;
template <typename Upstream> class flatten_iterator;
template <typename Upstream> class step_by_iterator;
template <typename Upstream> class dedup_iterator;
template <typename Upstream> class intersperse_iterator;
template <typename Upstream, std::size_t N> class windows_iterator;
template <typename A, typename B> class merge_iterator;
template <typename Upstream> class rev_iterator;
template <typename Upstream, typename F> class take_while_iterator;
template <typename Upstream, typename F> class skip_while_iterator;
template <typename Upstream, typename F> class map_while_iterator;
template <typename Upstream, typename F> class filter_map_iterator;
template <typename Upstream> class cycle_iterator;
template <typename Upstream, typename State, typename F> class scan_iterator;
template <typename Upstream, typename F> class inspect_iterator;
template <typename Upstream> class by_ref_iterator;

/**
 * @brief CRTP base providing Rust's `Iterator` adapter/terminal methods on
 * top of a single `Derived::next_impl()` primitive.
 *
 * `Derived` must be publicly derived from `iterator_adaptor<Derived, Item>`
 * and implement `optional<Item> next_impl() noexcept` (called exactly once
 * per `next()`/cursor-increment; never called again once it has returned
 * an empty `optional`, so it is free to assume it will not be polled past
 * exhaustion). See the file-level docs for the `Item` shape convention.
 */
template <typename Derived, typename Item> class iterator_adaptor {
public:
  using item_type = Item;

  /** @brief The unwrapped element type (`T` whether `item_type` is `T`
   * itself or `std::reference_wrapper<T>`); the type callables/predicates
   * passed to `.map()`/`.filter()`/etc. actually see. */
  using value_type = std::remove_reference_t<decltype(detail::unwrap_item(std::declval<item_type &>()))>;

  /** @brief Rust `Iterator::next()` equivalent. Lvalue-only: see the
   * file-level docs for why an rvalue overload is deleted. */
  [[nodiscard]] optional<item_type> next() & noexcept { return derived().next_impl(); }
  optional<item_type> next() && noexcept = delete;

  /** @brief Sentinel type `end()` returns; compares equal to a `cursor`
   * that has been exhausted. Carries no state. */
  class sentinel {};

  /** @brief Single-pass `std::input_iterator_tag` cursor driving `Derived`
   * through repeated `next()` calls; caches the current item so
   * `operator*` can be called more than once between increments. */
  class RELOCO_POINTER cursor {
  public:
    using iterator_category = std::input_iterator_tag;
    using value_type = std::remove_reference_t<decltype(detail::unwrap_item(std::declval<item_type &>()))>;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    using reference = decltype(detail::unwrap_item(std::declval<item_type &>()));

    constexpr cursor() noexcept = default;

    [[nodiscard]] reference operator*() noexcept RELOCO_LIFETIMEBOUND { return detail::unwrap_item(*current_); }

    cursor &operator++() & noexcept {
      RELOCO_UNSAFE(
          "owner_ is the adaptor whose begin() made this cursor (lifetimebound), alive while the cursor is used") {
        current_ = owner_->next();
      }
      return *this;
    }

    void operator++(int) noexcept { ++(*this); }

    [[nodiscard]] friend bool operator==(const cursor &c, sentinel) noexcept { return !c.current_.has_value(); }
    [[nodiscard]] friend bool operator!=(const cursor &c, sentinel s) noexcept { return !(c == s); }
    [[nodiscard]] friend bool operator==(sentinel s, const cursor &c) noexcept { return c == s; }
    [[nodiscard]] friend bool operator!=(sentinel s, const cursor &c) noexcept { return c != s; }

  private:
    friend class iterator_adaptor;

    explicit cursor(Derived &owner RELOCO_LIFETIMEBOUND) noexcept : owner_(&owner), current_(owner.next()) {}

    Derived *owner_{nullptr};
    optional<item_type> current_{};
  };

  /** @brief Range-for entry point. Lvalue-only: see the file-level docs. */
  [[nodiscard]] cursor begin() & noexcept RELOCO_LIFETIMEBOUND { return cursor(derived()); }
  [[nodiscard]] sentinel end() & noexcept { return sentinel{}; }
  cursor begin() && noexcept = delete;
  sentinel end() && noexcept = delete;

  /** @brief Rust `Iterator::fuse()`: wraps `*this` so that, once it has
   * returned one empty `next()`, every subsequent call also returns empty
   * without polling `*this` again. Every adaptor in this file already
   * guarantees this on its own; `.fuse()` matters only when wrapping a
   * foreign, hand-written `next_impl()` that might not. */
  [[nodiscard]] fuse_iterator<Derived> fuse() noexcept;

  /** @brief Rust `Iterator::zip()`: pairs up items from `*this` and
   * @p other, stopping as soon as either side is exhausted. */
  template <typename Other> [[nodiscard]] zip_iterator<Derived, Other> zip(Other other) noexcept;

  /** @brief Rust `Iterator::map()`: applies @p f to every (unwrapped)
   * item, producing an adaptor whose `item_type` is `f`'s return type. */
  template <typename F> [[nodiscard]] map_iterator<Derived, F> map(F f) noexcept;

  /** @brief Rust `Iterator::filter()`: yields only the (unwrapped) items
   * for which @p pred returns `true`. */
  template <typename F> [[nodiscard]] filter_iterator<Derived, F> filter(F pred) noexcept;

  /** @brief Rust `Iterator::enumerate()`: pairs every item with its
   * zero-based position, `std::pair<std::size_t, item_type>`. */
  [[nodiscard]] enumerate_iterator<Derived> enumerate() noexcept;

  /** @brief Rust `Iterator::take(n)`: yields at most @p n items, then
   * stops without polling `*this` any further. */
  [[nodiscard]] take_iterator<Derived> take(std::size_t n) noexcept;

  /** @brief Rust `Iterator::skip(n)`: discards the first @p n items (on
   * the first `next()` call, matching Rust's own laziness), then yields
   * the rest. */
  [[nodiscard]] skip_iterator<Derived> skip(std::size_t n) noexcept;

  /** @brief Rust `Iterator::chain()`: yields every item of `*this`, then
   * every item of @p other. Both sides must share the same `item_type`. */
  template <typename Other> [[nodiscard]] chain_iterator<Derived, Other> chain(Other other) noexcept;

  /** @brief Rust `itertools::Itertools::peekable()`/std `Iterator::peekable()`:
   * wraps `*this` so the next item can be inspected via `.peek()` without
   * consuming it. */
  [[nodiscard]] peekable_iterator<Derived> peekable() noexcept;

  /** @brief Rust `Iterator::flatten()`: flattens an iterator whose items
   * are themselves iterable (anything with `begin()`/`end()`, including a
   * plain container or another adaptor chain) into one flat stream.
   * `value_type` must have `begin()`/`end()`. When the items refer to ranges
   * that live elsewhere (`iter(vv).flatten()`), the flat items are references
   * to their elements. When the items are ranges held by value (the
   * containers a `flat_map` function returns), the adaptor destroys each one
   * as it moves on, so the flat items are the elements themselves (Rust's
   * `IntoIter`): moved out, or copied from a trivially copyable range such as
   * an array of scalars. A view held by value (`span<std::string>`) still
   * yields references, as its elements live elsewhere. */
  [[nodiscard]] flatten_iterator<Derived> flatten() noexcept;

  /** @brief Rust `Iterator::flat_map()`: `.map(f).flatten()` fused into
   * one call -- @p f must return something iterable (see @ref flatten). */
  template <typename F> [[nodiscard]] auto flat_map(F f) noexcept;

  /** @brief Rust `Iterator::step_by(n)`: yields every `n`-th item,
   * starting with the first (`n` must be `> 0`). */
  [[nodiscard]] step_by_iterator<Derived> step_by(std::size_t n) noexcept;

  /** @brief itertools `Itertools::dedup()`: drops consecutive items that
   * compare equal to the one before them (via `operator==` on the
   * unwrapped item), keeping the first of each run. Requires `item_type`
   * to be copy-constructible (to remember the previous item). */
  [[nodiscard]] dedup_iterator<Derived> dedup() noexcept;

  /** @brief itertools `Itertools::intersperse()`: inserts a copy of
   * @p separator between every pair of consecutive items (never before
   * the first or after the last). Requires `value_type` to be
   * copy-constructible. */
  [[nodiscard]] intersperse_iterator<Derived> intersperse(value_type separator) noexcept;

  /** @brief Rust slice `[T]::windows(N)` equivalent: yields every
   * contiguous, overlapping run of `N` consecutive items as an owned
   * `array<value_type, N>` (a copy of each window, so this works
   * regardless of whether `*this` borrows or owns its items). Requires
   * `value_type` to be default-constructible and copyable. */
  template <std::size_t N> [[nodiscard]] windows_iterator<Derived, N> windows() noexcept;

  /** @brief itertools `Itertools::merge()`: merges `*this` and @p other --
   * both assumed already sorted (ascending, via `operator<` on the
   * unwrapped item) -- into one sorted stream. Both sides must share the
   * same `item_type`. */
  template <typename Other> [[nodiscard]] merge_iterator<Derived, Other> merge(Other other) noexcept;

  /**
   * @brief Rust `DoubleEndedIterator::next_back()`: takes the last remaining item.
   * Only available on double-ended iterators (see `is_double_ended_v`).
   */
  [[nodiscard]] optional<item_type> next_back() & noexcept { return derived().next_back_impl(); }
  optional<item_type> next_back() && noexcept = delete;

  /** @brief Rust `Iterator::rev()`: iterates from the back. Requires a double-ended iterator. */
  [[nodiscard]] rev_iterator<Derived> rev() noexcept;

  /** @brief Rust `DoubleEndedIterator::nth_back(n)`: skips `n` items from the back, then takes the next one. */
  [[nodiscard]] optional<item_type> nth_back(std::size_t n) noexcept {
    for (;;) {
      auto item = next_back();
      if (!item) {
        return nullopt;
      }
      if (n == 0) {
        return item;
      }
      --n;
    }
  }

  /** @brief Rust `DoubleEndedIterator::rfold()`: like `fold()` but from the back. */
  template <typename Acc, typename F> [[nodiscard]] Acc rfold(Acc acc, F f) noexcept {
    while (auto item = next_back()) {
      acc = f(std::move(acc), detail::forward_item(*item));
    }
    return acc;
  }

  /** @brief Rust `DoubleEndedIterator::rfind()`: last item matching `pred`, searching from the back. */
  template <typename F> [[nodiscard]] optional<item_type> rfind(F pred) noexcept {
    while (auto item = next_back()) {
      if (pred(detail::unwrap_item(*item))) {
        return item;
      }
    }
    return nullopt;
  }

  /** @brief Rust `DoubleEndedIterator::try_rfold()`: `try_fold()` from the back. */
  template <typename Acc, typename F> [[nodiscard]] result<Acc> try_rfold(Acc acc, F f) noexcept {
    while (auto item = next_back()) {
      result<Acc> step = f(std::move(acc), detail::forward_item(*item));
      if (!step) {
        return reloco::unexpected(step.error());
      }
      acc = std::move(step.value());
    }
    return result<Acc>(std::move(acc));
  }

  /** @brief Rust `Iterator::take_while()`: yields items until `pred` first returns false, then stops for good. */
  template <typename F> [[nodiscard]] take_while_iterator<Derived, F> take_while(F pred) noexcept;

  /** @brief Rust `Iterator::skip_while()`: drops items while `pred` is true, then yields everything else. */
  template <typename F> [[nodiscard]] skip_while_iterator<Derived, F> skip_while(F pred) noexcept;

  /**
   * @brief Rust `Iterator::map_while()`: `f` returns an `optional<U>`; yields the contained values
   * until `f` first returns an empty optional, then stops for good.
   */
  template <typename F> [[nodiscard]] map_while_iterator<Derived, F> map_while(F f) noexcept;

  /** @brief Rust `Iterator::filter_map()`: `f` returns an `optional<U>`; yields the contained values, skipping
   * empties. */
  template <typename F> [[nodiscard]] filter_map_iterator<Derived, F> filter_map(F f) noexcept;

  /**
   * @brief Rust `Iterator::cycle()`: repeats the sequence forever. Requires a copyable iterator
   * (the original is kept to restart from). An empty source stays empty. Pair with `take(n)`.
   */
  [[nodiscard]] cycle_iterator<Derived> cycle() noexcept;

  /**
   * @brief Rust `Iterator::scan()`: `f(state &, item)` returns an `optional<U>`; yields the contained values until
   * `f` first returns an empty optional, then stops for good. The state lives in the adaptor.
   */
  template <typename State, typename F>
  [[nodiscard]] scan_iterator<Derived, State, F> scan(State initial, F f) noexcept;

  /** @brief Rust `Iterator::inspect()`: calls `f(const item &)` on each item as it passes, then yields it. */
  template <typename F> [[nodiscard]] inspect_iterator<Derived, F> inspect(F f) noexcept;

  /**
   * @brief Rust `Iterator::by_ref()`: an adaptor that pulls from this iterator in place instead of taking it, so
   * this one can be used again after the adaptor (`it.by_ref().take(2)`) is done.
   */
  [[nodiscard]] by_ref_iterator<Derived> by_ref() & noexcept RELOCO_LIFETIMEBOUND;
  by_ref_iterator<Derived> by_ref() && = delete;

  /** @brief Rust `Iterator::cloned()`: copies of the (unwrapped) items, for an iterator of references. */
  [[nodiscard]] auto cloned() noexcept {
    return map([](const value_type &item) { return std::remove_const_t<value_type>(item); });
  }

  /** @brief Rust `Iterator::copied()`: `cloned()` for trivially copyable items. */
  [[nodiscard]] auto copied() noexcept {
    static_assert(std::is_trivially_copyable_v<std::remove_const_t<value_type>>,
                  "copied() is for trivially copyable items (Rust's Copy); use cloned()");
    return cloned();
  }

  /**
   * @brief Rust `Iterator::try_fold()`: like `fold()`, but `f(acc, item)` returns a `result<Acc>` and the
   * first error stops the iteration and is returned. This is the error-handling version of `fold()`.
   */
  template <typename Acc, typename F> [[nodiscard]] result<Acc> try_fold(Acc acc, F f) noexcept {
    while (auto item = next()) {
      result<Acc> step = f(std::move(acc), detail::forward_item(*item));
      if (!step) {
        return reloco::unexpected(step.error());
      }
      acc = std::move(step.value());
    }
    return result<Acc>(std::move(acc));
  }

  /**
   * @brief Rust `Iterator::try_for_each()`: calls `f(item)` for each item until it asks to stop.
   *
   * `f` returns either a `result<void>` (the first error stops the loop and is returned) or a
   * `control_flow<B>` (the first break stops the loop and is returned; otherwise the result is a continue).
   * Use it instead of a hand-written loop with an early `return` when the stop is not an error.
   */
  template <typename F> [[nodiscard]] auto try_for_each(F f) noexcept {
    using R = std::decay_t<decltype(f(detail::forward_item(std::declval<typename Derived::item_type &>())))>;
    if constexpr (detail::is_control_flow<R>::value) {
      while (auto item = next()) {
        R step = f(detail::forward_item(*item));
        if (step.is_break()) {
          return step;
        }
      }
      return R::continue_with();
    } else {
      while (auto item = next()) {
        R step = f(detail::forward_item(*item));
        if (!step) {
          return step;
        }
      }
      return R();
    }
  }

  /**
   * @brief Rust `Iterator::collect()` into a container with `try_push_back` (e.g. `vector<T>`): returns
   * the container, or the first allocation/capacity error. Reference-wrapper items are copied.
   */
  template <typename Container> [[nodiscard]] result<Container> collect() noexcept {
    Container out;
    while (auto item = next()) {
      auto pushed = out.try_push_back(detail::forward_item(*item));
      if (!pushed) {
        return reloco::unexpected(pushed.error());
      }
    }
    return result<Container>(std::move(out));
  }

  /**
   * @brief Rust `Iterator::unzip()`: for an iterator of `std::pair<A, B>`, appends every `first` to `a` and every
   * `second` to `b` (both need `try_push_back`). Stops at the first error.
   */
  template <typename ContainerA, typename ContainerB>
  [[nodiscard]] result<void> unzip(ContainerA &a, ContainerB &b) noexcept {
    while (auto item = next()) {
      auto &pair = detail::unwrap_item(*item);
      auto pushed_a = a.try_push_back(detail::forward_item(pair.first));
      if (!pushed_a) {
        return reloco::unexpected(pushed_a.error());
      }
      auto pushed_b = b.try_push_back(detail::forward_item(pair.second));
      if (!pushed_b) {
        return reloco::unexpected(pushed_b.error());
      }
    }
    return result<void>();
  }

  /** @brief Rust `Iterator::for_each()`: calls @p f with every (unwrapped)
   * item, in order, draining `*this`. */
  template <typename F> void for_each(F f) noexcept {
    while (auto item = next())
      f(detail::forward_item(*item));
  }

  /** @brief Rust `Iterator::fold()`: left-fold, draining `*this`. */
  template <typename Acc, typename F> [[nodiscard]] Acc fold(Acc acc, F f) noexcept {
    while (auto item = next())
      acc = f(std::move(acc), detail::forward_item(*item));
    return acc;
  }

  /** @brief Rust `Iterator::count()`: number of remaining items, draining
   * `*this`. */
  [[nodiscard]] std::size_t count() noexcept {
    std::size_t n = 0;
    while (next())
      ++n;
    return n;
  }

  /** @brief Rust `Iterator::nth(n)`: the (0-based) `n`-th remaining item,
   * discarding everything before it; empty if `*this` is exhausted first
   * (matching Rust's `None`). */
  [[nodiscard]] optional<item_type> nth(std::size_t n) noexcept {
    for (;;) {
      auto item = next();
      if (!item)
        return nullopt;
      if (n == 0)
        return item;
      --n;
    }
  }

  /** @brief Rust `Iterator::all()`: `true` if @p pred holds for every
   * remaining item (vacuously `true` if already exhausted); stops at the
   * first `false`, draining only up to that point. */
  template <typename F> [[nodiscard]] bool all(F pred) noexcept {
    while (auto item = next())
      if (!pred(detail::unwrap_item(*item)))
        return false;
    return true;
  }

  /** @brief Rust `Iterator::any()`: `true` as soon as @p pred holds for
   * some remaining item; `false` if exhausted without one. */
  template <typename F> [[nodiscard]] bool any(F pred) noexcept {
    while (auto item = next())
      if (pred(detail::unwrap_item(*item)))
        return true;
    return false;
  }

  /** @brief Rust `Iterator::find()`: the first remaining item for which
   * @p pred returns `true`, or empty if none does -- draining every item
   * up to and including the match (or the whole adaptor, on no match). */
  template <typename F> [[nodiscard]] optional<item_type> find(F pred) noexcept {
    while (auto item = next())
      if (pred(detail::unwrap_item(*item)))
        return item;
    return nullopt;
  }

  /**
   * @brief Rust `Iterator::find_map()`: calls @p f (which returns an `optional<U>`) on each remaining item and
   * returns the first non-empty result, or empty if none; drains every item up to and including the match.
   */
  template <typename F>
  [[nodiscard]] auto find_map(F f) noexcept -> decltype(f(detail::forward_item(std::declval<item_type &>()))) {
    while (auto item = next()) {
      auto found = f(detail::forward_item(*item));
      if (found.has_value()) {
        return found;
      }
    }
    return nullopt;
  }

  /**
   * @brief Rust `Iterator::collect::<Result<C, E>>()`: for an iterator of `result<T>`, collects the `T` values into
   * `Container` (needs `try_push_back`) and stops at the first error item, returning that error; an allocation or
   * capacity error from the container is returned the same way.
   */
  template <typename Container> [[nodiscard]] result<Container> try_collect() noexcept {
    Container out;
    while (auto item = next()) {
      auto &step = detail::unwrap_item(*item);
      if (!step) {
        return reloco::unexpected(step.error());
      }
      static constexpr bool borrowed = detail::is_reference_wrapper_v<std::remove_reference_t<decltype(*item)>>;
      auto pushed = [&out, &step]() noexcept {
        if constexpr (borrowed) {
          return out.try_push_back(step.value());
        } else {
          return out.try_push_back(std::move(step.value()));
        }
      }();
      if (!pushed) {
        return reloco::unexpected(pushed.error());
      }
    }
    return result<Container>(std::move(out));
  }

  /**
   * @brief Rust `Extend::extend`: appends every remaining item to @p target with `try_push_back`, stopping at the
   * first error (items already appended stay).
   */
  template <typename Container> [[nodiscard]] result<void> into_extend(Container &target) noexcept {
    while (auto item = next()) {
      auto pushed = target.try_push_back(detail::forward_item(*item));
      if (!pushed) {
        return reloco::unexpected(pushed.error());
      }
    }
    return result<void>();
  }

  /** @brief Rust `Iterator::last()`: the final remaining item, or empty
   * if already exhausted; drains `*this`. */
  [[nodiscard]] optional<item_type> last() noexcept {
    optional<item_type> result = nullopt;
    while (auto item = next())
      result = std::move(item);
    return result;
  }

  /** @brief Rust `Iterator::min()`: the smallest remaining item (via
   * `operator<` on the unwrapped item), or empty if already exhausted.
   * If several items are equally smallest, the *first* is returned
   * (matching Rust). */
  [[nodiscard]] optional<item_type> min() noexcept {
    optional<item_type> best = next();
    if (!best)
      return nullopt;
    while (auto item = next())
      if (detail::unwrap_item(*item) < detail::unwrap_item(*best))
        best = std::move(item);
    return best;
  }

  /** @brief Rust `Iterator::max()`: the largest remaining item, or empty
   * if already exhausted. If several items are equally largest, the
   * *last* is returned (matching Rust). */
  [[nodiscard]] optional<item_type> max() noexcept {
    optional<item_type> best = next();
    if (!best)
      return nullopt;
    while (auto item = next())
      if (!(detail::unwrap_item(*item) < detail::unwrap_item(*best)))
        best = std::move(item);
    return best;
  }

  /** @brief Rust `Iterator::min_by_key()`: the item for which @p key_fn
   * returns the smallest key, or empty if already exhausted. Ties keep
   * the *first* match (matching Rust). */
  template <typename F> [[nodiscard]] optional<item_type> min_by_key(F key_fn) noexcept {
    optional<item_type> best = next();
    if (!best)
      return nullopt;
    auto best_key = key_fn(detail::unwrap_item(*best));
    while (auto item = next()) {
      auto key = key_fn(detail::unwrap_item(*item));
      if (key < best_key) {
        best_key = std::move(key);
        best = std::move(item);
      }
    }
    return best;
  }

  /** @brief Rust `Iterator::max_by_key()`: the item for which @p key_fn
   * returns the largest key, or empty if already exhausted. Ties keep the
   * *last* match (matching Rust). */
  template <typename F> [[nodiscard]] optional<item_type> max_by_key(F key_fn) noexcept {
    optional<item_type> best = next();
    if (!best)
      return nullopt;
    auto best_key = key_fn(detail::unwrap_item(*best));
    while (auto item = next()) {
      auto key = key_fn(detail::unwrap_item(*item));
      if (!(key < best_key)) {
        best_key = std::move(key);
        best = std::move(item);
      }
    }
    return best;
  }

  /** @brief Rust `Iterator::sum()`: left-fold over `operator+`, starting
   * from `Acc{}` (defaults to `value_type`). */
  template <typename Acc = value_type> [[nodiscard]] Acc sum() noexcept {
    Acc total{};
    while (auto item = next())
      total = std::move(total) + detail::unwrap_item(*item);
    return total;
  }

  /** @brief Rust `Iterator::product()`: left-fold over `operator*`,
   * starting from `Acc{1}` (defaults to `value_type`). */
  template <typename Acc = value_type> [[nodiscard]] Acc product() noexcept {
    Acc total{1};
    while (auto item = next())
      total = std::move(total) * detail::unwrap_item(*item);
    return total;
  }

  /** @brief Rust `Iterator::position()`: the index of the first item @p pred accepts, consuming up to it. */
  template <typename F> [[nodiscard]] optional<std::size_t> position(F pred) noexcept {
    std::size_t index = 0;
    while (auto item = next()) {
      if (pred(detail::unwrap_item(*item))) {
        return index;
      }
      ++index;
    }
    return nullopt;
  }

  /**
   * @brief Rust `Iterator::partition()`: the items @p pred accepts and those it rejects, in two new @p Container
   * (with `try_push_back`), keeping their order; the first allocation or capacity error is returned.
   */
  template <typename Container, typename F>
  [[nodiscard]] result<std::pair<Container, Container>> partition(F pred) noexcept {
    Container accepted;
    Container rejected;
    while (auto item = next()) {
      const bool keep = pred(detail::unwrap_item(*item));
      auto pushed = (keep ? accepted : rejected).try_push_back(detail::forward_item(*item));
      if (!pushed) {
        return reloco::unexpected(pushed.error());
      }
    }
    return result<std::pair<Container, Container>>(
        std::pair<Container, Container>(std::move(accepted), std::move(rejected)));
  }

  /**
   * @brief Rust `Iterator::reduce()`: folds with the first item as the start, `f(acc, item)`; `nullopt` if
   * there is none. Items that are references are copied into the accumulator.
   */
  template <typename F> [[nodiscard]] auto reduce(F f) noexcept {
    using Acc = std::decay_t<decltype(detail::forward_item(std::declval<item_type &>()))>;
    optional<Acc> acc;
    auto first = next();
    if (!first) {
      return acc;
    }
    Acc value(detail::forward_item(*first));
    while (auto item = next()) {
      value = f(std::move(value), detail::forward_item(*item));
    }
    acc = std::move(value);
    return acc;
  }

  /** @brief Rust `Iterator::max_by()`: the greatest item by `less(a, b)`; ties keep the last (as Rust). */
  template <typename Less> [[nodiscard]] optional<item_type> max_by(Less less) noexcept {
    optional<item_type> best = next();
    if (!best)
      return nullopt;
    while (auto item = next())
      if (!less(detail::unwrap_item(*item), detail::unwrap_item(*best)))
        best = std::move(item);
    return best;
  }

  /** @brief Rust `Iterator::min_by()`: the least item by `less(a, b)`; ties keep the first (as Rust). */
  template <typename Less> [[nodiscard]] optional<item_type> min_by(Less less) noexcept {
    optional<item_type> best = next();
    if (!best)
      return nullopt;
    while (auto item = next())
      if (less(detail::unwrap_item(*item), detail::unwrap_item(*best)))
        best = std::move(item);
    return best;
  }

  /** @brief Rust `Iterator::is_sorted_by()`: whether `in_order(previous, next)` holds for each neighbouring pair. */
  template <typename F> [[nodiscard]] bool is_sorted_by(F in_order) noexcept {
    optional<item_type> prev = next();
    if (!prev)
      return true;
    while (auto item = next()) {
      if (!in_order(detail::unwrap_item(*prev), detail::unwrap_item(*item)))
        return false;
      prev = std::move(item);
    }
    return true;
  }

  /** @brief Rust `Iterator::is_sorted()`: no item is less than the one before it. */
  [[nodiscard]] bool is_sorted() noexcept {
    return is_sorted_by([](const value_type &a, const value_type &b) { return !(b < a); });
  }

  /** @brief Rust `Iterator::is_sorted_by_key()`: `is_sorted()` on `key(item)`. */
  template <typename K> [[nodiscard]] bool is_sorted_by_key(K key) noexcept {
    return is_sorted_by([&key](const value_type &a, const value_type &b) { return !(key(b) < key(a)); });
  }

  /** @brief Rust `Iterator::cmp()`: lexicographic order of the items of this iterator and @p other. */
  template <typename Other> [[nodiscard]] ordering cmp(Other other) noexcept {
    for (;;) {
      auto a = next();
      auto b = other.next();
      if (!a)
        return b ? ordering::less : ordering::equal;
      if (!b)
        return ordering::greater;
      if (detail::unwrap_item(*a) < detail::unwrap_item(*b))
        return ordering::less;
      if (detail::unwrap_item(*b) < detail::unwrap_item(*a))
        return ordering::greater;
    }
  }

  /** @brief Rust `Iterator::eq()`: the same items, in the same order, and as many. Uses `operator==`. */
  template <typename Other> [[nodiscard]] bool eq(Other other) noexcept {
    for (;;) {
      auto a = next();
      auto b = other.next();
      if (!a || !b)
        return !a && !b;
      if (!(detail::unwrap_item(*a) == detail::unwrap_item(*b)))
        return false;
    }
  }

  /** @brief Rust `Iterator::ne()`, `lt()`, `le()`, `gt()`, `ge()`: from `eq()` and `cmp()`. */
  template <typename Other> [[nodiscard]] bool ne(Other other) noexcept { return !eq(std::move(other)); }
  template <typename Other> [[nodiscard]] bool lt(Other other) noexcept {
    return cmp(std::move(other)) == ordering::less;
  }
  template <typename Other> [[nodiscard]] bool le(Other other) noexcept {
    return cmp(std::move(other)) != ordering::greater;
  }
  template <typename Other> [[nodiscard]] bool gt(Other other) noexcept {
    return cmp(std::move(other)) == ordering::greater;
  }
  template <typename Other> [[nodiscard]] bool ge(Other other) noexcept {
    return cmp(std::move(other)) != ordering::less;
  }

private:
  [[nodiscard]] Derived &derived() & noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("iterator_adaptor is only a CRTP base: every object of it is the base of a Derived") {
      return static_cast<Derived &>(*this);
    }
  }
};

namespace detail {
/** @brief Item type of `range_iterator<It>`: a `std::reference_wrapper` when `*it` yields a reference, the value
 * itself when `*it` yields a prvalue (a proxy-like or computed element), so no reference to a temporary is ever
 * formed. */
template <typename It>
using range_item_t =
    std::conditional_t<std::is_reference_v<decltype(*std::declval<It &>())>,
                       std::reference_wrapper<std::remove_reference_t<decltype(*std::declval<It &>())>>,
                       std::remove_cv_t<decltype(*std::declval<It &>())>>;
} // namespace detail

/**
 * @brief Wraps any `[first, last)` iterator pair (typically a container's
 * own `begin()`/`end()`) as a Rust-style pull iterator borrowing from it:
 * `item_type` is `std::reference_wrapper<T>` (or `<const T>`) when the
 * iterator dereferences to a reference, never a copy. When it
 * dereferences to a prvalue (a computed element), `item_type` is that
 * value type. Constructed via `reloco::iter()`, never named directly.
 */
template <typename It, typename Sentinel = It>
class range_iterator : public iterator_adaptor<range_iterator<It, Sentinel>, detail::range_item_t<It>> {
public:
  range_iterator(It first, Sentinel last) noexcept : current_(std::move(first)), last_(std::move(last)) {}

  using item_type = detail::range_item_t<It>;

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (current_ == last_)
      return optional<item_type>();
    RELOCO_UNSAFE("current_ != last_ (checked above); the pair came from a range through iter(), which borrows it, so "
                  "it walks that range's elements") {
      item_type ref(*current_);
      ++current_;
      return ref;
    }
  }

  template <typename I = It, typename S = Sentinel,
            typename = std::enable_if_t<std::is_same_v<I, S> &&
                                        std::is_base_of_v<std::bidirectional_iterator_tag,
                                                          typename std::iterator_traits<I>::iterator_category>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    if (current_ == last_) {
      return optional<item_type>();
    }
    RELOCO_UNSAFE("current_ != last_ (checked above), so last_ can step back onto an element; the pair came from a "
                  "range through iter(), which borrows it, so it walks that range's elements") {
      --last_;
      return item_type(*last_);
    }
  }

private:
  It current_;
  Sentinel last_;
};

/**
 * @brief Wraps `range` (any type with `begin()`/`end()`) as a Rust-style
 * pull/range iterator borrowing from it (see `range_iterator`). Only
 * lvalue ranges are accepted -- the returned adaptor stores plain C++
 * iterators into `range`'s own storage, which would dangle immediately if
 * `range` were a temporary (see the file-level docs for the analogous
 * `begin()`/`end()` rvalue-blocking rationale).
 */
template <typename Range> [[nodiscard]] auto iter(Range &range RELOCO_LIFETIMEBOUND) noexcept {
  return range_iterator<decltype(range.begin())>(range.begin(), range.end());
}

/** @copydoc iter(Range&) */
template <typename Range> [[nodiscard]] auto iter(const Range &range RELOCO_LIFETIMEBOUND) noexcept {
  return range_iterator<decltype(range.begin())>(range.begin(), range.end());
}

// Blocks `reloco::iter(temporary())`: for a would-be rvalue argument, this
// forwarding-reference overload is the only viable candidate (a `Range &`/
// `const Range &` parameter cannot bind an rvalue... except `const Range &`
// *can*, via lifetime extension -- but partial ordering between function
// templates still prefers this exact-match forwarding reference over the
// const-lvalue-reference overload for an rvalue argument), so the call
// resolves here and fails to compile with a clear "use of deleted
// function" diagnostic instead of silently dangling.
template <typename Range> void iter(Range &&range) noexcept = delete;

/** @brief Rust `Iterator::fuse()`. See `iterator_adaptor::fuse()`. */
template <typename Upstream>
class fuse_iterator : public iterator_adaptor<fuse_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  explicit fuse_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (done_)
      return nullopt;
    auto item = upstream_.next();
    if (!item)
      done_ = true;
    return item;
  }

  template <typename U = Upstream, typename = std::enable_if_t<is_double_ended_v<U>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    if (done_) {
      return nullopt;
    }
    auto item = upstream_.next_back();
    if (!item) {
      done_ = true;
    }
    return item;
  }

private:
  Upstream upstream_;
  bool done_{false};
};

/** @brief Rust `Iterator::zip()`. See `iterator_adaptor::zip()`. */
template <typename A, typename B>
class zip_iterator
    : public iterator_adaptor<zip_iterator<A, B>, std::pair<typename A::item_type, typename B::item_type>> {
public:
  using item_type = std::pair<typename A::item_type, typename B::item_type>;

  zip_iterator(A a, B b) noexcept : a_(std::move(a)), b_(std::move(b)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (done_)
      return nullopt;
    auto a_item = a_.next();
    if (!a_item) {
      done_ = true;
      return nullopt;
    }
    auto b_item = b_.next();
    if (!b_item) {
      done_ = true;
      return nullopt;
    }
    return item_type(std::move(*a_item), std::move(*b_item));
  }

private:
  A a_;
  B b_;
  bool done_{false};
};

/** @brief Rust `Iterator::map()`. See `iterator_adaptor::map()`. */
template <typename Upstream, typename F>
class map_iterator
    : public iterator_adaptor<map_iterator<Upstream, F>, std::decay_t<decltype(std::declval<F &>()(detail::forward_item(
                                                             std::declval<typename Upstream::item_type &>())))>> {
public:
  using item_type =
      std::decay_t<decltype(std::declval<F &>()(detail::forward_item(std::declval<typename Upstream::item_type &>())))>;

  map_iterator(Upstream upstream, F f) noexcept : upstream_(std::move(upstream)), f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    auto item = upstream_.next();
    if (!item)
      return nullopt;
    return item_type(f_(detail::forward_item(*item)));
  }

  template <typename U = Upstream, typename = std::enable_if_t<is_double_ended_v<U>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    auto item = upstream_.next_back();
    if (!item) {
      return nullopt;
    }
    return item_type(f_(detail::forward_item(*item)));
  }

private:
  Upstream upstream_;
  F f_;
};

/** @brief Rust `Iterator::filter()`. See `iterator_adaptor::filter()`. */
template <typename Upstream, typename F>
class filter_iterator : public iterator_adaptor<filter_iterator<Upstream, F>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  filter_iterator(Upstream upstream, F pred) noexcept : upstream_(std::move(upstream)), pred_(std::move(pred)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    for (;;) {
      auto item = upstream_.next();
      if (!item)
        return nullopt;
      if (pred_(detail::unwrap_item(*item)))
        return item;
    }
  }

  template <typename U = Upstream, typename = std::enable_if_t<is_double_ended_v<U>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    for (;;) {
      auto item = upstream_.next_back();
      if (!item) {
        return nullopt;
      }
      if (pred_(detail::unwrap_item(*item))) {
        return item;
      }
    }
  }

private:
  Upstream upstream_;
  F pred_;
};

/** @brief Rust `Iterator::enumerate()`. See `iterator_adaptor::enumerate()`. */
template <typename Upstream>
class enumerate_iterator
    : public iterator_adaptor<enumerate_iterator<Upstream>, std::pair<std::size_t, typename Upstream::item_type>> {
public:
  using item_type = std::pair<std::size_t, typename Upstream::item_type>;

  explicit enumerate_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    auto item = upstream_.next();
    if (!item)
      return nullopt;
    item_type result(index_, std::move(*item));
    ++index_;
    return result;
  }

private:
  Upstream upstream_;
  std::size_t index_{0};
};

/** @brief Rust `Iterator::take(n)`. See `iterator_adaptor::take()`. */
template <typename Upstream>
class take_iterator : public iterator_adaptor<take_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  take_iterator(Upstream upstream, std::size_t n) noexcept : upstream_(std::move(upstream)), remaining_(n) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (remaining_ == 0)
      return nullopt;
    auto item = upstream_.next();
    if (!item) {
      remaining_ = 0;
      return nullopt;
    }
    --remaining_;
    return item;
  }

private:
  Upstream upstream_;
  std::size_t remaining_;
};

/** @brief Rust `Iterator::skip(n)`. See `iterator_adaptor::skip()`. */
template <typename Upstream>
class skip_iterator : public iterator_adaptor<skip_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  skip_iterator(Upstream upstream, std::size_t n) noexcept : upstream_(std::move(upstream)), remaining_(n) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!skipped_) {
      skipped_ = true;
      while (remaining_ > 0) {
        --remaining_;
        if (!upstream_.next())
          return nullopt;
      }
    }
    return upstream_.next();
  }

private:
  Upstream upstream_;
  std::size_t remaining_;
  bool skipped_{false};
};

/** @brief Rust `Iterator::chain()`. See `iterator_adaptor::chain()`. */
template <typename A, typename B>
class chain_iterator : public iterator_adaptor<chain_iterator<A, B>, typename A::item_type> {
public:
  static_assert(std::is_same_v<typename A::item_type, typename B::item_type>,
                "chain: both sides must share the same item_type");

  using item_type = typename A::item_type;

  chain_iterator(A a, B b) noexcept : a_(std::move(a)), b_(std::move(b)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!a_done_) {
      auto item = a_.next();
      if (item)
        return item;
      a_done_ = true;
    }
    return b_.next();
  }

  template <typename X = A, typename Y = B, typename = std::enable_if_t<is_double_ended_v<X> && is_double_ended_v<Y>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    if (!b_done_) {
      auto item = b_.next_back();
      if (item) {
        return item;
      }
      b_done_ = true;
    }
    return a_.next_back();
  }

private:
  A a_;
  B b_;
  bool a_done_{false};
  bool b_done_{false};
};

/** @brief Rust `Iterator::peekable()`. See `iterator_adaptor::peekable()`. */
template <typename Upstream>
class peekable_iterator : public iterator_adaptor<peekable_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  explicit peekable_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  /** @brief Rust `Peekable::peek()`: the next item, without consuming it
   * -- calling `.peek()` again (or `.next()`) before any intervening
   * mutation returns the exact same item. Empty once exhausted. */
  [[nodiscard]] const optional<item_type> &peek() & noexcept RELOCO_LIFETIMEBOUND {
    if (!cache_.has_value())
      cache_ = upstream_.next();
    return cache_;
  }

  /** @brief Rust `Peekable::peek_mut()`: the next item, mutably, without consuming it; `nullopt` once exhausted. */
  [[nodiscard]] optional<typename peekable_iterator::value_type &> peek_mut() & noexcept RELOCO_LIFETIMEBOUND {
    using value = typename peekable_iterator::value_type;
    if (!cache_.has_value())
      cache_ = upstream_.next();
    if (!cache_.has_value())
      return optional<value &>();
    return optional<value &>(detail::unwrap_item(*cache_));
  }

  /** @brief Rust `Peekable::next_if()`: consumes and returns the next item if @p pred accepts it; else leaves it. */
  template <typename F> [[nodiscard]] optional<item_type> next_if(F pred) & noexcept {
    if (!cache_.has_value())
      cache_ = upstream_.next();
    if (cache_.has_value() && pred(detail::unwrap_item(*cache_)))
      return cache_.take();
    return nullopt;
  }

  /** @brief Rust `Peekable::next_if_eq()`: `next_if` for an item equal to @p expected. */
  template <typename U> [[nodiscard]] optional<item_type> next_if_eq(const U &expected) & noexcept {
    return next_if([&expected](const auto &item) { return item == expected; });
  }

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (cache_.has_value())
      return cache_.take();
    return upstream_.next();
  }

private:
  Upstream upstream_;
  optional<item_type> cache_{};
};

namespace detail {

// The type `flatten_iterator<Upstream>` iterates *into*: `Upstream`'s own
// (unwrapped) item, stripped of any reference so it can be stored inline
// (see `flatten_iterator::current_` -- the inner container/adaptor must
// stay alive for as long as we're iterating its elements).
template <typename Upstream>
using flatten_inner_t = std::remove_reference_t<decltype(unwrap_item(std::declval<typename Upstream::item_type &>()))>;

// Whether `flatten_iterator<Upstream>` holds each inner range by value (the outer items are values, such as the
// containers a `flat_map` function returns) rather than referring to one that lives elsewhere.
template <typename Upstream>
inline constexpr bool flatten_owns_inner_v = !is_reference_wrapper_v<typename Upstream::item_type>;

template <typename Upstream>
using flatten_element_t = std::remove_reference_t<decltype(*std::declval<flatten_inner_t<Upstream> &>().begin())>;

// Whether the elements live outside the adaptor: the inner range is referred to, or is held by value but is a view (a
// trivially copyable range of elements that are not trivially copyable, such as `span<std::string>`, cannot own them).
template <typename Upstream>
inline constexpr bool flatten_yields_references_v =
    !flatten_owns_inner_v<Upstream> || (std::is_trivially_copyable_v<flatten_inner_t<Upstream>> &&
                                        !std::is_trivially_copyable_v<std::remove_cv_t<flatten_element_t<Upstream>>>);

// An inner range the adaptor owns is destroyed when it moves on to the next one, so its elements are handed out by
// value (Rust's `IntoIter`); elements that live elsewhere are handed out by reference.
template <typename Upstream>
using flatten_item_t =
    std::conditional_t<flatten_yields_references_v<Upstream>, std::reference_wrapper<flatten_element_t<Upstream>>,
                       std::remove_cv_t<flatten_element_t<Upstream>>>;

} // namespace detail

/** @brief Rust `Iterator::flatten()`. See `iterator_adaptor::flatten()`. */
template <typename Upstream>
class flatten_iterator : public iterator_adaptor<flatten_iterator<Upstream>, detail::flatten_item_t<Upstream>> {
public:
  using inner_type = detail::flatten_inner_t<Upstream>;
  using item_type = detail::flatten_item_t<Upstream>;

  explicit flatten_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  // inner_it_ and inner_end_ point into current_ (Rust would need Pin): a copy or a move points them into its own
  // current_ again, at the same position.
  flatten_iterator(const flatten_iterator &other) noexcept(std::is_nothrow_copy_constructible_v<Upstream> &&
                                                           std::is_nothrow_copy_constructible_v<inner_item_type>)
      : upstream_(other.upstream_), current_(other.current_), consumed_(other.consumed_) {
    reseat();
  }
  flatten_iterator(flatten_iterator &&other) noexcept
      : upstream_(std::move(other.upstream_)), current_(std::move(other.current_)), consumed_(other.consumed_) {
    reseat();
  }
  flatten_iterator &
  operator=(const flatten_iterator &other) noexcept(std::is_nothrow_copy_assignable_v<Upstream> &&
                                                    std::is_nothrow_copy_constructible_v<inner_item_type>) {
    if (this != &other) {
      upstream_ = other.upstream_;
      current_ = other.current_;
      consumed_ = other.consumed_;
      reseat();
    }
    return *this;
  }
  flatten_iterator &operator=(flatten_iterator &&other) noexcept {
    if (this != &other) {
      upstream_ = std::move(other.upstream_);
      current_ = std::move(other.current_);
      consumed_ = other.consumed_;
      reseat();
    }
    return *this;
  }
  ~flatten_iterator() = default;

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    for (;;) {
      if (current_.has_value()) {
        if (inner_it_ != inner_end_) {
          optional<item_type> item = take_current();
          RELOCO_UNSAFE("inner_it_ != inner_end_ (checked above), and both iterate the inner range current_ holds") {
            ++inner_it_;
          }
          ++consumed_;
          return item;
        }
        current_.reset();
      }
      auto outer_item = upstream_.next();
      if (!outer_item)
        return nullopt;
      current_ = std::move(outer_item);
      consumed_ = 0;
      reseat();
    }
  }

private:
  using inner_item_type = typename Upstream::item_type;

  // Points inner_it_ and inner_end_ into current_, consumed_ elements in.
  void reseat() noexcept {
    if (!current_.has_value())
      return;
    RELOCO_UNSAFE("self-referential: the iterators point into current_, and every copy, move and refill of current_ "
                  "reseats them; consumed_ never passes the inner range's size, as next_impl steps only before its "
                  "end") {
      inner_it_ = detail::unwrap_item(*current_).begin();
      inner_end_ = detail::unwrap_item(*current_).end();
      for (std::size_t i = 0; i < consumed_; ++i)
        ++inner_it_;
    }
  }

  // The element under `inner_it_`. One of an owned inner range is moved out (that range is destroyed when the adaptor
  // moves on); a trivially copyable owned range (an array of scalars) is copied from.
  optional<item_type> take_current() noexcept {
    if constexpr (detail::flatten_yields_references_v<Upstream> || std::is_trivially_copyable_v<inner_type>) {
      RELOCO_UNSAFE(
          "callers check inner_it_ != inner_end_, so inner_it_ is on an element of the inner range current_ holds") {
        return item_type(*inner_it_);
      }
    } else {
      static_assert(std::is_nothrow_move_constructible_v<item_type>,
                    "flatten: elements of a range held by value are moved out and must be nothrow-movable");
      RELOCO_UNSAFE("callers check inner_it_ != inner_end_, so inner_it_ is on an element of the inner range current_ "
                    "holds; it is moved from once, then stepped past") {
        return item_type(std::move(*inner_it_));
      }
    }
  }

  Upstream upstream_;
  optional<inner_item_type> current_{};
  std::size_t consumed_ = 0; // elements of current_ handed out
  decltype(std::declval<inner_type &>().begin()) inner_it_{};
  decltype(std::declval<inner_type &>().end()) inner_end_{};
};

/** @brief Rust `Iterator::step_by()`. See `iterator_adaptor::step_by()`. */
template <typename Upstream>
class step_by_iterator : public iterator_adaptor<step_by_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  step_by_iterator(Upstream upstream, std::size_t step) noexcept : upstream_(std::move(upstream)), step_(step) {
    RELOCO_ASSERT(step > 0, "step_by: step must be > 0");
  }

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (first_) {
      first_ = false;
      return upstream_.next();
    }
    for (std::size_t i = 1; i < step_; ++i)
      if (!upstream_.next())
        return nullopt;
    return upstream_.next();
  }

private:
  Upstream upstream_;
  std::size_t step_;
  bool first_{true};
};

/** @brief itertools `Itertools::dedup()`. See `iterator_adaptor::dedup()`. */
template <typename Upstream>
class dedup_iterator : public iterator_adaptor<dedup_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  explicit dedup_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    for (;;) {
      auto item = upstream_.next();
      if (!item)
        return nullopt;
      const bool is_dup = previous_.has_value() && detail::unwrap_item(*previous_) == detail::unwrap_item(*item);
      previous_ = item;
      if (!is_dup)
        return item;
    }
  }

private:
  Upstream upstream_;
  optional<item_type> previous_{};
};

/** @brief itertools `Itertools::intersperse()`. See
 * `iterator_adaptor::intersperse()`. */
template <typename Upstream>
class intersperse_iterator : public iterator_adaptor<intersperse_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;
  using value_type = std::remove_reference_t<decltype(detail::unwrap_item(std::declval<item_type &>()))>;

  intersperse_iterator(Upstream upstream, value_type separator) noexcept
      : upstream_(std::move(upstream)), separator_(std::move(separator)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!started_) {
      started_ = true;
      pending_ = upstream_.next();
      if (!pending_)
        return nullopt;
    }
    if (emit_separator_next_) {
      emit_separator_next_ = false;
      return item_type(separator_);
    }
    if (!pending_)
      return nullopt;
    optional<item_type> result = pending_.take();
    pending_ = upstream_.next();
    if (pending_)
      emit_separator_next_ = true;
    return result;
  }

private:
  Upstream upstream_;
  value_type separator_;
  optional<item_type> pending_{};
  bool started_{false};
  bool emit_separator_next_{false};
};

/** @brief Rust slice `windows(N)` equivalent. See
 * `iterator_adaptor::windows()`. */
template <typename Upstream, std::size_t N>
class windows_iterator : public iterator_adaptor<windows_iterator<Upstream, N>,
                                                 reloco::array<std::remove_reference_t<decltype(detail::unwrap_item(
                                                                   std::declval<typename Upstream::item_type &>()))>,
                                                               N>> {
public:
  static_assert(N > 0, "windows<N>: N must be > 0");

  using value_type =
      std::remove_reference_t<decltype(detail::unwrap_item(std::declval<typename Upstream::item_type &>()))>;
  using item_type = reloco::array<value_type, N>;

  explicit windows_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!filled_) {
      for (std::size_t i = 0; i < N; ++i) {
        auto item = upstream_.next();
        if (!item)
          return nullopt;
        buffer_.data_[i] = detail::unwrap_item(*item);
      }
      filled_ = true;
      return item_type(buffer_);
    }
    auto item = upstream_.next();
    if (!item)
      return nullopt;

    for (std::size_t i = 0; i + 1 < N; ++i)
      buffer_.data_[i] = std::move(buffer_.data_[i + 1]);
    buffer_.data_[N - 1] = detail::unwrap_item(*item);

    return item_type(buffer_);
  }

private:
  Upstream upstream_;
  reloco::array<value_type, N> buffer_{};
  bool filled_{false};
};

/** @brief itertools `Itertools::merge()`. See `iterator_adaptor::merge()`. */
template <typename A, typename B>
class merge_iterator : public iterator_adaptor<merge_iterator<A, B>, typename A::item_type> {
public:
  static_assert(std::is_same_v<typename A::item_type, typename B::item_type>,
                "merge: both sides must share the same item_type");

  using item_type = typename A::item_type;

  merge_iterator(A a, B b) noexcept : a_(std::move(a)), b_(std::move(b)), a_item_(a_.next()), b_item_(b_.next()) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!a_item_ && !b_item_)
      return nullopt;
    if (!b_item_ || (a_item_ && !(detail::unwrap_item(*b_item_) < detail::unwrap_item(*a_item_)))) {
      optional<item_type> result = a_item_.take();
      a_item_ = a_.next();
      return result;
    }
    optional<item_type> result = b_item_.take();
    b_item_ = b_.next();
    return result;
  }

private:
  A a_;
  B b_;
  optional<item_type> a_item_;
  optional<item_type> b_item_;
};

/**
 * @brief Rust `std::iter::from_fn()` equivalent: a source iterator that
 * calls @p f (a `FnMut() -> optional<Item>` in Rust terms) on every
 * `next()`, forwarding its result directly -- for a "generating" iterator
 * that needs no more state than a capturing lambda already gives it, this
 * is the escape hatch that avoids hand-writing a whole `next_impl()`
 * class. See `from_fn()` below for the usual entry point.
 */
template <typename F>
class from_fn_iterator
    : public iterator_adaptor<from_fn_iterator<F>, typename decltype(std::declval<F &>()())::value_type> {
public:
  using item_type = typename decltype(std::declval<F &>()())::value_type;

  explicit from_fn_iterator(F f) noexcept : f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept { return f_(); }

private:
  F f_;
};

/**
 * @brief Rust `std::iter::from_fn()`: builds a source iterator directly
 * out of a callable `optional<Item> f()` -- @p f is called once per
 * `next()`, and its result is forwarded as-is (so @p f itself decides
 * when the sequence ends, by returning an empty `optional`).
 *
 * ```cpp
 * int n = 0;
 * auto counter = reloco::from_fn([n]() mutable -> reloco::optional<int> {
 *   if (n >= 5)
 *     return reloco::nullopt;
 *   return n++;
 * });
 * // counter.count() == 5, yielding 0, 1, 2, 3, 4.
 * ```
 */
template <typename F> [[nodiscard]] auto from_fn(F f) noexcept { return from_fn_iterator<F>(std::move(f)); }

/**
 * @brief Rust `std::iter::once()` (named `once_item` to avoid clashing with `reloco::once`): a source iterator
 * yielding exactly one item (a move of @p value), then stopping.
 */
template <typename T> class once_iterator : public iterator_adaptor<once_iterator<T>, T> {
public:
  using item_type = T;

  explicit once_iterator(T value) noexcept : value_(std::move(value)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!has_value_)
      return nullopt;
    has_value_ = false;
    RELOCO_UNSAFE("has_value_ is cleared above, so value_ is never read again (Rust's Once takes an Option)") {
      return optional<item_type>(std::move(value_));
    }
  }

private:
  T value_;
  bool has_value_{true};
};

/** @copydoc once_iterator */
template <typename T> [[nodiscard]] once_iterator<std::decay_t<T>> once_item(T value) noexcept {
  return once_iterator<std::decay_t<T>>(std::move(value));
}

/**
 * @brief Rust `std::iter::repeat()`: an infinite source iterator that
 * yields an endless stream of copies of @p value. `T` must be copyable.
 * Never exhausts on its own -- always combine with `.take(n)` (or another
 * adaptor that stops early, like `.zip()` against a finite iterator), or
 * a terminal operation such as `.count()`/`.for_each()` will loop forever.
 */
template <typename T> class repeat_iterator : public iterator_adaptor<repeat_iterator<T>, T> {
public:
  using item_type = T;

  explicit repeat_iterator(T value) noexcept : value_(std::move(value)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept { return optional<item_type>(value_); }

private:
  T value_;
};

/** @copydoc repeat_iterator */
template <typename T> [[nodiscard]] repeat_iterator<std::decay_t<T>> repeat(T value) noexcept {
  return repeat_iterator<std::decay_t<T>>(std::move(value));
}

/**
 * @brief Rust `std::iter::successors()`: a source iterator seeded with
 * @p first; each subsequent item is computed by calling @p f with a
 * reference to the previous one (a `FnMut(&Item) -> optional<Item>` in
 * Rust terms). Stops as soon as @p first is empty, or @p f returns empty.
 *
 * ```cpp
 * // Powers of two while doubling stays <= 64: 1, 2, 4, 8, 16, 32, 64.
 * auto powers = reloco::successors(reloco::optional<int>(1), [](int &prev) {
 *   return prev <= 32 ? reloco::optional<int>(prev * 2) : reloco::nullopt;
 * });
 * ```
 */
template <typename T, typename F> class successors_iterator : public iterator_adaptor<successors_iterator<T, F>, T> {
public:
  using item_type = T;

  successors_iterator(optional<T> first, F f) noexcept : current_(std::move(first)), f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (!current_)
      return nullopt;
    optional<item_type> result = std::move(current_);
    current_ = f_(*result);
    return result;
  }

private:
  optional<T> current_;
  F f_;
};

/** @copydoc successors_iterator */
template <typename T, typename F> [[nodiscard]] successors_iterator<T, F> successors(optional<T> first, F f) noexcept {
  return successors_iterator<T, F>(std::move(first), std::move(f));
}

/**
 * @brief Rust `std::iter::empty()`: a source iterator that is always
 * immediately exhausted. Useful as a neutral placeholder wherever a
 * concrete iterator type is required (`.chain(empty<T>())`, generic code,
 * etc.).
 */
template <typename T> class empty_iterator : public iterator_adaptor<empty_iterator<T>, T> {
public:
  using item_type = T;

  [[nodiscard]] optional<item_type> next_impl() noexcept { return nullopt; }
};

/** @copydoc empty_iterator */
template <typename T> [[nodiscard]] empty_iterator<T> empty() noexcept { return empty_iterator<T>(); }

/** @brief Rust `Iterator::rev()`. See `iterator_adaptor::rev()`. */
template <typename Upstream>
class rev_iterator : public iterator_adaptor<rev_iterator<Upstream>, typename Upstream::item_type> {
public:
  static_assert(is_double_ended_v<Upstream>, "rev: the iterator must be double-ended (provide next_back_impl)");

  using item_type = typename Upstream::item_type;

  explicit rev_iterator(Upstream upstream) noexcept : upstream_(std::move(upstream)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept { return upstream_.next_back(); }
  [[nodiscard]] optional<item_type> next_back_impl() noexcept { return upstream_.next(); }

private:
  Upstream upstream_;
};

/** @brief Rust `Iterator::take_while()`. See `iterator_adaptor::take_while()`. */
template <typename Upstream, typename F>
class take_while_iterator : public iterator_adaptor<take_while_iterator<Upstream, F>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  take_while_iterator(Upstream upstream, F pred) noexcept : upstream_(std::move(upstream)), pred_(std::move(pred)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (done_) {
      return nullopt;
    }
    auto item = upstream_.next();
    if (!item || !pred_(detail::unwrap_item(*item))) {
      done_ = true;
      return nullopt;
    }
    return item;
  }

private:
  Upstream upstream_;
  F pred_;
  bool done_{false};
};

/** @brief Rust `Iterator::skip_while()`. See `iterator_adaptor::skip_while()`. */
template <typename Upstream, typename F>
class skip_while_iterator : public iterator_adaptor<skip_while_iterator<Upstream, F>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  skip_while_iterator(Upstream upstream, F pred) noexcept : upstream_(std::move(upstream)), pred_(std::move(pred)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    auto item = upstream_.next();
    while (skipping_ && item && pred_(detail::unwrap_item(*item))) {
      item = upstream_.next();
    }
    skipping_ = false;
    return item;
  }

private:
  Upstream upstream_;
  F pred_;
  bool skipping_{true};
};

/** @brief Rust `Iterator::map_while()`. See `iterator_adaptor::map_while()`. */
template <typename Upstream, typename F>
class map_while_iterator : public iterator_adaptor<map_while_iterator<Upstream, F>,
                                                   typename detail::mapped_option_t<Upstream, F>::value_type> {
public:
  using item_type = typename detail::mapped_option_t<Upstream, F>::value_type;

  map_while_iterator(Upstream upstream, F f) noexcept : upstream_(std::move(upstream)), f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (done_) {
      return nullopt;
    }
    auto item = upstream_.next();
    if (!item) {
      done_ = true;
      return nullopt;
    }
    auto mapped = f_(detail::forward_item(*item));
    if (!mapped) {
      done_ = true;
    }
    return mapped;
  }

private:
  Upstream upstream_;
  F f_;
  bool done_{false};
};

/** @brief Rust `Iterator::filter_map()`. See `iterator_adaptor::filter_map()`. */
template <typename Upstream, typename F>
class filter_map_iterator : public iterator_adaptor<filter_map_iterator<Upstream, F>,
                                                    typename detail::mapped_option_t<Upstream, F>::value_type> {
public:
  using item_type = typename detail::mapped_option_t<Upstream, F>::value_type;

  filter_map_iterator(Upstream upstream, F f) noexcept : upstream_(std::move(upstream)), f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    for (;;) {
      auto item = upstream_.next();
      if (!item) {
        return nullopt;
      }
      auto mapped = f_(detail::forward_item(*item));
      if (mapped) {
        return mapped;
      }
    }
  }

private:
  Upstream upstream_;
  F f_;
};

/** @brief Rust `Iterator::cycle()`. See `iterator_adaptor::cycle()`. */
template <typename Upstream>
class cycle_iterator : public iterator_adaptor<cycle_iterator<Upstream>, typename Upstream::item_type> {
public:
  static_assert(std::is_copy_constructible_v<Upstream> && std::is_copy_assignable_v<Upstream>,
                "cycle: the iterator must be copyable so it can restart");

  using item_type = typename Upstream::item_type;

  explicit cycle_iterator(Upstream upstream) noexcept : original_(upstream), current_(std::move(upstream)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    auto item = current_.next();
    if (item) {
      produced_ = true;
      return item;
    }
    if (!produced_) {
      return nullopt;
    }
    current_ = original_;
    return current_.next();
  }

private:
  Upstream original_;
  Upstream current_;
  bool produced_{false};
};

template <typename Derived, typename Item> fuse_iterator<Derived> iterator_adaptor<Derived, Item>::fuse() noexcept {
  return fuse_iterator<Derived>(std::move(derived()));
}

template <typename Derived, typename Item>
template <typename Other>
zip_iterator<Derived, Other> iterator_adaptor<Derived, Item>::zip(Other other) noexcept {
  return zip_iterator<Derived, Other>(std::move(derived()), std::move(other));
}

template <typename Derived, typename Item>
template <typename F>
map_iterator<Derived, F> iterator_adaptor<Derived, Item>::map(F f) noexcept {
  return map_iterator<Derived, F>(std::move(derived()), std::move(f));
}

template <typename Derived, typename Item>
template <typename F>
filter_iterator<Derived, F> iterator_adaptor<Derived, Item>::filter(F pred) noexcept {
  return filter_iterator<Derived, F>(std::move(derived()), std::move(pred));
}

template <typename Derived, typename Item>
enumerate_iterator<Derived> iterator_adaptor<Derived, Item>::enumerate() noexcept {
  return enumerate_iterator<Derived>(std::move(derived()));
}

template <typename Derived, typename Item>
take_iterator<Derived> iterator_adaptor<Derived, Item>::take(std::size_t n) noexcept {
  return take_iterator<Derived>(std::move(derived()), n);
}

template <typename Derived, typename Item>
skip_iterator<Derived> iterator_adaptor<Derived, Item>::skip(std::size_t n) noexcept {
  return skip_iterator<Derived>(std::move(derived()), n);
}

template <typename Derived, typename Item>
template <typename Other>
chain_iterator<Derived, Other> iterator_adaptor<Derived, Item>::chain(Other other) noexcept {
  return chain_iterator<Derived, Other>(std::move(derived()), std::move(other));
}

template <typename Derived, typename Item>
peekable_iterator<Derived> iterator_adaptor<Derived, Item>::peekable() noexcept {
  return peekable_iterator<Derived>(std::move(derived()));
}

template <typename Derived, typename Item>
flatten_iterator<Derived> iterator_adaptor<Derived, Item>::flatten() noexcept {
  return flatten_iterator<Derived>(std::move(derived()));
}

template <typename Derived, typename Item>
template <typename F>
auto iterator_adaptor<Derived, Item>::flat_map(F f) noexcept {
  return map(std::move(f)).flatten();
}

template <typename Derived, typename Item>
step_by_iterator<Derived> iterator_adaptor<Derived, Item>::step_by(std::size_t n) noexcept {
  return step_by_iterator<Derived>(std::move(derived()), n);
}

template <typename Derived, typename Item> dedup_iterator<Derived> iterator_adaptor<Derived, Item>::dedup() noexcept {
  return dedup_iterator<Derived>(std::move(derived()));
}

template <typename Derived, typename Item>
intersperse_iterator<Derived> iterator_adaptor<Derived, Item>::intersperse(value_type separator) noexcept {
  return intersperse_iterator<Derived>(std::move(derived()), std::move(separator));
}

template <typename Derived, typename Item>
template <std::size_t N>
windows_iterator<Derived, N> iterator_adaptor<Derived, Item>::windows() noexcept {
  return windows_iterator<Derived, N>(std::move(derived()));
}

template <typename Derived, typename Item>
template <typename Other>
merge_iterator<Derived, Other> iterator_adaptor<Derived, Item>::merge(Other other) noexcept {
  return merge_iterator<Derived, Other>(std::move(derived()), std::move(other));
}

template <typename Derived, typename Item> rev_iterator<Derived> iterator_adaptor<Derived, Item>::rev() noexcept {
  return rev_iterator<Derived>(std::move(derived()));
}

template <typename Derived, typename Item>
template <typename F>
take_while_iterator<Derived, F> iterator_adaptor<Derived, Item>::take_while(F pred) noexcept {
  return take_while_iterator<Derived, F>(std::move(derived()), std::move(pred));
}

template <typename Derived, typename Item>
template <typename F>
skip_while_iterator<Derived, F> iterator_adaptor<Derived, Item>::skip_while(F pred) noexcept {
  return skip_while_iterator<Derived, F>(std::move(derived()), std::move(pred));
}

template <typename Derived, typename Item>
template <typename F>
map_while_iterator<Derived, F> iterator_adaptor<Derived, Item>::map_while(F f) noexcept {
  return map_while_iterator<Derived, F>(std::move(derived()), std::move(f));
}

template <typename Derived, typename Item>
template <typename F>
filter_map_iterator<Derived, F> iterator_adaptor<Derived, Item>::filter_map(F f) noexcept {
  return filter_map_iterator<Derived, F>(std::move(derived()), std::move(f));
}

template <typename Derived, typename Item> cycle_iterator<Derived> iterator_adaptor<Derived, Item>::cycle() noexcept {
  return cycle_iterator<Derived>(std::move(derived()));
}

namespace detail {
template <typename Upstream, typename State, typename F>
using scan_option_t = std::decay_t<decltype(std::declval<F &>()(
    std::declval<State &>(), forward_item(std::declval<typename Upstream::item_type &>())))>;
} // namespace detail

/** @brief Rust `Iterator::scan()`. See `iterator_adaptor::scan()`. */
template <typename Upstream, typename State, typename F>
class scan_iterator : public iterator_adaptor<scan_iterator<Upstream, State, F>,
                                              typename detail::scan_option_t<Upstream, State, F>::value_type> {
public:
  using item_type = typename detail::scan_option_t<Upstream, State, F>::value_type;

  scan_iterator(Upstream upstream, State state, F f) noexcept
      : upstream_(std::move(upstream)), state_(std::move(state)), f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    if (done_) {
      return nullopt;
    }
    auto item = upstream_.next();
    if (!item) {
      done_ = true;
      return nullopt;
    }
    auto produced = f_(state_, detail::forward_item(*item));
    if (!produced) {
      done_ = true;
    }
    return produced;
  }

private:
  Upstream upstream_;
  State state_;
  F f_;
  bool done_{false};
};

/** @brief Rust `Iterator::inspect()`. See `iterator_adaptor::inspect()`. */
template <typename Upstream, typename F>
class inspect_iterator : public iterator_adaptor<inspect_iterator<Upstream, F>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  inspect_iterator(Upstream upstream, F f) noexcept : upstream_(std::move(upstream)), f_(std::move(f)) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept {
    auto item = upstream_.next();
    if (item) {
      f_(std::as_const(detail::unwrap_item(*item)));
    }
    return item;
  }

  template <typename U = Upstream, typename = std::enable_if_t<is_double_ended_v<U>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    auto item = upstream_.next_back();
    if (item) {
      f_(std::as_const(detail::unwrap_item(*item)));
    }
    return item;
  }

private:
  Upstream upstream_;
  F f_;
};

/** @brief Rust `Iterator::by_ref()`. See `iterator_adaptor::by_ref()`. */
template <typename Upstream>
class RELOCO_POINTER by_ref_iterator
    : public iterator_adaptor<by_ref_iterator<Upstream>, typename Upstream::item_type> {
public:
  using item_type = typename Upstream::item_type;

  explicit by_ref_iterator(Upstream &upstream RELOCO_LIFETIMEBOUND) noexcept : upstream_(upstream) {}

  [[nodiscard]] optional<item_type> next_impl() noexcept { return upstream_.next(); }

  template <typename U = Upstream, typename = std::enable_if_t<is_double_ended_v<U>>>
  [[nodiscard]] optional<item_type> next_back_impl() noexcept {
    return upstream_.next_back();
  }

private:
  Upstream &upstream_;
};

template <typename Derived, typename Item>
template <typename State, typename F>
scan_iterator<Derived, State, F> iterator_adaptor<Derived, Item>::scan(State initial, F f) noexcept {
  return scan_iterator<Derived, State, F>(std::move(derived()), std::move(initial), std::move(f));
}

template <typename Derived, typename Item>
template <typename F>
inspect_iterator<Derived, F> iterator_adaptor<Derived, Item>::inspect(F f) noexcept {
  return inspect_iterator<Derived, F>(std::move(derived()), std::move(f));
}

template <typename Derived, typename Item>
by_ref_iterator<Derived> iterator_adaptor<Derived, Item>::by_ref() & noexcept {
  return by_ref_iterator<Derived>(derived());
}

template <typename T> class iota_iterator : public iterator_adaptor<iota_iterator<T>, T> {
public:
  using item_type = T;

  /**
   * @brief Constructs a bounded iota iterator [start, end)
   */
  constexpr iota_iterator(T start, T end) noexcept : m_current(start), m_end(end) {}

  /**
   * @brief Generates the next value in the sequence.
   */
  [[nodiscard]] constexpr optional<T> next_impl() noexcept {
    if (m_current < m_end) {
      return optional<T>(m_current++); // Return the current value, then increment
    }
    return optional<T>(); // Sequence exhausted
  }

  /** @brief Takes the largest remaining value (iota is double-ended). */
  [[nodiscard]] constexpr optional<T> next_back_impl() noexcept {
    if (m_current < m_end) {
      --m_end;
      return optional<T>(m_end);
    }
    return optional<T>();
  }

private:
  T m_current;
  T m_end;
};

/**
 * @brief Generates a stream of values from `start` up to (but excluding) `end`.
 *
 * @param start The first value in the sequence.
 * @param end The exclusive upper bound.
 * @return A zero-allocation CRTP pipeline generator.
 */
template <typename T> [[nodiscard]] constexpr iota_iterator<T> iota(T start, T end) noexcept {
  static_assert(std::is_integral_v<T>, "reloco::iota requires an integral type");
  return iota_iterator<T>{start, end};
}

/** @brief Rust `FromIterator::from_iter`: builds `Container` from an iterator; same as `it.collect<Container>()`. */
template <typename Container, typename It> [[nodiscard]] result<Container> from_iter(It it) noexcept {
  return it.template collect<Container>();
}

template <typename T> auto array<T, 0>::iter() & noexcept { return reloco::iter(*this); }
template <typename T> auto array<T, 0>::iter() const & noexcept { return reloco::iter(*this); }

template <typename T, std::size_t N> auto array<T, N>::iter() & noexcept { return reloco::iter(*this); }
template <typename T, std::size_t N> auto array<T, N>::iter() const & noexcept { return reloco::iter(*this); }

} // namespace reloco
