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
struct RELOCO_OWNER chunk_walk { // owns the inner range its items are in
  int left_ = 3;
  std::optional<std::vector<std::string>> current_;
  std::size_t pos_ = 0; // an index, not an iterator: a struct cannot borrow itself (Rust has no such lifetime)
  std::optional<std::reference_wrapper<std::string>> next() noexcept RELOCO_LIFETIMEBOUND {
    for (;;) {
      if (current_ && pos_ < current_.value().size())
        return std::ref(current_.value().at(pos_++));
      if (left_-- == 0)
        return std::nullopt;
      current_.emplace();
      current_.value().emplace_back(40, static_cast<char>('a' + left_));
      current_.value().emplace_back(40, static_cast<char>('A' + left_));
      pos_ = 0;
    }
  }
};
} // namespace b10_chunks

// case: bad item_used_after_next run
void bad_item_used_after_next() {
  b10::line_reader r;
  auto first = r.next();
  auto second = r.next(); // expect: reloco-borrow
  sink(first.value().at(0) + second.value().at(0));
}

// case: good item_used_before_next run
void good_item_used_before_next() {
  b10::line_reader r;
  auto first = r.next();
  sink(first.value().at(0));
  auto second = r.next();
  sink(second.value().at(0));
}

// case: good owned_items run
void good_owned_items() {
  b10::line_reader_owned r;
  auto first = r.next();
  auto second = r.next();
  sink(first.value().at(0) + second.value().at(0));
}

// case: bad item_into_replaced_inner_range run
void bad_item_into_replaced_inner_range() {
  b10_chunks::chunk_walk w;
  auto first = w.next();
  auto second = w.next(); // expect: reloco-borrow
  auto third = w.next(); // expect: reloco-borrow
  sink(static_cast<long>(first.value().get().size() + second.value().get().size() + third.value().get().size()));
}
