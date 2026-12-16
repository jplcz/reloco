// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Rule B10: an item that refers into the iterator producing it (its buffer, or the inner range it holds) is a borrow
// of the iterator: the next call to next() mutates the iterator, so the previous item may not be used after it.
//
// Rust:      lending iterators: fn next<'a>(&'a mut self) -> Option<Self::Item<'a>>.
// Prevents:  reading an item after the iterator reallocated or replaced the storage it refers into.
// Derived:   from next()'s body: whether the returned item refers into the iterator's own members.

#include "rules.hpp"

#include <reloco/lifetime.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using rules::sink;

// case: good lending_iterator_types
// Defining a lending iterator is allowed (Rust: fn next(&mut self) -> Option<&str>); A1 asks for the hint.
namespace b10 {
struct line_reader {
  std::string buf_;
  int n_ = 0;
  std::optional<std::string_view> next() noexcept RELOCO_LIFETIMEBOUND {
    ++n_;
    buf_.assign(static_cast<std::size_t>(40 * n_), 'x');
    return std::string_view(buf_);
  }
};
struct line_reader_owned {
  std::string buf_;
  int n_ = 0;
  std::optional<std::string> next() noexcept {
    ++n_;
    buf_.assign(static_cast<std::size_t>(40 * n_), 'x');
    return buf_;
  }
};
} // namespace b10
namespace b10_chunks {
struct RELOCO_OWNER chunk_walk { // owns the inner range its iterators point into
  int left_ = 3;
  std::optional<std::vector<std::string>> current_;
  std::vector<std::string>::iterator it_{}, end_{};
  std::optional<std::reference_wrapper<std::string>> next() noexcept RELOCO_LIFETIMEBOUND {
    for (;;) {
      if (current_ && it_ != end_)
        return std::ref(*it_++);
      if (left_-- == 0)
        return std::nullopt;
      current_.emplace();
      current_->emplace_back(40, static_cast<char>('a' + left_));
      current_->emplace_back(40, static_cast<char>('A' + left_));
      it_ = current_->begin();
      end_ = current_->end();
    }
  }
};
} // namespace b10_chunks

// case: bad item_used_after_next run
void bad_item_used_after_next() {
  b10::line_reader r;
  auto first = r.next();
  auto second = r.next(); // expect: reloco-lending-iterator|reloco-borrow-check
  sink(first->front() + second->front());
}

// case: good item_used_before_next run
void good_item_used_before_next() {
  b10::line_reader r;
  auto first = r.next();
  sink(first->front());
  auto second = r.next();
  sink(second->front());
}

// case: good owned_items run
void good_owned_items() {
  b10::line_reader_owned r;
  auto first = r.next();
  auto second = r.next();
  sink(first->front() + second->front());
}

// case: bad item_into_replaced_inner_range run
void bad_item_into_replaced_inner_range() {
  b10_chunks::chunk_walk w;
  auto first = w.next();
  auto second = w.next(); // expect: reloco-lending-iterator|reloco-borrow-check
  auto third = w.next(); // expect: reloco-lending-iterator|reloco-borrow-check
  sink(static_cast<long>(first->get().size() + second->get().size() + third->get().size()));
}
