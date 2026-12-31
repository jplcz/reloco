// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file text_diff.hpp
 * @brief What is different between two texts: the fewest lines (or anything else) to take away and add, as a list or a
 * patch in the unified format, which can be applied, too; and how far a word is from another. In memory of the caller.
 *
 * @code
 * RELOCO_ASSIGN_OR_RETURN(auto before, reloco::split_lines(old_text, lines_1.as_span()));
 * RELOCO_ASSIGN_OR_RETURN(auto after, reloco::split_lines(new_text, lines_2.as_span()));
 * RELOCO_ASSIGN_OR_RETURN(auto changes, reloco::diff(before, after, memory.as_span(), list.as_span()));
 * for (const reloco::diff_change &c : changes) ...               // these of `before` became those of `after`
 * reloco::write_unified(before, after, changes, 3, [&](reloco::string_view s) noexcept { file.add(s); });
 *
 * auto done = reloco::apply_unified(before, patch, [&](reloco::string_view s) noexcept { file.add(s); });
 *
 * reloco::edit_distance("kitten", "sitting", memory.as_span());   // 3
 * reloco::closest("stauts", commands, memory.as_span());          // did you mean `status`?
 * @endcode
 *
 * - `diff` is the algorithm of Myers in linear memory: fast if little is different, but for two long texts that have
 *   nothing in common the time grows with the product of their lengths.
 * - It takes spans of any type with `==`: lines, words, bytes, or hashes of lines, which are compared faster.
 * - For files with bytes that moved, and to send them, see `delta.hpp`.
 */

#include "array.hpp"
#include "detail/assert.hpp"
#include "detail/compat.hpp"
#include "error.hpp"
#include "expected.hpp"
#include "int_ops.hpp"
#include "lifetime.hpp"
#include "optional.hpp"
#include "span.hpp"
#include "string_view.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace reloco {

/** @brief A part of the old sequence that a part of the new one replaces; one of the two may be empty. */
struct diff_change {
  std::uint32_t old_begin{0};
  std::uint32_t old_end{0};
  std::uint32_t new_begin{0};
  std::uint32_t new_end{0};
};

/** @brief How many numbers `diff` needs for sequences of these sizes. */
[[nodiscard]] constexpr std::size_t diff_memory_for(std::size_t old_size, std::size_t new_size) noexcept {
  return saturating_sum(saturating_sum(old_size, new_size), saturating_sum(old_size, new_size),
                        std::size_t{20 + 4 * 64});
}

namespace detail {

/** @brief The work of `diff`: boxes that wait are on a stack in the memory of the caller, as many as D has bits. */
template <typename T> class RELOCO_POINTER differ {
public:
  static constexpr std::size_t stack_size = 64;

  differ(span<const T> before RELOCO_LIFETIMEBOUND, span<const T> after RELOCO_LIFETIMEBOUND,
         span<std::uint32_t> memory RELOCO_LIFETIMEBOUND, span<diff_change> out RELOCO_LIFETIMEBOUND) noexcept
      : a_(before), b_(after), stack_(memory.first(4 * stack_size)), out_(out) {
    const span<std::uint32_t> rest = memory.subspan(4 * stack_size);
    forward_ = rest.first(rest.size() / 2);
    backward_ = rest.subspan(rest.size() / 2);
  }

  [[nodiscard]] result<std::size_t> run() noexcept {
    push({0, static_cast<std::uint32_t>(a_.size()), 0, static_cast<std::uint32_t>(b_.size())});
    while (waiting_ != 0) {
      diff_change box = pop();
      while (box.old_begin < box.old_end && box.new_begin < box.new_end && a_[box.old_begin] == b_[box.new_begin]) {
        ++box.old_begin;
        ++box.new_begin;
      }
      while (box.old_begin < box.old_end && box.new_begin < box.new_end && a_[box.old_end - 1] == b_[box.new_end - 1]) {
        --box.old_end;
        --box.new_end;
      }
      if (box.old_begin == box.old_end || box.new_begin == box.new_end) {
        RELOCO_RETURN_IF_ERROR(add(box));
        continue;
      }
      const point p = middle(box);
      push({p.x, box.old_end, p.y, box.new_end}); // for later
      push({box.old_begin, p.x, box.new_begin, p.y});
    }
    return size_;
  }

private:
  struct point {
    std::uint32_t x;
    std::uint32_t y;
  };
  void push(const diff_change &box) noexcept {
    RELOCO_ASSERT(waiting_ < stack_size, "diff: each box has half the changes of the one before");
    const span<std::uint32_t> to = stack_.subspan(4 * waiting_, 4);
    to[0] = box.old_begin;
    to[1] = box.old_end;
    to[2] = box.new_begin;
    to[3] = box.new_end;
    ++waiting_;
  }
  [[nodiscard]] diff_change pop() noexcept {
    --waiting_;
    const span<const std::uint32_t> from = stack_.subspan(4 * waiting_, 4);
    return {from[0], from[1], from[2], from[3]};
  }
  [[nodiscard]] result<void> add(const diff_change &c) noexcept {
    if (c.old_begin == c.old_end && c.new_begin == c.new_end) {
      return {};
    }
    if (size_ != 0 && out_[size_ - 1].old_end == c.old_begin && out_[size_ - 1].new_end == c.new_begin) {
      out_[size_ - 1].old_end = c.old_end;
      out_[size_ - 1].new_end = c.new_end;
      return {};
    }
    if (size_ == out_.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    out_[size_++] = c;
    return {};
  }

  /**
   * @brief A place on a shortest way through @p box, in its middle. Both ways are searched from their ends at once, on
   * the diagonals x - y = k, until they meet. The first and the last elements of the box differ, so it is inside.
   */
  [[nodiscard]] point middle(const diff_change &box) noexcept {
    const std::int64_t n = std::int64_t{box.old_end} - box.old_begin;
    const std::int64_t m = std::int64_t{box.new_end} - box.new_begin;
    const std::int64_t delta = n - m;
    const bool odd = delta % 2 != 0;
    const std::int64_t most = (n + m + 1) / 2;
    const auto at = [most](std::int64_t k) noexcept { return static_cast<std::size_t>(k + most + 1); };
    const auto start = [&at](span<const std::uint32_t> v, std::int64_t k, std::int64_t d) noexcept {
      const bool down = k == -d || (k != d && v[at(k - 1)] < v[at(k + 1)]);
      return down ? std::int64_t{v[at(k + 1)]} : std::int64_t{v[at(k - 1)]} + 1;
    };
    forward_[at(1)] = 0;
    backward_[at(1)] = 0;
    for (std::int64_t d = 0; d <= most; ++d) {
      for (std::int64_t k = d; k >= -d; k -= 2) {
        std::int64_t x = start(forward_, k, d);
        const std::int64_t first = x;
        while (x < n && x - k < m && a_[place(box.old_begin, x)] == b_[place(box.new_begin, x - k)]) {
          ++x;
        }
        forward_[at(k)] = static_cast<std::uint32_t>(x);
        const std::int64_t other = delta - k;
        if (odd && other >= -(d - 1) && other <= d - 1 && x + backward_[at(other)] >= n) {
          return {static_cast<std::uint32_t>(place(box.old_begin, first)),
                  static_cast<std::uint32_t>(place(box.new_begin, first - k))};
        }
      }
      for (std::int64_t k = d; k >= -d; k -= 2) {
        std::int64_t x = start(backward_, k, d);
        while (x < n && x - k < m && a_[place(box.old_begin, n - 1 - x)] == b_[place(box.new_begin, m - 1 - (x - k))]) {
          ++x;
        }
        backward_[at(k)] = static_cast<std::uint32_t>(x);
        const std::int64_t other = delta - k;
        if (!odd && other >= -d && other <= d && x + forward_[at(other)] >= n) {
          return {static_cast<std::uint32_t>(place(box.old_begin, n - x)),
                  static_cast<std::uint32_t>(place(box.new_begin, m - (x - k)))};
        }
      }
    }
    return {box.old_end, box.new_begin}; // never: they meet
  }
  [[nodiscard]] static std::size_t place(std::uint32_t from, std::int64_t by) noexcept {
    return static_cast<std::size_t>(std::int64_t{from} + by);
  }

  span<const T> a_;
  span<const T> b_;
  span<std::uint32_t> stack_;
  span<std::uint32_t> forward_{};
  span<std::uint32_t> backward_{};
  span<diff_change> out_;
  std::size_t waiting_{0};
  std::size_t size_{0};
};

/** @brief @p value in decimal digits. */
class decimal_text {
public:
  constexpr explicit decimal_text(std::uint64_t value) noexcept {
    do {
      digits_[--begin_] = static_cast<char>('0' + value % 10U);
      value /= 10U;
    } while (value != 0);
  }
  [[nodiscard]] constexpr string_view view() const noexcept RELOCO_LIFETIMEBOUND {
    return string_view(digits_.as_span().subspan(begin_));
  }

private:
  array<char, 20> digits_{};
  std::size_t begin_{20};
};

template <typename Out> void write_patch_line(Out &out, string_view mark, string_view text) noexcept {
  out(mark);
  out(text);
  if (!text.ends_with("\n")) {
    out(string_view("\n\\ No newline at end of file\n"));
  }
}
template <typename Out>
void write_patch_place(Out &out, string_view mark, std::size_t begin, std::size_t end) noexcept {
  out(mark);
  const decimal_text at(begin == end ? begin
                                     : saturating_sum(begin, std::size_t{1})); // the line before, if there are none
  out(at.view());
  if (end - begin != 1) {
    out(string_view(","));
    const decimal_text count(end - begin);
    out(count.view());
  }
}

/** @brief The head of a part of a patch: `@@ -1,3 +1,4 @@`. */
struct patch_head {
  std::uint32_t old_at{0};
  std::uint32_t old_count{1};
  std::uint32_t new_at{0};
  std::uint32_t new_count{1};

  [[nodiscard]] static optional<patch_head> parse(string_view line) noexcept {
    patch_head h;
    const bool ok = take(line, "@@ -") && number(line, h.old_at) && (!take(line, ",") || number(line, h.old_count)) &&
                    take(line, " +") && number(line, h.new_at) && (!take(line, ",") || number(line, h.new_count)) &&
                    take(line, " @@");
    return ok ? optional<patch_head>(h) : optional<patch_head>();
  }

private:
  [[nodiscard]] static bool take(string_view &from, string_view what) noexcept {
    const bool there = from.starts_with(what);
    from = there ? from.substr(what.size()) : from;
    return there;
  }
  [[nodiscard]] static bool number(string_view &from, std::uint32_t &out) noexcept {
    std::uint64_t v = 0;
    std::size_t n = 0;
    for (; n < from.size() && from[n] >= '0' && from[n] <= '9' && n < 10; ++n) {
      v = v * 10U + static_cast<unsigned>(from[n] - '0');
    }
    from = from.substr(n);
    out = static_cast<std::uint32_t>(v);
    return n != 0 && v <= 0x7FFFFFFFU;
  }
};

/** @brief Takes the next line off @p text, with its end. */
[[nodiscard]] constexpr string_view take_line(string_view &text) noexcept {
  std::size_t n = 0;
  while (n < text.size() && text[n] != '\n') {
    ++n;
  }
  const string_view line = text.substr(0, n < text.size() ? n + 1U : n);
  text = text.substr(line.size());
  return line;
}

} // namespace detail

/** @brief The lines of @p text, each with the `\n` at its end, so that together they are the text. `capacity_exceeded`
 * if @p room has too few places. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<span<const string_view>>
split_lines(string_view text, span<string_view> room RELOCO_LIFETIMEBOUND) noexcept {
  std::size_t n = 0;
  while (!text.empty()) {
    if (n == room.size()) {
      return reloco::unexpected(error::capacity_exceeded);
    }
    room[n++] = detail::take_line(text);
  }
  return span<const string_view>(room.first(n));
}

/**
 * @brief The changes that make @p after of @p before, in their order, with the fewest elements taken away and added.
 * Between two changes at least one element is the same. `capacity_exceeded` if @p out has room for too few of them, or
 * @p memory fewer numbers than `diff_memory_for`.
 */
template <typename T>
[[nodiscard]] result<span<const diff_change>> diff(span<const T> before, span<const T> after,
                                                   span<std::uint32_t> memory,
                                                   span<diff_change> out RELOCO_LIFETIMEBOUND) noexcept {
  if (memory.size() < diff_memory_for(before.size(), after.size()) || before.size() >= 0x7FFFFFFFU ||
      after.size() >= 0x7FFFFFFFU) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  detail::differ<T> work(before, after, memory, out);
  RELOCO_ASSIGN_OR_RETURN(const std::size_t n, work.run());
  return span<const diff_change>(out.first(n));
}

/**
 * @brief Writes @p changes of lines as a patch in the unified format, as `diff -u` does, with @p context lines around
 * them. The lines with the names of the files, `--- a` and `+++ b`, are up to you. @p out takes a `string_view`.
 */
template <typename Out>
void write_unified(span<const string_view> before, span<const string_view> after, span<const diff_change> changes,
                   std::size_t context, Out &&out) noexcept {
  const std::size_t around = saturating_product(context, std::size_t{2});
  for (std::size_t i = 0; i < changes.size();) {
    std::size_t last = i;
    while (last + 1 < changes.size() && changes[last + 1].old_begin - changes[last].old_end <= around) {
      ++last;
    }
    const std::size_t lead = std::min<std::size_t>(context, changes[i].old_begin);
    const std::size_t tail = std::min<std::size_t>(context, before.size() - changes[last].old_end);
    detail::write_patch_place(out, "@@ -", changes[i].old_begin - lead, changes[last].old_end + tail);
    detail::write_patch_place(out, " +", changes[i].new_begin - lead, changes[last].new_end + tail);
    out(string_view(" @@\n"));
    std::size_t at = changes[i].old_begin - lead;
    for (; i <= last; ++i) {
      for (; at < changes[i].old_begin; ++at) {
        detail::write_patch_line(out, " ", before[at]);
      }
      for (; at < changes[i].old_end; ++at) {
        detail::write_patch_line(out, "-", before[at]);
      }
      for (std::size_t k = changes[i].new_begin; k < changes[i].new_end; ++k) {
        detail::write_patch_line(out, "+", after[k]);
      }
    }
    for (const std::size_t end = at + tail; at < end; ++at) {
      detail::write_patch_line(out, " ", before[at]);
    }
  }
}

enum class patch_direction : std::uint8_t { forward, back };

/**
 * @brief Applies @p patch, in the unified format, to the lines @p before, and gives the new text to @p out in pieces.
 * What is before the first `@@`, such as the names of files, is skipped. If the lines are not where the patch says,
 * they are looked for elsewhere, the nearest place first. With `patch_direction::back` a new text becomes the old one.
 *
 * `bad_message` if the patch is not right, `not_found` if a part of it does not fit anywhere behind the one before.
 * Then a part of the text has been given to @p out already.
 */
template <typename Out>
[[nodiscard]] result<void> apply_unified(span<const string_view> before, string_view patch, Out &&out,
                                         patch_direction direction = patch_direction::forward) noexcept {
  const bool back = direction == patch_direction::back;
  const char gone = back ? '+' : '-';
  const char added = back ? '-' : '+';
  // Calls each(mark, text) for the lines of a part, whose text has no end if the patch says so.
  const auto each_line = [](string_view &from, detail::patch_head left, auto &&each) noexcept -> bool {
    while (left.old_count != 0 || left.new_count != 0) {
      string_view text = detail::take_line(from);
      const char mark =
          text.empty() || text[0] == '\n' ? ' ' : text[0]; // some tools take the space of an empty line away
      text = text.empty() || text[0] == '\n' ? text : text.substr(1);
      const std::uint32_t of_old = mark == '+' ? 0U : 1U;
      const std::uint32_t of_new = mark == '-' ? 0U : 1U;
      if ((mark != ' ' && mark != '-' && mark != '+') || !text.ends_with("\n") || left.old_count < of_old ||
          left.new_count < of_new) {
        return false;
      }
      left.old_count -= of_old;
      left.new_count -= of_new;
      if (from.starts_with("\\")) {
        (void)detail::take_line(from);
        text = text.substr(0, text.size() - 1);
      }
      each(mark, text);
    }
    return true;
  };
  std::size_t done = 0;   // of the lines before
  std::int64_t moved = 0; // by so many lines the part before was elsewhere
  while (!patch.empty()) {
    const string_view first = detail::take_line(patch);
    const optional<detail::patch_head> head = detail::patch_head::parse(first);
    if (!head) {
      if (first.starts_with("@@")) {
        return reloco::unexpected(error::bad_message);
      }
      continue;
    }
    const std::uint32_t count = back ? head->new_count : head->old_count;
    const std::uint32_t said = back ? head->new_at : head->old_at;
    if (count != 0 && said == 0) {
      return reloco::unexpected(error::bad_message);
    }
    const std::int64_t wanted = std::int64_t{said} - (count != 0 ? 1 : 0) + moved;
    const auto fits = [&](std::int64_t at) noexcept -> bool {
      if (at < static_cast<std::int64_t>(done) || at > static_cast<std::int64_t>(before.size()) ||
          count > before.size() - static_cast<std::size_t>(at)) {
        return false;
      }
      std::size_t next = static_cast<std::size_t>(at);
      bool same = true;
      string_view rest = patch;
      (void)each_line(rest, *head, [&](char mark, string_view text) noexcept {
        if (mark != added) {
          same = same && next < before.size() && before[next] == text;
          ++next;
        }
      });
      return same;
    };
    string_view rest = patch;
    if (!each_line(rest, *head, [](char, string_view) noexcept {})) {
      return reloco::unexpected(error::bad_message);
    }
    // 0, 1, -1, 2, -2 and so on lines away
    const std::int64_t farthest = std::max(wanted, static_cast<std::int64_t>(before.size()));
    std::int64_t by = 0;
    while (!fits(wanted + by)) {
      by = by > 0 ? -by : 1 - by;
      if (by > farthest) {
        return reloco::unexpected(error::not_found);
      }
    }
    const std::int64_t at = wanted + by;
    moved += at - wanted;
    for (; done < static_cast<std::size_t>(at); ++done) {
      out(before[done]);
    }
    (void)each_line(patch, *head, [&](char mark, string_view text) noexcept {
      if (mark != gone) {
        out(text);
      }
      done += mark != added ? 1U : 0U;
    });
    // More lines than the head said: only names of files, or a signature, may look like that.
    const bool more = patch.starts_with(" ") || patch.starts_with("+") || patch.starts_with("-");
    if (more && !patch.starts_with("--- ") && !patch.starts_with("+++ ") && !patch.starts_with("-- ")) {
      return reloco::unexpected(error::bad_message);
    }
  }
  for (; done < before.size(); ++done) {
    out(before[done]);
  }
  return {};
}

/**
 * @brief The fewest elements to change, take away and add that make one of the other (Levenshtein), if these are at
 * most @p limit; otherwise `limit + 1`, which is known sooner. @p memory has a number for each element of the shorter
 * one; `capacity_exceeded` if not.
 */
template <typename T>
[[nodiscard]] RELOCO_CONSTEXPR20 result<std::uint32_t> edit_distance(span<const T> a, span<const T> b,
                                                                     span<std::uint32_t> memory,
                                                                     std::uint32_t limit = 0xFFFFFFFEU) noexcept {
  while (!a.empty() && !b.empty() && a[0] == b[0]) {
    a = a.subspan(1);
    b = b.subspan(1);
  }
  while (!a.empty() && !b.empty() && a[a.size() - 1] == b[b.size() - 1]) {
    a = a.first(a.size() - 1);
    b = b.first(b.size() - 1);
  }
  if (a.size() < b.size()) {
    const span<const T> longer = b;
    b = a;
    a = longer;
  }
  if (memory.size() < b.size() || a.size() >= 0xFFFFFFFFU) {
    return reloco::unexpected(error::capacity_exceeded);
  }
  if (a.size() - b.size() > limit) {
    return limit + 1U;
  }
  for (std::size_t k = 0; k < b.size(); ++k) {
    memory[k] = static_cast<std::uint32_t>(k + 1U);
  }
  std::uint32_t now = static_cast<std::uint32_t>(a.size());
  for (std::size_t i = 0; i < a.size() && !b.empty(); ++i) {
    std::uint32_t corner = static_cast<std::uint32_t>(i);
    now = corner + 1U;
    std::uint32_t least = now;
    for (std::size_t k = 0; k < b.size(); ++k) {
      const std::uint32_t above = memory[k];
      now = std::min(std::min(now, above) + 1U, corner + (a[i] == b[k] ? 0U : 1U));
      corner = above;
      memory[k] = now;
      least = std::min(least, now);
    }
    if (least > limit) {
      return limit + 1U;
    }
  }
  return std::min(now, limit + 1U);
}
[[nodiscard]] inline RELOCO_CONSTEXPR20 result<std::uint32_t>
edit_distance(string_view a, string_view b, span<std::uint32_t> memory, std::uint32_t limit = 0xFFFFFFFEU) noexcept {
  return edit_distance(span<const char>(a), span<const char>(b), memory, limit);
}

/** @brief The number of the text in @p known that @p word was probably meant to be: the nearest one, if at most one
 * letter of three is wrong. None if there is no such, or @p memory has fewer numbers than @p word has bytes. */
[[nodiscard]] inline RELOCO_CONSTEXPR20 optional<std::size_t> closest(string_view word, span<const string_view> known,
                                                                      span<std::uint32_t> memory) noexcept {
  optional<std::size_t> best;
  std::uint32_t limit = static_cast<std::uint32_t>(std::min<std::size_t>((word.size() + 2U) / 3U, 1000));
  for (std::size_t i = 0; i < known.size(); ++i) {
    const std::uint32_t d = edit_distance(word, known[i], memory, limit).value_or(limit + 1U);
    if (d <= limit) {
      best = i;
      if (d == 0) {
        break;
      }
      limit = d - 1U;
    }
  }
  return best;
}

} // namespace reloco
