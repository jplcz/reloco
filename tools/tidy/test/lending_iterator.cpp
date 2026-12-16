// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// checks: reloco-lending-iterator
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The old flatten over owned inner ranges: the item refers into `current_`, which the next step replaces.
template <typename Outer> struct owning_flatten {
  using inner = typename Outer::value_type;
  using item_type = std::reference_wrapper<typename inner::value_type>;
  const Outer *outer = nullptr;
  std::size_t at = 0;
  std::optional<inner> current_;
  typename inner::iterator it_{}, end_{};

  std::optional<item_type> next_impl() noexcept {
    for (;;) {
      if (current_ && it_ != end_) {
        item_type ref(*it_);
        ++it_;
        return ref;  // expect: reloco-lending-iterator
      }
      if (at == outer->size())
        return std::nullopt;
      current_ = (*outer)[at++];
      it_ = current_->begin();
      end_ = current_->end();
    }
  }
};

// The same walk over ranges that live elsewhere: the item refers to the outer container's elements.
template <typename Outer> struct borrowing_flatten {
  using inner = typename Outer::value_type;
  using item_type = std::reference_wrapper<const typename inner::value_type>;
  const Outer *outer = nullptr;
  std::size_t at = 0;
  std::optional<std::reference_wrapper<const inner>> current_;
  typename inner::const_iterator it_{}, end_{};

  std::optional<item_type> next_impl() noexcept {
    for (;;) {
      if (current_ && it_ != end_) {
        item_type ref(*it_);
        ++it_;
        return ref;
      }
      if (at == outer->size())
        return std::nullopt;
      current_ = std::cref((*outer)[at++]);
      it_ = current_->get().begin();
      end_ = current_->get().end();
    }
  }
};

// A line reader that hands out its own buffer.
struct line_reader {
  std::string buf_;
  int left = 3;
  std::optional<std::reference_wrapper<const std::string>> next() noexcept {
    if (left-- == 0)
      return std::nullopt;
    buf_.assign(5, 'x');
    return std::cref(buf_);  // expect: reloco-lending-iterator
  }
  // The same reader handing out copies.
  std::optional<std::string> next_owned() noexcept { return buf_; }
};

// An iterator over a vector it refers to (a pointer member set from outside): items live in that vector.
struct vector_walk {
  std::vector<int> *v = nullptr;
  std::size_t i = 0;
  std::optional<std::reference_wrapper<int>> next() noexcept {
    if (i == v->size())
      return std::nullopt;
    return std::ref((*v)[i++]);
  }
};

// A pointer member set to point into the iterator's own array.
struct ring_walk {
  int slots_[4] = {};
  int *cur_ = nullptr;
  int steps = 0;
  ring_walk() noexcept : cur_(slots_) {}
  std::optional<std::reference_wrapper<int>> next() noexcept {
    if (steps++ == 4)
      return std::nullopt;
    return std::ref(*cur_);  // expect: reloco-lending-iterator
  }
};

// A map adaptor: the item is what the function returns. A view of something the function refers to is fine; a view of
// a string the function holds by copy borrows the adaptor.
template <typename F> struct map_walk {
  std::vector<int> *v = nullptr;
  std::size_t i = 0;
  F f_;
  using item_type = decltype(f_(0));
  std::optional<item_type> next() noexcept {
    if (i == v->size())
      return std::nullopt;
    return item_type(f_((*v)[i++]));  // expect: reloco-lending-iterator
  }
};
template <typename F> map_walk<F> map_over(std::vector<int> &v, F f) { return map_walk<F>{&v, 0, std::move(f)}; }

int maps() {
  std::vector<int> v{0, 1};
  std::vector<std::string> names{"a", "b"};
  std::string label = "x";
  auto by_ref = map_over(v, [&names](int i) -> std::string_view { return names[static_cast<std::size_t>(i)]; });
  auto by_copy = map_over(v, [label](int) -> std::string_view { return label; });
  std::size_t n = 0;
  while (auto x = by_ref.next())
    n += x->size();
  while (auto x = by_copy.next())
    n += x->size();
  return static_cast<int>(n);
}

int use() {
  std::vector<std::vector<int>> vv{{1}, {2, 3}};
  owning_flatten<std::vector<std::vector<int>>> a{&vv};
  borrowing_flatten<std::vector<std::vector<int>>> b{&vv};
  line_reader r;
  std::vector<int> v{1, 2};
  vector_walk w{&v};
  ring_walk g;
  int sum = 0;
  while (auto x = a.next_impl())
    sum += x->get();
  while (auto x = b.next_impl())
    sum += x->get();
  while (auto x = r.next())
    sum += static_cast<int>(x->get().size());
  while (auto x = w.next())
    sum += x->get();
  while (auto x = g.next())
    sum += x->get();
  return sum + static_cast<int>(r.next_owned()->size());
}
